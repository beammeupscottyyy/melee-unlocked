// Chat: the lines, who may send and see them, the PC keyboard and the controller keyboards (chat.h).
// SPDX-License-Identifier: GPL-2.0-or-later
#include "chat.h"

#include "chat_hidden_words.h"   // generated from chat_hidden_words.txt (port/CMakeLists.txt)
#include "../host/host.h"
#include "../host/test_env.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <sstream>

namespace chat {
namespace {

constexpr size_t kKeep = 60;          // lines kept
constexpr size_t kRecent = 12;        // senders the mute list offers
constexpr int kVkBack = 0x08, kVkTab = 0x09, kVkReturn = 0x0D, kVkEscape = 0x1B, kVkLeft = 0x25, kVkUp = 0x26,
              kVkRight = 0x27, kVkDown = 0x28, kVkF1 = 0x70, kVkF24 = 0x87;

struct Entry {
  uint64_t ms = 0;
  std::time_t wall = 0;
  std::string name, key, text;
  int colour = -1, team_colour = -1, port = -1, fighter = -1;
  bool team = false, system = false, self = false, blocked = false;
  uint32_t id = 0;            // for a translation that comes back later
  std::string original;       // the sender's own words, once translated
};

std::mutex g_mu;
Settings g_settings;
bool g_settings_changed = false;
Session g_session;
bool g_session_on = false;
bool g_room = false;          // in a room that carries lines: an arena room or a lobby's (g_room_arena || g_room_lobby)
bool g_room_arena = false, g_room_lobby = false;
std::string g_room_name;
std::deque<Entry> g_lines;
std::vector<std::pair<Via, std::vector<uint8_t>>> g_out;
wire::RateLimit g_send_limit(3, 5000);
std::map<std::string, wire::RateLimit> g_recv_limit;
uint16_t g_seq = 0;
Typer g_kb;                           // the PC keyboard
Typer g_pads[4];                      // each controller socket
pad::In g_prev[4];
int g_guard[4] = {};                  // after a controller's keyboard closes: neutral until its buttons are up
uint32_t g_last_frame = 0xFFFFFFFFu;
bool g_in_match = false;
bool g_skip_char = false;             // the WM_CHAR of the key that opened the line
std::set<std::string> g_words;
bool g_words_loaded = false;
std::vector<std::pair<std::string, std::string>> g_recent;   // key, name: the newest first
uint64_t g_available_since = 0;
bool g_offer_off = false;             // MELEE_TEST_CHAT_OFF: this game acts as a build without chat

uint64_t now_ms() {
  return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

const std::set<std::string>& words() {
  if (!g_words_loaded) {
    g_words_loaded = true;
    g_words = wire::parse_word_list(kHiddenWords);
  }
  return g_words;
}

int team_colour(uint8_t team) {   // Melee's team numbers: 0 red, 1 blue, 2 green
  return team == 0 ? 0 : team == 1 ? 1 : team == 2 ? 3 : -1;
}
int port_colour(uint8_t port) { return port < 6 ? port % 4 : -1; }
// A name's colour: in a teams match the team's, so every teammate shares one (2v2, 3v3, 2v2v2), else the port's.
int name_colour(uint8_t port, uint8_t team) {
  if (g_session_on && g_session.teams && team != 0xFF && team_colour(team) >= 0) return team_colour(team);
  return port_colour(port);
}
int fighter_of(uint8_t character) { return character < 26 ? (int)character : -1; }

bool muted(const std::string& key) {
  for (const auto& m : g_settings.muted) if (m.key == key) return true;
  return false;
}

const Player* player_at(uint8_t port) {
  for (const auto& p : g_session.players) if (p.port == port) return &p;
  return nullptr;
}

bool available_locked() {
  if (g_settings.mode == kOff || g_offer_off) return false;
  if (!g_in_match && !g_settings.css_show) return false;   // hidden on the select (Settings > Online)
  if (g_room) return true;
  if (!g_session_on || !g_session.match) return false;
  for (const auto& p : g_session.players) if (!p.local && p.takes_chat) return true;
  return false;
}

void note_sender(const std::string& key, const std::string& name) {
  if (key.empty()) return;
  g_recent.erase(std::remove_if(g_recent.begin(), g_recent.end(), [&](const auto& r) { return r.first == key; }), g_recent.end());
  g_recent.insert(g_recent.begin(), {key, name});
  if (g_recent.size() > kRecent) g_recent.resize(kRecent);
}

// ---- Perfect Pivot (Mods/Plugins/PerfectPivot/perfect_pivot.dll): offline Spanish <-> English ----
// Loaded at the first line that would use it. Each received line goes to its worker thread; the translation
// replaces the line's text when it comes back (the sender's words stay in `original`).
uint32_t g_next_id = 1;
struct Pivot {
  bool tried = false, ok = false;
  void (*translate)(const char*, int, void (*)(void*, const char*), void*) = nullptr;
} g_pivot;
#ifdef _WIN32
std::wstring pivot_dir() {
  wchar_t exe[MAX_PATH]{};
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  std::wstring d = exe;
  d.resize(d.find_last_of(L"\\/"));
  return d + L"\\Mods\\Plugins\\PerfectPivot";
}
#endif
void pivot_log(const char* line) { host::log("%s", line ? line : ""); }
bool pivot_load() {
  if (g_pivot.tried) return g_pivot.ok;
  g_pivot.tried = true;
#ifdef _WIN32
  const std::wstring dir = pivot_dir(), dll = dir + L"\\perfect_pivot.dll";
  if (GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
  HMODULE m = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  if (!m) { host::log("chat: Perfect Pivot did not load (error %lu)", (unsigned long)GetLastError()); return false; }
  const auto* api = (const uint32_t*)GetProcAddress(m, "pp_api_version");
  const auto init = (int (*)(const wchar_t*, void (*)(const char*)))(void*)GetProcAddress(m, "pp_init");
  g_pivot.translate = (decltype(g_pivot.translate))(void*)GetProcAddress(m, "pp_translate");
  if (!api || *api != 1 || !init || !g_pivot.translate || !init(dir.c_str(), pivot_log)) {
    host::log("chat: Perfect Pivot is another version: not used");
    return false;
  }
  g_pivot.ok = true;
#endif
  return g_pivot.ok;
}
void pivot_done(void* ctx, const char* text) {
  if (!text || !*text) return;
  const uint32_t id = (uint32_t)(uintptr_t)ctx;
  std::lock_guard<std::mutex> lk(g_mu);
  for (auto& e : g_lines) if (e.id == id) {
    e.original = e.text;
    e.text = wire::sanitize(text, 200);
    host::log("chat: translated: %s", e.text.c_str());
    break;
  }
}

void add_line(Entry e, const char* via) {
  e.ms = now_ms();
  e.id = g_next_id++;
  if (!e.self && !e.system && !e.blocked && g_settings.translate != 0 && !e.text.empty() && pivot_load())
    g_pivot.translate(e.text.c_str(), g_settings.translate, pivot_done, (void*)(uintptr_t)e.id);
  e.wall = std::time(nullptr);
  host::log("chat: %s%s%s [%s] %s: %s", via, e.team ? " team" : "", e.self ? " sent" : e.system ? " note" : "",
            g_in_match ? "match" : "menus", e.name.empty() ? "-" : e.name.c_str(), e.text.c_str());
  g_lines.push_back(std::move(e));
  while (g_lines.size() > kKeep) g_lines.pop_front();
}

void note(const std::string& text) {
  Entry e;
  e.system = true;
  e.text = text;
  add_line(std::move(e), "game");
}

std::string clean_name(const std::string& n) {
  std::string s = wire::sanitize(n, 24);
  s.erase(std::remove(s.begin(), s.end(), '|'), s.end());
  return s.empty() ? std::string("Player") : s;
}

void set_mute(const std::string& key, const std::string& name, bool on) {
  auto& m = g_settings.muted;
  const auto it = std::find_if(m.begin(), m.end(), [&](const Muted& x) { return x.key == key; });
  if (on && it == m.end()) m.push_back({key, clean_name(name)});
  if (!on && it != m.end()) m.erase(it);
  g_settings_changed = true;
  note(std::string(on ? "Muted " : "Unmuted ") + clean_name(name));
}

// "/mute name" and "/unmute name": by the name as the mute list shows it, any case.
bool command(const std::string& text) {
  const bool mute = text.rfind("/mute ", 0) == 0, unmute = text.rfind("/unmute ", 0) == 0;
  if (!mute && !unmute) return false;
  std::string who = text.substr(mute ? 6 : 8);
  const auto low = [](std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; };
  for (const auto& r : g_recent)
    if (low(r.second) == low(who)) { set_mute(r.first, r.second, mute); return true; }
  for (const auto& m : g_settings.muted)
    if (low(m.name) == low(who)) { set_mute(m.key, m.name, mute); return true; }
  note("Nobody called " + clean_name(who) + " here");
  return true;
}

// The port and name a typer sends as: the PC keyboard and the main controller are the main local
// player, another controller on this PC is the local partner when there is one.
void sender_of(int socket, uint8_t* port, std::string* name) {
  *port = g_session.local_port;
  *name = g_session.local_name.empty() ? (g_room_name.empty() ? std::string("You") : g_room_name) : g_session.local_name;
  if (socket >= 0 && socket != g_session.main_socket)
    for (const auto& p : g_session.players)
      if (p.local) { *port = p.port; *name = p.name; break; }
}

void send_locked(std::string text, bool team, int socket) {
  text = wire::sanitize(text);
  if (text.empty()) return;
  if (command(text)) return;
  if (!available_locked()) { note("Nobody here can read chat"); return; }
  const uint64_t now = now_ms();
  if (!g_send_limit.allow(now)) {
    const uint64_t wait = (g_send_limit.wait_ms(now) + 999) / 1000;
    note("Slow down: wait " + std::to_string(wait) + " s");
    return;
  }
  uint8_t port = 0xFF;
  std::string name;
  sender_of(socket, &port, &name);
  wire::Message m;
  m.text = text;
  m.seq = ++g_seq;
  m.sender = port < wire::kPorts ? port : 0;
  Via via = g_room ? Via::Room : Via::Match;
  if (team && via == Via::Room) { note("Team chat is for teams matches"); team = false; }
  if (team && !(g_session.teams && g_session.local_team != 0xFF)) { note("Team chat is for teams matches"); team = false; }
  m.team = team;
  if (team)
    for (const auto& p : g_session.players)
      if (p.team == g_session.local_team && p.port < wire::kPorts) m.to |= (uint8_t)(1u << p.port);
  g_out.emplace_back(via, wire::encode(m));
  Entry e;
  e.self = true;
  e.name = name;
  {
    const Player* me = port == g_session.local_port ? nullptr : player_at(port);   // the local partner typing
    const uint8_t my_team = me ? me->team : g_session.local_team, my_fighter = me ? me->character : g_session.local_character;
    e.colour = via == Via::Room ? -1 : name_colour(port, my_team);
    e.fighter = via == Via::Room ? -1 : fighter_of(my_fighter);
  }
  e.port = via == Via::Room ? -1 : port;
  e.text = text;
  e.team = team;
  e.team_colour = team ? team_colour(g_session.local_team) : -1;
  add_line(std::move(e), via == Via::Room ? "room" : "match");
}

void neutral(PadView& p) {
  p.button = 0;
  p.stick_x = p.stick_y = p.sub_x = p.sub_y = 0;
  p.trig_l = p.trig_r = p.analog_a = p.analog_b = 0;
}

void open_pad(int s, const pad::In& in) {
  Typer& t = g_pads[s];
  t = Typer{};
  t.open = true;
  t.pad = true;
  t.socket = s;
  t.keys = pad::Keyboard(g_settings.pad_layout == 1 ? pad::Layout::Grid : pad::Layout::Wheel);
  t.keys.begin(in);
  uint8_t port = 0xFF;
  sender_of(s, &port, &t.name);
  t.colour = port_colour(port);
  host::log("chat: controller %d keyboard opened (%s)", s + 1, t.keys.layout() == pad::Layout::Grid ? "grid" : "wheel");
}

void mute_toggle_row(int row) {
  if (row < 0 || row >= (int)g_recent.size()) return;
  const auto r = g_recent[(size_t)row];
  set_mute(r.first, r.second, !muted(r.first));
}

std::string time_text(std::time_t wall, int mode) {
  if (mode == 0) return {};
  std::tm tm{};
#ifdef _WIN32
  localtime_s(&tm, &wall);
#else
  localtime_r(&wall, &tm);
#endif
  char buf[16];
  int h = tm.tm_hour % 12;
  if (h == 0) h = 12;
  if (mode == 2) std::snprintf(buf, sizeof buf, "%d:%02d:%02d", h, tm.tm_min, tm.tm_sec);
  else std::snprintf(buf, sizeof buf, "%d:%02d", h, tm.tm_min);
  return buf;
}

// ---- test steps ----
struct Step { double at = 0; std::string what, text; bool done = false; };
std::vector<Step> g_steps;
bool g_steps_read = false;

void read_steps() {
  if (g_steps_read) return;
  g_steps_read = true;
  if (!host::options.no_gc_adapter) return;   // hidden runs only
  if (const char* off = host::test_env::getenv("MELEE_TEST_CHAT_OFF")) g_offer_off = *off == '1';
  const char* v = host::test_env::getenv("MELEE_TEST_CHAT");
  if (!v || !*v) return;
  std::string steps = v;
  std::replace(steps.begin(), steps.end(), '|', ';');   // "|" too, where ";" already splits something else
  std::stringstream all(steps);
  std::string part;
  while (std::getline(all, part, ';')) {
    Step s;
    const size_t a = part.find(':');
    if (a == std::string::npos) continue;
    s.at = std::atof(part.substr(0, a).c_str());
    const size_t b = part.find(':', a + 1);
    s.what = part.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
    if (b != std::string::npos) s.text = part.substr(b + 1);
    g_steps.push_back(s);
  }
  host::log("chat: test steps %zu", g_steps.size());
}

}  // namespace

// ---- settings ----
Settings settings() { std::lock_guard<std::mutex> lk(g_mu); return g_settings; }
bool translator_available() {
#ifdef _WIN32
  static const bool here = GetFileAttributesW((pivot_dir() + L"\\perfect_pivot.dll").c_str()) != INVALID_FILE_ATTRIBUTES;
  return here;
#else
  return false;
#endif
}
void set_settings(const Settings& s) {
  std::lock_guard<std::mutex> lk(g_mu);
  g_settings = s;
  g_settings.mode = std::clamp(g_settings.mode, 0, 2);
  g_settings.timestamps = std::clamp(g_settings.timestamps, 0, 2);
  g_settings.feed_size = std::clamp(g_settings.feed_size, 0, 2);
  g_settings.feed_position = std::clamp(g_settings.feed_position, 0, 5);
  g_settings.css_place = std::clamp(g_settings.css_place, 0, 2);
  g_settings.pad_layout = std::clamp(g_settings.pad_layout, 0, 1);
  g_settings.bubbles = std::clamp(g_settings.bubbles, 0, 2);
  g_settings.translate = std::clamp(g_settings.translate, 0, 2);
}
bool hud_shows(HudPiece piece) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (g_settings.hud_hide_all) return false;
  switch (piece) {
    case kHudChat: return g_settings.hud_chat;
    case kHudPlayers: return g_settings.hud_players;
    case kHudParty: return g_settings.hud_party;
    case kHudCards: return g_settings.hud_cards;
    case kHudPanel: return g_settings.hud_panel;
  }
  return true;
}
bool settings_read(const std::string& key, const std::string& value) {
  if (key.rfind("chat_", 0) != 0) return false;
  std::lock_guard<std::mutex> lk(g_mu);
  const int n = std::atoi(value.c_str());
  if (key == "chat_mode") g_settings.mode = std::clamp(n, 0, 2);
  else if (key == "chat_time") g_settings.timestamps = std::clamp(n, 0, 2);
  else if (key == "chat_hide_words") g_settings.hide_words = n != 0;
  else if (key == "chat_feed_size") g_settings.feed_size = std::clamp(n, 0, 2);
  else if (key == "chat_feed_pos") g_settings.feed_position = std::clamp(n, 0, 5);
  else if (key == "chat_feed_x") g_settings.feed_x = std::clamp((float)std::atof(value.c_str()), 0.05f, 1.0f);
  else if (key == "chat_feed_y") g_settings.feed_y = std::clamp((float)std::atof(value.c_str()), 0.05f, 1.0f);
  else if (key == "chat_feed_bg") g_settings.feed_bg = std::clamp(n, 0, 1);
  else if (key == "chat_css_place") g_settings.css_place = std::clamp(n, 0, 2);
  else if (key == "chat_css_show") g_settings.css_show = n != 0;
  else if (key == "chat_bubbles") g_settings.bubbles = std::clamp(n, 0, 2);
  else if (key == "chat_translate") g_settings.translate = std::clamp(n, 0, 2);
  else if (key == "chat_pad_layout") g_settings.pad_layout = std::clamp(n, 0, 1);
  else if (key == "chat_pad_open") g_settings.pad_open = std::clamp(n, 0, 2);
  else if (key == "chat_hud_all") g_settings.hud_hide_all = n != 0;
  else if (key == "chat_hud_chat") g_settings.hud_chat = n != 0;
  else if (key == "chat_hud_players") g_settings.hud_players = n != 0;
  else if (key == "chat_hud_party") g_settings.hud_party = n != 0;
  else if (key == "chat_hud_cards") g_settings.hud_cards = n != 0;
  else if (key == "chat_hud_panel") g_settings.hud_panel = n != 0;
  else if (key == "chat_face_plates") g_settings.face_plates = n != 0;
  else if (key == "chat_panel_skin") g_settings.panel_skin = std::clamp(n, 0, 2);
  else if (key == "chat_mute") {
    const size_t bar = value.find('|');
    if (bar != std::string::npos && bar > 0 && g_settings.muted.size() < 200)
      g_settings.muted.push_back({value.substr(0, bar), clean_name(value.substr(bar + 1))});
  } else return false;
  return true;
}
std::string settings_lines() {
  std::lock_guard<std::mutex> lk(g_mu);
  std::string out = "chat_mode " + std::to_string(g_settings.mode) + "\nchat_time " + std::to_string(g_settings.timestamps) +
                    "\nchat_hide_words " + std::to_string(g_settings.hide_words ? 1 : 0) + "\nchat_feed_size " +
                    std::to_string(g_settings.feed_size) + "\nchat_feed_pos " + std::to_string(g_settings.feed_position) +
                    "\nchat_pad_layout " + std::to_string(g_settings.pad_layout) + "\nchat_css_place " +
                    std::to_string(g_settings.css_place) + "\nchat_css_show " + std::to_string(g_settings.css_show ? 1 : 0) +
                    "\nchat_bubbles " + std::to_string(g_settings.bubbles) + "\nchat_feed_bg " + std::to_string(g_settings.feed_bg) + "\nchat_feed_x " + std::to_string(g_settings.feed_x) +
                    "\nchat_feed_y " + std::to_string(g_settings.feed_y) + "\nchat_translate " + std::to_string(g_settings.translate) +
                    "\nchat_pad_open " + std::to_string(g_settings.pad_open) + "\n";
  // the online HUD: only what differs from shown, so a file from before reads the same
  if (g_settings.hud_hide_all) out += "chat_hud_all 1\n";
  if (!g_settings.hud_chat) out += "chat_hud_chat 0\n";
  if (!g_settings.hud_players) out += "chat_hud_players 0\n";
  if (!g_settings.hud_party) out += "chat_hud_party 0\n";
  if (!g_settings.hud_cards) out += "chat_hud_cards 0\n";
  if (!g_settings.hud_panel) out += "chat_hud_panel 0\n";
  if (!g_settings.face_plates) out += "chat_face_plates 0\n";
  if (g_settings.panel_skin) out += "chat_panel_skin " + std::to_string(g_settings.panel_skin) + "\n";
  for (const auto& m : g_settings.muted) {
    std::string key = m.key;
    key.erase(std::remove_if(key.begin(), key.end(), [](char c) { return c == '|' || c == '\n' || c == '\r'; }), key.end());
    out += "chat_mute " + key + "|" + m.name + "\n";
  }
  return out;
}
void mark_settings_changed() { std::lock_guard<std::mutex> lk(g_mu); g_settings_changed = true; }
bool take_settings_changed() {
  std::lock_guard<std::mutex> lk(g_mu);
  const bool c = g_settings_changed;
  g_settings_changed = false;
  return c;
}

// ---- session ----
void set_session(const Session& s) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (!g_session_on || s.serial != g_session.serial) {
    g_recv_limit.clear();
    host::log("chat: match link %u, %zu other players, %s%s", s.serial, s.players.size(), s.friendly ? "friendly" : "matchmaking",
              s.teams ? ", teams" : "");
  }
  // The select's picks are not reported during the match: each player keeps the fighter they last picked on
  // this link, so a line sent mid-match still shows it (a new pick on the next select replaces it).
  Session next = s;
  if (g_session_on && s.serial == g_session.serial) {
    if (next.local_character == 0xFF) next.local_character = g_session.local_character;
    for (auto& p : next.players)
      if (p.character == 0xFF)
        for (const auto& q : g_session.players)
          if (q.port == p.port && q.key == p.key) { p.character = q.character; break; }
  }
  g_session = std::move(next);
  g_session_on = true;
}
void end_session() {
  std::lock_guard<std::mutex> lk(g_mu);
  if (g_session_on) host::log("chat: match link over");
  g_session_on = false;
  g_session = Session{};
}
void set_room(bool in_room, const std::string& self_name) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (in_room != g_room_arena) host::log("chat: %s the room", in_room ? "in" : "out of");
  g_room_arena = in_room;
  g_room = g_room_arena || g_room_lobby;
  if (in_room || !g_room_lobby) g_room_name = self_name;
}
void set_lobby_room(bool in_room, const std::string& self_name) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (in_room != g_room_lobby) host::log("chat: %s the lobby's room", in_room ? "in" : "out of");
  g_room_lobby = in_room;
  g_room = g_room_arena || g_room_lobby;
  if (in_room && !g_room_arena) g_room_name = self_name;
}

void receive_match(int machine_port, const uint8_t* data, size_t size) {
  wire::Message m;
  if (!wire::decode(data, size, &m)) { host::log("chat: a match message was refused (%zu bytes)", size); return; }
  std::lock_guard<std::mutex> lk(g_mu);
  if (!g_session_on || g_settings.mode == kOff) return;
  if (g_settings.mode == kFriendsAndLobby && !g_session.friendly) return;
  const Player* p = player_at(m.sender);
  if (!p || p->local) { host::log("chat: a message for port %u, who is not in this match", m.sender); return; }
  if (machine_port >= 0 && m.sender != machine_port && p->takes_chat) {
    host::log("chat: a message for port %u from another connection", m.sender);
    return;
  }
  if (m.to && g_session.local_port < wire::kPorts && !(m.to & (1u << g_session.local_port))) return;
  if (m.team && (!g_session.teams || p->team != g_session.local_team)) return;
  const std::string key = p->key.empty() ? "name:" + p->name : p->key;
  if (muted(key)) { host::log("chat: a muted player's line was not shown"); return; }
  if (!g_recv_limit.try_emplace(key, 5, 5000).first->second.allow(now_ms())) {
    host::log("chat: %s is sending too fast, line not shown", p->name.c_str());
    return;
  }
  note_sender(key, p->name);
  Entry e;
  e.name = clean_name(p->name);
  e.key = key;
  e.colour = name_colour(m.sender, p->team);
  e.fighter = fighter_of(p->character);   // what they play as they send it: a later line can show another
  e.blocked = p->blocked;
  e.port = m.sender;
  e.text = m.text;
  e.team = m.team;
  e.team_colour = m.team ? team_colour(p->team) : -1;
  add_line(std::move(e), "match");
}

void receive_room(const std::string& name, const std::string& key_in, const uint8_t* data, size_t size) {
  wire::Message m;
  if (!wire::decode(data, size, &m) || m.team) { host::log("chat: a room message was refused (%zu bytes)", size); return; }
  std::lock_guard<std::mutex> lk(g_mu);
  if (!g_room || g_settings.mode == kOff) return;
  const std::string key = key_in.empty() ? "name:" + name : key_in;
  if (muted(key)) { host::log("chat: a muted player's line was not shown"); return; }
  if (!g_recv_limit.try_emplace(key, 5, 5000).first->second.allow(now_ms())) {
    host::log("chat: %s is sending too fast, line not shown", name.c_str());
    return;
  }
  note_sender(key, name);
  Entry e;
  e.name = clean_name(name);
  e.key = key;
  e.text = m.text;
  add_line(std::move(e), "room");
}

std::vector<std::pair<Via, std::vector<uint8_t>>> take_outgoing() {
  std::lock_guard<std::mutex> lk(g_mu);
  std::vector<std::pair<Via, std::vector<uint8_t>>> out;
  out.swap(g_out);
  return out;
}

// ---- typing ----
bool available() { std::lock_guard<std::mutex> lk(g_mu); return available_locked(); }
void set_scene(bool in_match) { std::lock_guard<std::mutex> lk(g_mu); g_in_match = in_match; }
bool keyboard_open() { std::lock_guard<std::mutex> lk(g_mu); return g_kb.open; }

// ---- A line typed for something else (the lobby page's Join bar): the PC keyboard's line with every rule it has
// (typed keys never reach the game, paste, backspace), its text read by the caller instead of sent as chat.
bool g_capture = false;
int g_capture_event = 0;          // 1 Enter, 2 Escape, 3 Down
std::string g_capture_done;
void capture_open(const std::string& initial) {
  std::lock_guard<std::mutex> lk(g_mu);
  g_kb = Typer{}; g_kb.open = true; g_kb.text = initial; g_capture = true; g_capture_event = 0; g_skip_char = false;
}
void capture_close() { std::lock_guard<std::mutex> lk(g_mu); if (g_capture) { g_capture = false; g_kb.open = false; } }
bool capture_active() { std::lock_guard<std::mutex> lk(g_mu); return g_capture && g_kb.open; }
std::string capture_text() { std::lock_guard<std::mutex> lk(g_mu); return g_capture ? g_kb.text : g_capture_done; }
int capture_event(std::string* text) {
  std::lock_guard<std::mutex> lk(g_mu);
  const int e = g_capture_event; g_capture_event = 0;
  if (e && text) *text = g_capture_done;
  return e;
}

bool can_fold_locked();
void fold_locked();

bool key_down(int vk, bool shift, bool ctrl, bool alt, bool bound_live) {
  (void)shift;
  std::lock_guard<std::mutex> lk(g_mu);
  if (!g_kb.open && ctrl && !alt && vk == 'H' && can_fold_locked()) { fold_locked(); return true; }   // Ctrl+H: chat on the select, hide / show
  if (!g_kb.open) {
    if (ctrl || alt || (bound_live && g_in_match) || !available_locked()) return false;
    if (vk != 'Y' && vk != 'U' && vk != kVkReturn) return false;
    g_kb = Typer{};
    g_kb.open = true;
    g_kb.team = vk == 'U';
    uint8_t port = 0xFF;
    sender_of(-1, &port, &g_kb.name);
    g_kb.colour = port_colour(port);
    g_skip_char = vk != kVkReturn;
    host::log("chat: keyboard line opened (%s)", g_kb.team ? "team" : "everyone");
    return true;
  }
  if (vk >= kVkF1 && vk <= kVkF24) return false;   // F1 (settings) and the other function keys stay the game's
  if (g_capture) {
    if (vk == kVkReturn || vk == kVkEscape || vk == kVkDown) {
      g_capture_done = g_kb.text; g_capture_event = vk == kVkReturn ? 1 : vk == kVkEscape ? 2 : 3;
      g_capture = false; g_kb.open = false;
    } else if (vk == kVkBack) wire::pop_char(g_kb.text);
    return true;
  }
  if (g_kb.picker) {
    const int count = g_kb.picker_fighters ? (int)wire::icon_codes().size() : (int)pad::emoji().size();
    if (vk == kVkLeft) g_kb.picker_index = (g_kb.picker_index + count - 1) % count;
    else if (vk == kVkRight) g_kb.picker_index = (g_kb.picker_index + 1) % count;
    else if (vk == kVkUp) g_kb.picker_index = std::max(0, g_kb.picker_index - pad::kPickerCols);
    else if (vk == kVkDown) g_kb.picker_index = std::min(count - 1, g_kb.picker_index + pad::kPickerCols);
    else if (vk == kVkTab) { g_kb.picker_fighters = !g_kb.picker_fighters; g_kb.picker_index = 0; }
    else if (vk == kVkReturn) {
      const std::string add = g_kb.picker_fighters ? std::string(":") + wire::icon_codes()[(size_t)g_kb.picker_index].code + ":"
                                                   : pad::emoji()[(size_t)g_kb.picker_index];
      if (wire::char_count(g_kb.text) + wire::char_count(add) <= wire::kMaxChars) g_kb.text += add;
    } else if (vk == kVkEscape || (ctrl && vk == 'E')) g_kb.picker = false;
    return true;
  }
  if (g_kb.mute_list) {
    const int rows = (int)g_recent.size();
    if (vk == kVkUp) g_kb.mute_row = std::max(0, g_kb.mute_row - 1);
    else if (vk == kVkDown) g_kb.mute_row = std::min(std::max(rows - 1, 0), g_kb.mute_row + 1);
    else if (vk == kVkReturn) mute_toggle_row(g_kb.mute_row);
    else if (vk == kVkEscape || (ctrl && vk == 'M')) g_kb.mute_list = false;
    return true;
  }
  if (vk == kVkEscape) { g_kb.open = false; host::log("chat: keyboard line closed"); return true; }
  if (vk == kVkReturn) {
    const std::string text = g_kb.text;
    const bool team = g_kb.team;
    g_kb.open = false;
    send_locked(text, team, -1);
    return true;
  }
  if (vk == kVkBack) { wire::pop_char(g_kb.text); return true; }
  if (vk == kVkTab) { g_kb.team = !g_kb.team; return true; }
  if (ctrl && vk == 'E') { g_kb.picker = true; g_kb.picker_index = 0; return true; }
  if (ctrl && vk == 'M') { g_kb.mute_list = true; g_kb.mute_row = 0; return true; }
  return true;   // every other key types (WM_CHAR) or does nothing, and never reaches the game
}

bool char_in(uint32_t cp) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (!g_kb.open) return false;
  if (g_skip_char) {
    g_skip_char = false;
    if (cp == 'y' || cp == 'Y' || cp == 'u' || cp == 'U') return true;
  }
  if (g_kb.picker || g_kb.mute_list) return true;
  std::string one;
  wire::append_utf8(one, (int32_t)cp);
  if (cp > 0x10FFFF || wire::hidden_code_point((int32_t)cp) || (cp >= 0xD800 && cp <= 0xDFFF)) return true;
  if (wire::char_count(g_kb.text) < wire::kMaxChars) g_kb.text += one;
  return true;
}

void paste(const std::string& utf8) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (!g_kb.open) return;
  const std::string clean = wire::sanitize(utf8);
  for (size_t i = 0; i < clean.size() && wire::char_count(g_kb.text) < wire::kMaxChars;) {
    const size_t from = i;
    wire::next_code_point(clean, i);
    g_kb.text.append(clean, from, i - from);
  }
}

// On the online select (and in a room), chat folds away to nothing and back: Ctrl+H or a controller's Z + D-pad
// Down. The same switch as Settings > Online > Show chat on the select, so it is remembered. Chat Off in Settings
// turns it off everywhere.
bool can_fold_locked() { return !g_in_match && g_settings.mode != kOff && !g_offer_off && (g_room || (g_session_on && g_session.match)); }
void fold_locked() {
  g_settings.css_show = !g_settings.css_show;
  g_settings_changed = true;
  host::log("chat: on the select %s", g_settings.css_show ? "shown" : "hidden");
  if (g_settings.css_show) note("Chat shown. Ctrl+H or Z + D-pad Down hides it");
}

void neutralize_pads(PadView pads[4], unsigned keyboard_ports) {
  std::lock_guard<std::mutex> lk(g_mu);
  for (int s = 0; s < 4; ++s)
    if (g_pads[s].open || g_guard[s] || (g_kb.open && (keyboard_ports & (1u << s)))) neutral(pads[s]);
}

void filter_pads(PadView pads[4], unsigned keyboard_ports, uint32_t frame) {
  std::lock_guard<std::mutex> lk(g_mu);
  const bool step = frame != g_last_frame;
  g_last_frame = frame;
  const bool can = available_locked();
  for (int s = 0; s < 4; ++s) {
    PadView& p = pads[s];
    pad::In in;
    in.buttons = p.button;
    in.sx = p.stick_x; in.sy = p.stick_y; in.cx = p.sub_x; in.cy = p.sub_y; in.l = p.trig_l; in.r = p.trig_r;
    if (p.err != 0) {
      if (g_pads[s].open) host::log("chat: controller %d unplugged, its keyboard closed", s + 1);
      g_pads[s].open = false;
      g_guard[s] = 0;
      g_prev[s] = {};
      continue;
    }
    if (step) {
      Typer& t = g_pads[s];
      if (t.open && !can) { t.open = false; g_guard[s] = 1; }
      if (!t.open) {
        if ((in.buttons & pad::kZ) && (in.buttons & pad::kDown) && !(g_prev[s].buttons & pad::kDown) && can_fold_locked()) fold_locked();
        else if (can && (keyboard_ports & (1u << s)) == 0) {
          // In a match the keyboard needs Z + D-pad Up held together for half a second (1.0.51, a player: spamming
          // taunt with Z opened it mid-fight and the fighter stood still); on the select it opens at once.
          static int held[4] = {};
          const bool want_l = g_settings.pad_open == 1;
          const bool both = g_settings.pad_open != 2 && (in.buttons & pad::kZ) && (in.buttons & pad::kUp) &&
                            (!want_l || (in.buttons & pad::kL));
          held[s] = both ? held[s] + 1 : 0;
          const bool edge = both && !(g_prev[s].buttons & pad::kUp);
          if (g_in_match ? held[s] == 30 : edge) open_pad(s, in);
        }
      } else {
        const pad::Result r = t.keys.step(in, t.text, t.team, (int)g_recent.size());
        if (r.layout_changed) {
          g_settings.pad_layout = t.keys.layout() == pad::Layout::Grid ? 1 : 0;
          g_settings_changed = true;
        }
        if (r.mute_pick >= 0) mute_toggle_row(r.mute_pick);
        if (r.send) {
          const std::string text = t.text;
          t.open = false;
          send_locked(text, t.team, s);
        }
        if (r.close) { t.open = false; host::log("chat: controller %d keyboard closed", s + 1); }
        if (!t.open) g_guard[s] = 1;
      }
      if (g_guard[s] && !t.open && (in.buttons & 0x1F7F) == 0) g_guard[s] = 0;
      g_prev[s] = in;
    }
    if (g_pads[s].open || g_guard[s] || (g_kb.open && (keyboard_ports & (1u << s)))) neutral(p);
  }
}

unsigned typing_ports() {
  std::lock_guard<std::mutex> lk(g_mu);
  unsigned m = 0;
  for (int s = 0; s < 4; ++s) if (g_pads[s].open) m |= 1u << s;
  return m;
}

View view() {
  std::lock_guard<std::mutex> lk(g_mu);
  View v;
  v.available = available_locked();
  v.teams = g_session_on && g_session.teams;
  v.local_players = 1;
  if (g_session_on) for (const auto& p : g_session.players) if (p.local) ++v.local_players;
  v.match_players = g_session_on ? (int)g_session.players.size() + 1 : 0;
  v.settings = g_settings;
  const uint64_t now = now_ms();
  const size_t first = g_lines.size() > 40 ? g_lines.size() - 40 : 0;
  for (size_t i = first; i < g_lines.size(); ++i) {
    const Entry& e = g_lines[i];
    if (!e.self && !e.system && !e.key.empty() && muted(e.key)) continue;   // a mute hides their lines at once, old ones too
    Line l;
    l.time = time_text(e.wall, g_settings.timestamps);
    l.name = e.name;
    l.colour = e.colour;
    l.text = g_settings.hide_words && !e.system ? wire::mask_words(e.text, words()) : e.text;
    l.fighter = e.fighter;
    if (e.blocked) { l.name.clear(); l.text = "Blocked player"; l.system = true; l.fighter = -1; }   // never their words
    l.team = e.team;
    l.team_colour = e.team_colour;
    l.system = e.system;
    l.self = e.self;
    l.port = e.port;
    l.age = (float)(now - e.ms) / 1000.0f;
    v.lines.push_back(std::move(l));
  }
  if (g_kb.open && !g_capture) v.typers.push_back(g_kb);
  for (int s = 0; s < 4; ++s) if (g_pads[s].open) v.typers.push_back(g_pads[s]);
  for (const auto& r : g_recent) { v.mute_names.push_back(r.second); v.mute_on.push_back(muted(r.first)); }
  return v;
}

// ---- tests ----
bool offered() {
  std::lock_guard<std::mutex> lk(g_mu);
  read_steps();
  return !g_offer_off;
}

void test_tick() {
  std::lock_guard<std::mutex> lk(g_mu);
  read_steps();
  if (g_steps.empty()) return;
  const bool can = available_locked();
  static int logged_can = -1;
  if (logged_can != (int)can) {   // tests: why the steps wait
    logged_can = can;
    host::log("chat: test steps %s (mode %d, offered %d, in match %d, css show %d, room %d, link %d)", can ? "can run" : "wait",
              g_settings.mode, g_offer_off ? 0 : 1, g_in_match ? 1 : 0, g_settings.css_show ? 1 : 0, g_room ? 1 : 0, g_session_on && g_session.match ? 1 : 0);
  }
  if (!can) { g_available_since = 0; return; }
  const uint64_t now = now_ms();
  if (!g_available_since) g_available_since = now;
  const double t = (double)(now - g_available_since) / 1000.0;
  for (Step& s : g_steps) {
    if (s.done || t < s.at) continue;
    s.done = true;
    host::log("chat: test step %s at %.1f s", s.what.c_str(), t);
    if (s.what == "say" || s.what == "team") send_locked(s.text, s.what == "team", -1);
    else if (s.what == "burst") for (int k = 0; k < 5; ++k) send_locked(s.text + " " + std::to_string(k + 1), false, -1);
    else if (s.what == "mute") {
      bool found = false;
      if (!s.text.empty() && s.text[0] == '#') {   // "#<port>": the player at that port
        const int port = std::atoi(s.text.c_str() + 1);
        if (const Player* p = player_at((uint8_t)port)) {
          set_mute(p->key.empty() ? "name:" + p->name : p->key, p->name, true);
          found = true;
        }
      }
      if (!found) for (const auto& r : g_recent) if (r.second == s.text) { set_mute(r.first, r.second, true); found = true; break; }
      if (!found) for (const auto& p : g_session.players)
        if (p.name == s.text) { set_mute(p.key.empty() ? "name:" + p.name : p.key, p.name, true); found = true; break; }
      if (!found) host::log("chat: test mute: nobody called %s", s.text.c_str());
    } else if (s.what == "keys") {
      // The keyboard path itself: the opening key, each character, Enter.
      g_mu.unlock();
      key_down('Y', false, false, false, false);
      char_in('y');   // the opening key's own character, which the line must not take
      for (size_t i = 0; i < s.text.size();) {
        const int32_t cp = wire::next_code_point(s.text, i);
        if (cp > 0) char_in((uint32_t)cp);
      }
      key_down(kVkReturn, false, false, false, false);
      g_mu.lock();
    }
  }
}

}  // namespace chat

// SPDX-License-Identifier: GPL-2.0-or-later
#include "yg_page.h"
#include "chat.h"
#include "slippi_online.h"
#include "yougame_link.h"
#include "../host/host.h"
#include "../host/lobby_beta.h"
#include "../host/test_env.h"
#include <fstream>
#include <iterator>
#include <atomic>
#include <cmath>
#include <chrono>
#include <mutex>
#include <thread>

namespace yg_page {
namespace {
std::mutex g_mx;
yg_panel::Model g_model;
yg_panel::Image g_img[3];
uint32_t g_serial = 0;
std::string g_view;                 // the last muLobbyView answer
std::string g_chat_key;             // what the chat lines were when the images were made
bool g_dirty = true;
std::atomic<bool> g_worker{false};
float g_spin_v = 0;                 // the carousel's speed (the spring)
float g_spin_target = 0;
uint32_t g_car_serial = 0;
yg_panel::Image g_car;
yg_panel::Image g_list;              // NC3's list, while open
std::atomic<int64_t> g_asked_ms{0};
std::string g_join_typed;             // Enter on the Join bar: what to join (taken by join_typed)
int64_t now_ms() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

void worker() {
  int last_log = -1;
  while (now_ms() - g_asked_ms.load() < 5000) {
    // Hidden runs: MELEE_TEST_LOBBY_VIEW=<file> answers in the launcher's place (the same JSON muLobbyView gives).
    std::string view;
    if (const char* f = host::test_env::getenv("MELEE_TEST_LOBBY_VIEW"); f && *f) {
      std::ifstream in(f); view.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    } else view = yougame::lobby_view_json();
    {
      std::lock_guard<std::mutex> lock(g_mx);
      if (!view.empty() && view != g_view) { g_view = view; yg_panel::read_view(view, &g_model); g_dirty = true; }
      const int rooms = (int)g_model.rooms.size();
      if (rooms != last_log) { host::log("yougame page (beta): the launcher's lobby: %d online, %zu friends, %d rooms", g_model.online, g_model.friends.size(), rooms); last_log = rooms; }
    }
    for (int i = 0; i < 30 && now_ms() - g_asked_ms.load() < 5000; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  g_worker = false;
}
// The game's chat lines (oldest first) as the panel shows them, and a key that changes when they do.
std::vector<yg_panel::ChatLine> chat_lines(std::string* key) {
  std::vector<yg_panel::ChatLine> out;
  const chat::View v = chat::view();
  for (const auto& l : v.lines) {
    yg_panel::ChatLine c;
    c.tag = l.system ? "Note" : l.team ? "Team" : "All";
    c.channel = l.system ? 0 : l.team ? 1 : 0;
    c.name = l.system ? std::string() : l.name;
    c.text = l.text;
    out.push_back(c);
    *key += c.tag + c.name + ":" + c.text + "\n";
  }
  return out;
}
}  // namespace

bool on() { return host::lobby_beta(); }

uint32_t poll() {
  if (!on()) return 0;
  g_asked_ms = now_ms();
  if (!g_worker.exchange(true)) std::thread(worker).detach();
  std::string key;
  std::vector<yg_panel::ChatLine> lines = chat_lines(&key);
  std::lock_guard<std::mutex> lock(g_mx);
  if (key != g_chat_key) { g_chat_key = key; g_model.chat = std::move(lines); g_dirty = true; }
  {   // a HUD switch changed in Settings: the pictures again
    const int hud = (chat::hud_shows(chat::kHudPanel) ? 1 : 0) | (chat::hud_shows(chat::kHudPlayers) ? 2 : 0) | (chat::hud_shows(chat::kHudParty) ? 4 : 0) |
                    (chat::hud_shows(chat::kHudCards) ? 8 : 0) | (chat::hud_shows(chat::kHudChat) ? 16 : 0) | (chat::settings().face_plates ? 32 : 0) | (chat::settings().panel_skin << 6);
    static int last = -1;
    if (hud != last) { last = hud; g_dirty = true; }
  }
  {   // the Join bar (the YouGame style): the line typed on the PC keyboard, and what its Enter, Escape or Down did
    if (g_model.area == 5) {
      const std::string typed = chat::capture_text();
      if (typed != g_model.join_text) { g_model.join_text = typed; g_dirty = true; }
      std::string done;
      const int ev = chat::capture_event(&done);
      if (ev == 1 && !done.empty()) {
        g_join_typed = done;   // joined outside this lock (the poll's caller)
        chat::capture_open(done);
      } else if (ev == 1) chat::capture_open(std::string());
      else if (ev == 2) { g_model.area = 0; g_model.focus = -1; g_dirty = true; }
      else if (ev == 3) {
        const int rooms = (int)yg_panel::tab_rooms(g_model).size();
        if (rooms > 0) { g_model.area = 2; g_model.focus = 0; } else chat::capture_open(g_model.join_text);
        g_dirty = true;
      }
    } else if (chat::capture_active()) chat::capture_close();
    if (g_model.layout != 1 && g_model.area == 5) { g_model.area = 0; g_dirty = true; }
  }
  if (g_dirty) {
    g_dirty = false;
    // Settings > Online > Online HUD: a hidden piece is no picture (the page then shows as without the beta)
    g_model.show_cards = chat::hud_shows(chat::kHudCards);
    g_model.show_chat = chat::hud_shows(chat::kHudChat);
    g_model.plates = chat::settings().face_plates;
    g_model.skin = chat::settings().panel_skin == 1 ? 1 : 0;
    g_model.layout = chat::settings().panel_skin == 2 ? 1 : 0;   // the YouGame style (OJ1F)
    g_img[0] = chat::hud_shows(chat::kHudPanel) ? yg_panel::panel(g_model) : yg_panel::Image{};
    g_img[1] = chat::hud_shows(chat::kHudPlayers) ? yg_panel::top_line(g_model) : yg_panel::Image{};
    g_img[2] = !chat::hud_shows(chat::kHudParty) || g_model.layout == 1 ? yg_panel::Image{} : yg_panel::party_chip(g_model);   // OJ1F has no party chip
    g_car = chat::hud_shows(chat::kHudPanel) ? yg_panel::carousel(g_model) : yg_panel::Image{};
    if (++g_car_serial == 0) g_car_serial = 1;
    g_list = yg_panel::players_list(g_model);   // NC3, while open
    if (++g_serial == 0) g_serial = 1;
  }
  // The carousel's spring (critically damped, a 60 Hz step): a turn glides and settles on a friend.
  if (yg_panel::carousel_on(g_model) && (std::fabs(g_spin_target - g_model.spin) > 0.002f || std::fabs(g_spin_v) > 0.002f)) {
    const float w = 14.0f, dt = 1.0f / 60.0f;
    g_spin_v += (w * w * (g_spin_target - g_model.spin) - 2 * w * g_spin_v) * dt;
    g_model.spin += g_spin_v * dt;
    if (std::fabs(g_spin_target - g_model.spin) <= 0.002f && std::fabs(g_spin_v) <= 0.002f) { g_model.spin = g_spin_target; g_spin_v = 0; }
    g_car = chat::hud_shows(chat::kHudPanel) ? yg_panel::carousel(g_model) : yg_panel::Image{};
    if (++g_car_serial == 0) g_car_serial = 1;
  }
  return g_serial;
}
uint32_t carousel_serial() { std::lock_guard<std::mutex> lock(g_mx); return g_car.gx.empty() ? 0 : g_car_serial; }
int area() { std::lock_guard<std::mutex> lock(g_mx); return g_model.area; }
int panel_enter() {
  std::lock_guard<std::mutex> lock(g_mx);
  const int rooms = (int)yg_panel::tab_rooms(g_model).size();
  if (g_model.layout == 1) {   // the YouGame style: the lobbies, else the Join bar
    g_model.area = rooms > 0 ? 2 : 5; g_model.focus = rooms > 0 ? 0 : -1;
    if (g_model.area == 5) chat::capture_open(g_model.join_text);
    g_dirty = true;
    return g_model.area;
  }
  g_model.area = !g_model.friends.empty() ? 1 : rooms > 0 ? 2 : 4;   // nothing else: the players-online line
  g_model.focus = g_model.area == 2 ? 0 : -1;
  g_dirty = true;
  return g_model.area;
}
int panel_up() {
  std::lock_guard<std::mutex> lock(g_mx);
  if (g_model.layout == 1) {   // the YouGame style: above the first lobby is the Join bar
    if (g_model.area == 2 && g_model.focus > 0) --g_model.focus;
    else if (g_model.area == 2) { g_model.area = 5; g_model.focus = -1; chat::capture_open(g_model.join_text); }
    g_dirty = true;
    return g_model.area;
  }
  if (g_model.area == 3) { if (g_model.pick > 0) --g_model.pick; g_dirty = true; return g_model.area; }
  if (g_model.area == 1) { g_model.area = 4; g_dirty = true; return g_model.area; }   // the players-online line
  if (g_model.area == 2 && g_model.focus > 0) --g_model.focus;
  else if (g_model.area == 2 && !g_model.friends.empty()) { g_model.area = 1; g_model.focus = -1; }
  g_dirty = true;
  return g_model.area;
}
int panel_down() {
  std::lock_guard<std::mutex> lock(g_mx);
  const int rooms = (int)yg_panel::tab_rooms(g_model).size();
  if (g_model.layout == 1) {
    if (g_model.area == 5 && rooms > 0) { chat::capture_close(); g_model.area = 2; g_model.focus = 0; }
    else if (g_model.area == 2 && g_model.focus + 1 < rooms) ++g_model.focus;
    g_dirty = true;
    return g_model.area;
  }
  if (g_model.area == 3) { if (g_model.pick + 1 < (int)g_model.players.size()) ++g_model.pick; g_dirty = true; return g_model.area; }
  if (g_model.area == 4) { g_model.area = g_model.friends.empty() ? (rooms > 0 ? 2 : 4) : 1; if (g_model.area == 2) g_model.focus = 0; g_dirty = true; return g_model.area; }
  if (g_model.area == 1 && rooms > 0) { g_model.area = 2; g_model.focus = 0; }
  else if (g_model.area == 2 && g_model.focus + 1 < rooms) ++g_model.focus;
  g_dirty = true;
  return g_model.area;
}
void panel_turn(int step) {
  std::lock_guard<std::mutex> lock(g_mx);
  if (g_model.area != 1 || g_model.friends.empty()) return;
  if (yg_panel::carousel_on(g_model)) g_spin_target += (float)step;   // endless: the spin wraps, never stops at an end
  else g_model.spin = g_spin_target = (float)std::max(0, std::min((int)g_model.friends.size() - 1, (int)std::lround(g_model.spin) + step));   // the faces: one of three
  g_dirty = true;
}
// A on the players-online line opens the list; A in the list joins that player's game (their room, else theirs by code).
bool players_open() { std::lock_guard<std::mutex> lock(g_mx); if (g_model.area != 4) return false; g_model.area = 3; g_model.pick = 0; g_dirty = true; return true; }
bool players_close() { std::lock_guard<std::mutex> lock(g_mx); if (g_model.area != 3) return false; g_model.area = 4; g_dirty = true; return true; }
bool join_player() {
  std::string target, name;
  {
    std::lock_guard<std::mutex> lock(g_mx);
    if (g_model.area != 3 || g_model.pick < 0 || g_model.pick >= (int)g_model.players.size()) return false;
    const yg_panel::Player& p = g_model.players[g_model.pick];
    target = !p.room.empty() ? p.room : !p.code.empty() ? p.code : p.name; name = p.name;
  }
  if (target.empty()) return false;
  host::log("yougame page (beta): joining %s from the players online: %s", name.c_str(), target.c_str());
  return slippi::online::join_friends_typed(target);
}
bool join_friend() {
  std::string room, code, name, where;
  {
    std::lock_guard<std::mutex> lock(g_mx);
    if (g_model.area != 1 || g_model.friends.empty()) return false;
    // without the carousel (three or fewer) the front is the first; with it, the one in front
    const int i = yg_panel::carousel_front(g_model);   // the friend in front, or the face picked among three
    if (i < 0) return false;
    const yg_panel::Friend& f = g_model.friends[i];
    room = f.room; code = f.code; name = f.name; where = f.where;
  }
  // Owner 12-04: their game first (the room they are in: its host puts you in at the next match, a match in progress
  // is watched once YouGame turns on watching rooms), else their own room by their code, else by their name.
  const std::string target = !room.empty() ? room : !code.empty() ? code : name;
  if (target.empty()) return false;
  host::log("yougame page (beta): joining %s (%s): %s", name.c_str(), where.c_str(), target.c_str());
  return slippi::online::join_friends_typed(target);
}
const yg_panel::Image& image(int which) { static const yg_panel::Image none; return which == 4 ? g_list : which == 3 ? g_car : which >= 0 && which < 3 ? g_img[which] : none; }
void tab(int to) {
  std::lock_guard<std::mutex> lock(g_mx);
  const int t = to < 0 ? 1 - g_model.tab : (to ? 1 : 0);
  if (t != g_model.tab) {
    g_model.tab = t; g_dirty = true;
    // in the room list it stays there, on the tab's first room (or the friends when the tab has none)
    const int rooms = (int)yg_panel::tab_rooms(g_model).size();
    if (g_model.area == 2) { g_model.focus = rooms > 0 ? 0 : -1; if (!rooms) g_model.area = g_model.friends.empty() ? 0 : 1; }
    else g_model.focus = -1;
  }
}
int focus_set(int f) {
  std::lock_guard<std::mutex> lock(g_mx);
  if (f < 0) { if (g_model.area == 5) chat::capture_close(); g_model.area = 0; }
  const int n = (int)yg_panel::tab_rooms(g_model).size();
  const int v = n == 0 ? -1 : std::max(-1, std::min(f, n - 1));
  if (v != g_model.focus) { g_model.focus = v; g_dirty = true; }
  return g_model.focus;
}
int focus_step(int step) { int f; { std::lock_guard<std::mutex> lock(g_mx); f = g_model.focus; } return focus_set(std::max(0, f + step)); }
int focus() { std::lock_guard<std::mutex> lock(g_mx); return g_model.focus; }
int rooms_shown() { std::lock_guard<std::mutex> lock(g_mx); return (int)yg_panel::tab_rooms(g_model).size(); }
bool join_focus() {
  std::string code, name;
  {
    std::lock_guard<std::mutex> lock(g_mx);
    const std::vector<int> list = yg_panel::tab_rooms(g_model);
    if (g_model.focus < 0 || g_model.focus >= (int)list.size()) return false;
    const yg_panel::Room& r = g_model.rooms[list[g_model.focus]];
    code = r.code.empty() ? r.host : r.code; name = r.name;
  }
  if (code.empty()) return false;
  host::log("yougame page (beta): joining \"%s\" (%s)", name.c_str(), code.c_str());
  return slippi::online::join_friends_typed(code);
}
void closed() { g_asked_ms = 0; chat::capture_close(); std::lock_guard<std::mutex> lock(g_mx); g_model.focus = -1; if (g_model.area == 5) g_model.area = 0; g_dirty = true; }
int layout() { std::lock_guard<std::mutex> lock(g_mx); return g_model.layout; }
// A on the Join bar (a controller), or Enter on it: the typed name, code or link, by the typed-code route.
bool join_typed() {
  std::string text;
  { std::lock_guard<std::mutex> lock(g_mx); text = g_join_typed.empty() ? g_model.join_text : g_join_typed; g_join_typed.clear(); }
  if (text.empty()) return false;
  // an invite link: its last part is the room's code
  const size_t slash = text.find_last_of('/');
  if (slash != std::string::npos && slash + 1 < text.size()) text = text.substr(slash + 1);
  host::log("yougame page (beta): joining \"%s\" from the Join bar", text.c_str());
  return slippi::online::join_friends_typed(text);
}
bool join_typed_pending() { std::lock_guard<std::mutex> lock(g_mx); return !g_join_typed.empty(); }

// ---- The mouse on the page (Beta, owner 12-04 "full mouse control"). Places are those of a 1440 x 1080 capture, where
// the shim draws each picture (sourceport/game/shim/mu_yg_panel.inc yg_img), and inside the pictures yg_panel's own.
namespace {
enum HitKind { kHitNone, kHitTop, kHitListRow, kHitList, kHitFace, kHitCarLeft, kHitCarRight, kHitCarFront, kHitTabs, kHitRoom, kHitPanel, kHitJoin };
struct Hit { HitKind kind = kHitNone; int index = -1; };
constexpr float kPanelX = 965, kPanelY = 290, kPanelW = 360, kPanelH = 510;   // the shim's yg_img[0]
constexpr float kPanelHOJ = 436;   // its height in the YouGame style
constexpr float kTopX = 108, kTopY = 32, kTopW = 409, kTopH = 36.5f;         // yg_img[1]
constexpr float kListX = 104, kListY = 234, kListW = 423, kListH = 463;      // yg_img[4]

Hit hit_at(const yg_panel::Model& m, bool panel_shown, bool top_shown, float cx, float cy) {
  Hit h;
  if (m.area == 3 && cx >= kListX && cx < kListX + kListW && cy >= kListY && cy < kListY + kListH) {   // NC3, over the rows
    const float ly = (cy - kListY) * 464.0f / kListH;
    const int rows = 7, n = (int)m.players.size();
    const int first = std::max(0, std::min(m.pick - rows / 2, n - rows));
    const int k = (int)std::floor((ly - 46.0f) / 52.0f);
    if (ly >= 46.0f && k < rows && first + k < n) { h.kind = kHitListRow; h.index = first + k; }
    else h.kind = kHitList;
    return h;
  }
  const float top_y = m.layout == 1 ? 198.0f : kTopY;   // the shim's place for the line in the YouGame style
  if (top_shown && cx >= kTopX && cx < kTopX + kTopW && cy >= top_y && cy < top_y + kTopH) { h.kind = kHitTop; return h; }
  if (m.layout == 1) {   // OJ1F: 492 x 596 texels over 413 x 500 (mu_yg_panel.inc), its places 1.23 times the mockup's
    if (!panel_shown || cx < kPanelX || cx >= kPanelX + kPanelW || cy < kPanelY || cy >= kPanelY + kPanelHOJ) return h;
    const float k = 492.0f / 400.0f, ty = (cy - kPanelY) * 596.0f / kPanelHOJ;
    h.kind = kHitPanel;
    if (ty >= 6 * k && ty < 46 * k) { h.kind = kHitJoin; return h; }
    const std::vector<int> rooms = yg_panel::tab_rooms(m);
    const int shown = std::min<int>((int)rooms.size(), 4), first = m.focus >= shown ? m.focus - shown + 1 : 0;
    const int row = (int)std::floor((ty - 96 * k) / (48 * k));
    if (ty >= 96 * k && row < shown && first + row < (int)rooms.size()) { h.kind = kHitRoom; h.index = first + row; }
    return h;
  }
  if (!panel_shown || cx < kPanelX || cx >= kPanelX + kPanelW || cy < kPanelY || cy >= kPanelY + kPanelH) return h;
  // inside the panel, in its own texels (492 x 700), and NF4's measures (450 x 637) as panel() uses them
  const float tx = (cx - kPanelX) * 492.0f / kPanelW, ty = (cy - kPanelY) * 700.0f / kPanelH;
  auto X = [](float v) { return v * 492.0f / 450.0f; };
  auto Y = [](float v) { return v * 700.0f / 637.0f; };
  h.kind = kHitPanel;
  if (yg_panel::carousel_on(m)) {
    if (ty >= 39.0f && ty < 155.0f) h.kind = tx < 492.0f / 3 ? kHitCarLeft : tx >= 492.0f * 2 / 3 ? kHitCarRight : kHitCarFront;
  } else if (ty >= Y(40) && ty < Y(145)) {
    const float cols[3] = {X(85), X(225), X(364)};
    for (int i = 0; i < (int)m.friends.size() && i < 3; ++i)
      if (std::fabs(tx - cols[i]) < X(68)) { h.kind = kHitFace; h.index = i; }
  }
  if (h.kind != kHitPanel) return h;
  if (ty >= Y(150) && ty < Y(181)) { h.kind = kHitTabs; return h; }
  const std::vector<int> list = yg_panel::tab_rooms(m);
  const bool compact = list.size() > 3;
  const float row_h = compact ? Y(32) : Y(49), step = compact ? Y(36) : Y(55);
  const int shown = std::min<int>((int)list.size(), compact ? 5 : 3);
  const int first = m.focus >= shown ? m.focus - shown + 1 : 0;
  for (int k = 0; k < shown && first + k < (int)list.size(); ++k) {
    const float y = Y(186) + k * step;
    if (ty >= y && ty < y + row_h && tx >= X(15) && tx < X(434)) { h.kind = kHitRoom; h.index = first + k; }
  }
  return h;
}
}  // namespace

MouseResult mouse(float cx, float cy, bool have, bool moved, int left, int right, int wheel) {
  MouseResult r;
  Hit h;
  {
    std::lock_guard<std::mutex> lock(g_mx);
    h = have ? hit_at(g_model, !g_img[0].gx.empty(), !g_img[1].gx.empty(), cx, cy) : Hit{};
    // hover: the cursor follows the hand (only when the mouse moved, so a controller keeps its place)
    if (moved) {
      const int area_was = g_model.area, focus_was = g_model.focus, pick_was = g_model.pick;
      switch (h.kind) {
        case kHitTop: if (g_model.area != 3) g_model.area = 4; break;
        case kHitListRow: g_model.pick = h.index; break;
        case kHitFace: g_model.area = 1; g_model.focus = -1; g_model.spin = g_spin_target = (float)h.index; break;
        case kHitCarLeft: case kHitCarRight: case kHitCarFront: g_model.area = 1; g_model.focus = -1; break;
        case kHitRoom: g_model.area = 2; g_model.focus = h.index; break;
        case kHitJoin: break;   // a click puts the cursor on the bar
        case kHitNone: if (g_model.area != 0 && g_model.area != 3) { g_model.area = 0; g_model.focus = -1; } break;
        default: break;
      }
      if (g_model.area != area_was || g_model.focus != focus_was || g_model.pick != pick_was) { g_dirty = true; r.sound = 1; }
    }
  }
  // the wheel: the carousel turns, the rooms and the players list scroll; elsewhere the menu's Up / Down
  for (; wheel != 0; wheel += wheel > 0 ? -1 : 1) {
    const int step = wheel > 0 ? -1 : 1;
    if (h.kind == kHitCarLeft || h.kind == kHitCarRight || h.kind == kHitCarFront || h.kind == kHitFace) { panel_turn(step); r.sound = 1; }
    else if (h.kind == kHitRoom || h.kind == kHitTabs) { focus_step(step); r.sound = 1; }
    else if (h.kind == kHitListRow || h.kind == kHitList) { if (step < 0) panel_up(); else panel_down(); r.sound = 1; }
    else if (h.kind == kHitNone) r.wheel += wheel > 0 ? 1 : -1;
  }
  for (; right > 0; --right) {   // B: the list closes first; in the panel, out of it; else the menu's own B
    if (players_close()) { r.sound = 3; continue; }
    if (h.kind != kHitNone) { focus_set(-1); r.sound = 3; continue; }
    ++r.right;
  }
  for (; left > 0; --left) {
    bool ok = false;
    switch (h.kind) {
      case kHitTop: { std::lock_guard<std::mutex> lock(g_mx); g_model.area = 4; } ok = players_open(); r.joined = 4; break;
      case kHitListRow: ok = join_player(); r.joined = 3; break;
      case kHitList: continue;
      case kHitFace: case kHitCarFront: ok = join_friend(); r.joined = 1; break;
      case kHitCarLeft: panel_turn(-1); r.sound = 1; continue;
      case kHitCarRight: panel_turn(1); r.sound = 1; continue;
      case kHitTabs: tab(-1); r.sound = 1; continue;
      case kHitRoom: ok = join_focus(); r.joined = 2; break;
      case kHitJoin: {   // the Join bar: the cursor goes there and the keyboard types into it
        std::lock_guard<std::mutex> lock(g_mx);
        if (g_model.area != 5) { g_model.area = 5; g_model.focus = -1; chat::capture_open(g_model.join_text); g_dirty = true; }
        r.sound = 1;
        continue;
      }
      case kHitPanel: continue;
      case kHitNone:
        if (players_close()) { r.sound = 3; continue; }   // a click beside the open list closes it
        {   // on the menu's rows: the click is theirs, so the panel's cursor leaves first
          std::lock_guard<std::mutex> lock(g_mx);
          if (g_model.area != 0) { g_model.area = 0; g_model.focus = -1; g_dirty = true; }
        }
        ++r.left;
        continue;
    }
    r.sound = ok ? 2 : 3;
    if (!ok) r.joined = -1;
  }
  return r;
}
}  // namespace yg_page

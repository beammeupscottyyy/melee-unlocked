// Arena rooms for Slippi Direct (see slippi_arena.h).
// SPDX-License-Identifier: GPL-2.0-or-later
#include "slippi_arena.h"
#include "../host/mu_plugin.h"
#include "arena_feed.h"
#include "slippi_net.h"
#include "slippi_online.h"
#include "native_practice.h"
#include "host.h"
#include "window.h"
#include "test_env.h"
#include "yougame_link.h"
#include "yougame_friends_lobby.h"
#include "lobby_code.h"
#include "yougame_lobby_setup.h"
#include "slippi_stage_pool.h"
#include "../gx/render_options.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <thread>
#include "chat.h"   // chat lines over the room (kChat)

namespace slippi::arena {
namespace feed = slippi::arena_feed;
void invite_on_open_tick();   // the launcher's Challenge (below, outside the unnamed namespace)
void lobby_now_tick();        // User/lobby-now.json for the launcher
void watch_feed(const uint8_t* data, size_t size);
extern std::atomic<int> g_css_mode;

namespace {

std::string launcher_room, launcher_ready;
bool launcher_host = false, launcher_opened = false;

// Players a room takes before it refuses the next: kRoomLimit. Tests only: MELEE_TEST_ARENA_ROOM_LIMIT
// (2 to kRoomLimit) lowers it, so the refusal is proven with real games inside the limit of 8 games.
int room_limit() {
  static const int n = [] {
    const char* v = host::test_env::getenv("MELEE_TEST_ARENA_ROOM_LIMIT");
    const int k = v ? std::atoi(v) : 0;
    return k >= 2 && k <= kRoomLimit ? k : kRoomLimit;
  }();
  return n;
}

// Room message kinds (first byte of an NP_MSG_MU_ARENA payload).
enum Msg : uint8_t { kHello = 1, kWelcome = 2, kRoomState = 3, kAction = 4, kReport = 5, kPings = 6, kFeed = 7,
                     kClosed = 8,     // kClosed: the host left, the room is over
                     kScore = 9,      // the game's stocks and percent (warm-up room strip); older builds ignore it
                     kWarmup = 10,    // member -> host: this member is in Training (1) or back (0)
                     kWarming = 11,   // host -> everyone: who is warming up, a bit per member id (older builds ignore both)
                     kMeshReady = 12, // fighter -> host: a free-for-all of three on Slippi: my pairs met, my port is free (then the games count)
                     kMeshGo = 13,    // host -> the fighters: everyone is ready, start the match now (the games count)
                     // The Lobby (owner 11-27), YouGame with no app, by connect code:
                     kRedirect = 14,  // a door -> whoever arrives on its owner's code room: the lobby that owner is in
                     kKicked = 15,    // host -> member: the host removed this member
                     kInvite = 16,    // a messenger -> everyone in the invited player's code room: come to this lobby
                     kReady = 17,     // member -> host: this player is locked in on the select (1) or not (0)
                     kHostHere = 18,  // host -> everyone in the room, every few seconds: this connection holds it
                     kMedia = 19,     // Together (the SHFFL plugin): member -> host the message; host -> everyone
                                      // origin id + message. Taken only while the plugin is loaded (else ignored, as before).
                     kNote = 20,      // host -> a member: one line for that player (a couch player refused); older builds ignore it
                     // Public Lobbies (owner 11-28), on the board (a room everyone looking can see):
                     kListing = 21,   // a public Lobby's host -> the board, every 3 s: what it plays and how many it needs
                     kMove = 22,    // host -> its members: this team goes to that Lobby (two teams of one size meet)
                     kReadyAll = 23,  // host -> everyone: who is locked in on the select, a bit per member id (older builds ignore it)
                     // Chat (chat.h), well clear of the room's own kinds: member -> host a chat_wire message; host ->
                     // every other member the same with the sender's member id first. Older builds drop both.
                     kChat = 0x40 };
enum Report : uint8_t { kStarted = 1, kEnded = 2 };
constexpr uint64_t kRetryMs = 1500;

struct Link {
  std::unique_ptr<NetplayClient> np;
  std::unique_ptr<Matchmaking> mm;   // a real room: the Direct-style search that makes this link
  std::string code;            // a real room: the friend at the other end
  uint8_t id = kNone;          // the member at the other end (host side), kNone until its hello
  int test_peer = -1;          // test rooms: the other member's index
  uint64_t retry_at = 0;
  uint64_t ready_at = 0;       // when it came up: a link up this long with no hello answered is reopened
  uint64_t refused_at = 0;     // a full room said no on this link (either way): dropped 3 s later
  bool was_ready = false, hello_sent = false;
  uint8_t wire = kWireLegacy;  // host side: the room wire this member reads (its hello says; older builds say nothing)
  std::string yg;              // under YouGame: the connection at the other end, in the arena's own room
};

template <class T> void drop_later(std::unique_ptr<T>& p) {
  if (p) std::thread([q = std::move(p)]() mutable { q.reset(); }).detach();   // their threads join off this one
}

struct Test { bool on = false; int index = 0, count = 0, base = 0; uint8_t character = 2; } g_test;

// Simulation thread.
bool g_active = false, g_hosting = false;
std::string g_notice;            // a line for the player beside the room tab (a full room), until g_notice_until
uint64_t g_notice_until = 0;
std::function<void()> g_friends_exit;   // the host's way from the Friends lobby's select to the online select
uint64_t g_open_on_arrival = 0;         // until then: open the room once on the online select (FromFriends)
bool g_close_room = false;       // a full room refused this player: leave it at the next tick
bool g_member_closed = false;    // the host said the room is over
const char* g_closed_reason = nullptr;   // a member's room ended (host gone): closed after the links are read
std::string g_code, g_name;
uint8_t g_self = kNone;
Room g_room;
uint32_t g_sent_rev = 0xFFFFFFFFu;
std::vector<Link> g_links;                 // host: one per member; member: the one to the host
std::vector<uint8_t> g_codes;
std::function<void*(const std::string&)> g_launch_viewer;
feed::Sender g_sender;
bool g_sending = false;                    // this game's recording goes out as the feed
feed::Receiver g_receiver;
uint32_t g_receiver_tag = 0;
bool g_viewer_open_for_tag = false;
HANDLE g_viewer = nullptr;
uint32_t g_ended_tag = 0, g_started_tag = 0;   // the host's: reports already applied
uint32_t g_my_tag = 0;                    // this game's own recording
bool g_my_online = false;                 // and it is an online match
std::string g_my_opp;                     // the opponent it is against (the room may move on first)
Ring g_my_kind = Ring::Singles;           // and the ring's kind in it
// A free-for-all's end: a loser's report says nothing about who won, so the host waits for the
// winner's (a few seconds), then counts the game as having no winner.
uint32_t g_pending_end_tag = 0;
uint64_t g_pending_end_ms = 0;
std::atomic<bool> g_css_ffa{false};       // the room's next game is a free-for-all (the select reads it)
// A Slippi free-for-all of three pairs its fighters up itself (Mesh, below steer_match).
void mesh_reset();
uint8_t first_person();   // the first person in the ring (Pro AI seats, below)
void clear_plan();        // drops the room's Pro AI setup (below)
void mesh_clear_peer();
void mesh_note_ready(uint8_t id, uint32_t games);
void mesh_go(uint32_t games);

uint8_t g_port_team[4] = {0, 0, 0, 0};    // each port's team in it (Game Start)
std::vector<uint8_t> g_table;             // its command table event, for a sender made at Game Start
bool g_wait_room = false;                 // a member's game ended: wait for the room to say what is next
void* g_yield_to = nullptr;               // this room joins the room at the other end of that link
uint64_t g_next_match_ms = 0, g_next_pings_ms = 0;
std::atomic<bool> g_search_busy{false};
std::atomic<uint64_t> g_room_over_ms{0};   // when this game was last put out of a room (0 never)
std::atomic<uint16_t> g_css_pick{0xFF00};   // character << 8 | costume, kNone character: none
uint64_t g_test_wait_since = 0;
// Under YouGame the room is the arena's own YouGame room (yougame::arena_room) and every link is a
// connection in it; there are no Slippi links, searches or codes. Simulation thread.
bool g_yg = false;
bool g_yg_seen_host = false;      // a member: the host was in the room's roster (gone after that: closed)
bool g_yg_invite = false;         // the host asked to invite while the room was still opening
int g_yg_invite_seen = 0;         // the invite's last state shown
uint64_t g_yg_close_at = 0;       // a room left: closed once the goodbye has gone out
// ---- the Lobby (owner 11-27): YouGame with no app, everyone by connect code ----
// Every player's own code names a room (arena_by_code_room): their lobby, open while they are on the select. A
// friend's code takes this player to wherever that friend is: the friend's door (a second connection on their own
// code's room while they are in another lobby) sends them on. Nobody answers anything. The host is the lowest
// member left; leaving hands it on. Members find the host by a hello to everyone (whoever holds the room answers).
bool g_lobby = false;                 // this room is a by-code lobby
std::string g_room_code;              // the YouGame room it is in
std::string g_host_conn, g_host_code; // a member: the host's connection and its player id
uint64_t g_hello_since = 0, g_hello_at = 0, g_hostmsg_at = 0;
struct LobbyJoin { std::string code; int hops = 0; uint64_t retry_at = 0; } g_join;   // the friend this player went to
bool g_home_left = false;             // left a lobby on this visit to the select: no lobby of its own again yet
bool g_keep_room = false;             // the ARENA card asked for a room on this visit: do not close it
uint64_t g_home_retry_at = 0;
struct LobbyInvite { std::string from, from_code, room; uint64_t until = 0; } g_invite;   // a friend's, waiting
struct LobbyMessenger { std::string target, room; uint64_t until = 0, next_at = 0; int sent = 0; } g_msgr;
std::map<std::string, uint64_t> g_kicked;   // host: the players it removed, refused until then
std::string g_kicked_room;                  // this player was removed from that room, until g_kicked_until
uint64_t g_kicked_until = 0;
std::map<std::string, uint64_t> g_door_told;   // the door: when each connection was last sent on (for g_door_room)
std::map<std::string, std::string> g_member_yg; // host: each member's YouGame code (their hello), by member code
std::string g_door_room;
uint64_t g_door_retry_at = 0;
std::array<bool, kMaxMembers> g_ready{};    // host: who is locked in on the select (kReady)
bool g_ready_sent = false;
uint64_t g_ready_at = 0;
std::string g_afk_key;
uint64_t g_afk_since = 0;
std::string g_toast;                        // a short line the panel shows over the match too
uint64_t g_toast_until = 0;
void lobby_member_links(const std::vector<yougame::arena_room::Seat>& seats, const std::string& me);
void lobby_member_message(const std::string& from, const std::vector<uint8_t>& m, const std::vector<yougame::arena_room::Seat>& seats);
bool lobby_host_message(const std::string& from, const std::vector<uint8_t>& m, const std::vector<yougame::arena_room::Seat>& seats);
void lobby_note_join(const std::string& name);
void toast(const std::string& line, uint64_t ms);
std::string upper(std::string s);
// Warm-up room: this member is in Training; the viewer window waits for the way back (unless the
// setting keeps it open). The game's score from the first fighter (kScore), for the room's strip.
bool g_warming = false;
LiveScore g_score;
uint32_t g_score_tag = 0;
uint16_t g_warming_mask = 0;      // who in the room is warming up (the host's word), a bit per member id
uint16_t g_warming_sent = 0xFFFF; // the host: the mask everyone last got
uint16_t g_ready_mask = 0;        // who is locked in on the select (the host's word; the host's own from g_ready)
uint16_t g_ready_mask_sent = 0xFFFF;
uint64_t g_ready_mask_at = 0;
// The sender's side: the fighters' stocks and percent per recent frame, sent once a frame is final.
struct ScoreFrame { int32_t frame = INT32_MIN; uint8_t present = 0, stocks[4] = {}; float percent[4] = {}; };
ScoreFrame g_score_ring[32];
uint8_t g_score_char[4] = {0xFF, 0xFF, 0xFF, 0xFF}, g_score_costume[4] = {};
std::string g_score_name[4];   // each port's name from the Game Start (display name, else the code's tag)

// A Game Start name field (Shift-JIS, NUL padded) as plain text: ASCII kept, the full-width letters,
// digits and '#' turned into ASCII, anything else left out.
std::string sjis_ascii(const uint8_t* p, size_t n) {
  std::string out;
  for (size_t i = 0; i < n && p[i]; ++i) {
    const uint8_t c = p[i];
    if (c < 0x80) { if (c >= 0x20) out.push_back((char)c); continue; }
    if (i + 1 >= n) break;
    const unsigned w = (unsigned)(c << 8) | p[i + 1];
    ++i;
    if (w >= 0x824F && w <= 0x8258) out.push_back((char)('0' + (w - 0x824F)));
    else if (w >= 0x8260 && w <= 0x8279) out.push_back((char)('A' + (w - 0x8260)));
    else if (w >= 0x8281 && w <= 0x829A) out.push_back((char)('a' + (w - 0x8281)));
    else if (w == 0x8194) out.push_back('#');
    else if (w == 0x8140) out.push_back(' ');
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}
int32_t g_score_sent_frame = INT32_MIN;
ScoreFrame g_score_sent;   // the values last sent: a change goes out at once (stocks or whole percent)

// The room's match window (host::options.spectate): it simulates the game itself, so the stocks and
// percent it shows exist only here. Each frame's are sent to the game that opened it (the warm-up
// panel shows exactly them): at once on a change, else twice a second.
void viewer_score_event(const uint8_t* data, uint32_t size) {
  static uint8_t present = 0, stocks[4] = {};
  static uint16_t percent[4] = {};
  static uint64_t sent = ~0ull;
  static int32_t sent_frame = INT32_MIN;
  const auto get32 = [](const uint8_t* q) { return (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3]; };
  const uint8_t* p = data + 1;
  const uint32_t n = size - 1;
  if (data[0] == 0x36) {
    present = 0;
    for (int i = 0; i < 4; ++i) {
      const size_t at = 4 + 0x60 + 0x24 * (size_t)i;
      if (at + 1 < n && p[at + 1] != 3) present |= (uint8_t)(1u << i);
      stocks[i] = 0;
      percent[i] = 0;
    }
    sent = ~0ull;
    sent_frame = INT32_MIN;
  } else if (data[0] == 0x38 && n >= 0x21) {
    const uint8_t port = p[4];
    if (port > 3 || p[5]) return;   // a follower (Nana) is not on the score
    uint32_t bits = get32(p + 0x15);
    float pct;
    std::memcpy(&pct, &bits, 4);
    stocks[port] = p[0x20];
    percent[port] = (uint16_t)std::clamp((int)std::floor(pct), 0, 999);
  } else if (data[0] == 0x3C && n >= 4) {
    const int32_t frame = (int32_t)get32(p);
    uint64_t packed = 0;
    for (int i = 0; i < 4; ++i) {
      const uint64_t v = (present >> i) & 1 ? ((uint64_t)std::min<uint8_t>(stocks[i], 14) << 10 | percent[i]) : (15ull << 10);
      packed |= v << (14 * i);
    }
    if (packed != sent || frame >= sent_frame + 30 || frame < sent_frame) {
      if (((packed ^ sent) & 0x3C003C003C003C00ull) != 0)   // a stock changed (the 4 stock bits of each port)
        host::log("spectate: stocks shown at frame %d: %u %u %u %u", frame, (unsigned)(packed >> 10 & 15), (unsigned)(packed >> 24 & 15),
                  (unsigned)(packed >> 38 & 15), (unsigned)(packed >> 52 & 15));
      host::window_report_score(packed);
      sent = packed;
      sent_frame = frame;
    }
  }
}
// The game being passed on to the room, and who was in the ring when it began. The room moves on
// at its Game End report, which can arrive before the feed's last messages: those still go to the
// members who were watching that game, not to whoever is watching now.
uint32_t g_relay_tag = 0;
uint8_t g_relay_from = kNone;
std::array<uint8_t, kRingMax> g_relay_ring{kNone, kNone, kNone, kNone, kNone, kNone};
std::array<uint8_t, kRingMax> g_send_ring{kNone, kNone, kNone, kNone, kNone, kNone};   // this member's own game, as it began
// By machine: `id`'s PC plays in that ring (they fight, or their couch player or Pro AI does), so it watches nothing.
bool in_ring_of(const std::array<uint8_t, kRingMax>& ring, uint8_t id) {
  for (uint8_t r : ring) if (r != kNone && (r == id || machine_of(g_room, r) == id)) return true;
  return false;
}
// This PC's first slot in the ring (this player, or their couch player or Pro AI playing from here), -1 none.
int my_slot() {
  if (g_self == kNone) return -1;
  for (int s = 0; s < ring_size(g_room); ++s)
    if (g_room.ring[s] != kNone && machine_of(g_room, g_room.ring[s]) == g_self) {
      const Member* m = find(g_room, g_room.ring[s]);
      if (m && !is_ai(*m)) return s;
    }
  return -1;
}
bool machine_in_ring(uint8_t id) {
  for (int s = 0; s < ring_size(g_room); ++s)
    if (g_room.ring[s] != kNone && machine_of(g_room, g_room.ring[s]) == id) return true;
  return false;
}
// The couch player on this PC (owner 11-28): which controller they hold (the game's port, 0-3), -1 none; their
// ready word (A on that controller), which locks this PC in when they are its only fighter.
int g_couch_pad = -1;
bool g_couch_ready = false;
uint8_t g_couch_seen = kNone;   // the couch member this PC last saw in the room
std::atomic<int> g_css_port{-1};   // the online select's own controller (the shim's CMD_ARENA_HAND)            // test rooms: when this member began waiting for its viewer
std::string g_pair_code;                  // the opponent this game last searched for
uint32_t g_pair_games = 0;                // the room's finished games when that pairing was counted
std::array<int, kMaxMembers> g_ping{};
std::string g_status;
std::atomic<uint64_t> g_browse_asked{0};   // the Lobbies page's last read of the board (browse_public)
bool g_live = false;

// UI thread hand-off.
std::mutex g_mutex;
View g_view;
struct Pending { Act a; uint8_t arg; std::string text; };
std::deque<Pending> g_pending;
std::deque<std::string> g_events;

uint64_t now_ms() { return GetTickCount64(); }

void event(const char* fmt, ...) {
  char line[300];
  va_list args;
  va_start(args, fmt);
  std::vsnprintf(line, sizeof line, fmt, args);
  va_end(args);
  host::log("arena: %s", line);
  std::lock_guard<std::mutex> lk(g_mutex);
  g_events.push_back(line);
  while (g_events.size() > 64) g_events.pop_front();
}

void put_str(std::vector<uint8_t>& o, const std::string& s) {
  const size_t n = std::min<size_t>(s.size(), 64);
  o.push_back((uint8_t)n);
  o.insert(o.end(), s.begin(), s.begin() + n);
}
bool get_str(const std::vector<uint8_t>& m, size_t& at, std::string& out) {
  if (at >= m.size()) return false;
  const size_t n = m[at++];
  if (at + n > m.size()) return false;
  out.assign((const char*)m.data() + at, n);
  at += n;
  return true;
}
void put32(std::vector<uint8_t>& o, uint32_t v) { for (int s = 24; s >= 0; s -= 8) o.push_back((uint8_t)(v >> s)); }
uint32_t get32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

bool send(Link& link, const std::vector<uint8_t>& m, bool bulk = false) {
  if (!link.yg.empty()) {   // the arena's YouGame room carries it (sent in batches within the room's limits)
    yougame::arena_room::send(link.yg, m);
    return true;
  }
  return link.np && link.np->SendArena(m.data(), m.size(), bulk);
}

Link* link_of(uint8_t id) {
  for (Link& l : g_links) if (l.id == id) return &l;
  return nullptr;
}

// ---- links ----
std::unique_ptr<NetplayClient> test_link(int peer) {
  if (!enet_ready()) return nullptr;
  const bool host_side = g_test.index == 0;
  const int member = host_side ? peer : g_test.index;
  const uint16_t mine = (uint16_t)(g_test.base + (host_side ? 100 : 200) + member);
  const uint16_t theirs = (uint16_t)(g_test.base + (host_side ? 200 : 100) + member);
  return std::make_unique<NetplayClient>(std::vector<std::string>{"127.0.0.1"}, std::vector<uint16_t>{theirs}, 1, mine,
                                         host_side, (uint8_t)(host_side ? 0 : 1));
}

void open_links() {
  g_links.clear();
  if (!g_test.on) return;
  if (g_test.index == 0) {
    for (int i = 1; i < g_test.count; ++i) { Link l; l.test_peer = i; g_links.push_back(std::move(l)); }
  } else {
    Link l; l.test_peer = 0; g_links.push_back(std::move(l));
  }
}

// ---- the room (host side) ----
// A member whose build reads only the old room wire (no free-for-all).
// The oldest room wire a member reads (kWireVersion when everyone is current).
uint8_t room_wire() {
  uint8_t w = kWireVersion;
  for (const Link& l : g_links) if (l.id != kNone && l.wire < w) w = l.wire;
  return w;
}
// A member whose build plays no free-for-all (wire 2).
bool legacy_member() { return room_wire() < kWireFfa; }

void broadcast_warming() {
  if (!g_hosting) return;
  // Members who left are nobody's business any more.
  uint16_t present = 0;
  for (const Member& mm : g_room.members) if (mm.id < 16) present |= (uint16_t)(1u << mm.id);
  g_warming_mask &= present;
  if (g_warming_mask == g_warming_sent) return;
  if (g_warming_sent != 0xFFFF || g_warming_mask) event("warming up in Training: mask %04X (sent to the room)", g_warming_mask);
  g_warming_sent = g_warming_mask;
  const std::vector<uint8_t> m = {kWarming, (uint8_t)(g_warming_mask >> 8), (uint8_t)g_warming_mask};
  for (Link& l : g_links) if (l.id != kNone) send(l, m);
}

// Who is locked in now (the host): the members' kReady words and the host's own select.
uint16_t ready_mask_now() {
  uint16_t mask = 0;
  for (const Member& mm : g_room.members) {
    if (mm.id >= 16 || is_bot(mm)) continue;
    const bool r = mm.id == g_self ? online::arena_match_status().local_ready : (mm.id < kMaxMembers && g_ready[mm.id]);
    if (r) mask |= (uint16_t)(1u << mm.id);
  }
  return mask;
}
// The ready ticks (owner 12-01): everyone sees who is locked in. Sent on a change and every 3 s (late joiners).
void broadcast_ready() {
  if (!g_hosting) return;
  g_ready_mask = ready_mask_now();
  if (g_ready_mask == g_ready_mask_sent && now_ms() - g_ready_mask_at < 3000) return;
  g_ready_mask_sent = g_ready_mask;
  g_ready_mask_at = now_ms();
  const std::vector<uint8_t> m = {kReadyAll, (uint8_t)(g_ready_mask >> 8), (uint8_t)g_ready_mask};
  for (Link& l : g_links) if (l.id != kNone) send(l, m);
}

void broadcast_room() {
  if (g_hosting && g_room.rev != g_sent_rev) g_warming_sent = 0xFFFF;   // with every room change (late joiners)
  broadcast_warming();
  broadcast_ready();
  if (!g_hosting || g_room.rev == g_sent_rev) return;
  g_sent_rev = g_room.rev;
  {
    // A person took a bot's seat (owner 11-28): everyone gets one line, "NAME takes Pro AI's seat".
    static std::array<uint8_t, kRingMax> was{kNone, kNone, kNone, kNone, kNone, kNone};
    for (int s = 0; s < kRingMax; ++s) {
      const Member* before = find(g_room, was[(size_t)s]);
      const Member* now = find(g_room, g_room.ring[s]);
      if (before && now && is_bot(*before) && is_player(*now) && before->id != now->id && ring_slot(g_room, before->id) < 0) {
        const std::string line = now->name + " takes " + before->name + "'s seat";
        event("%s", line.c_str());
        toast(line, 6000);
        std::vector<uint8_t> note = {kNote};
        put_str(note, line);
        for (Link& l : g_links) if (l.id != kNone) send(l, note);
      }
      was[(size_t)s] = g_room.ring[s];
    }
  }
  std::vector<uint8_t> m = {kRoomState};
  // A member on a build before free-for-all reads the old wire (the room is never a free-for-all then).
  const std::vector<uint8_t> bytes = encode(g_room, room_wire());
  m.insert(m.end(), bytes.begin(), bytes.end());
  for (Link& l : g_links) if (l.id != kNone) send(l, m);
  if (doubles(g_room))
    event("room rev %u: doubles %s, ring %d %d vs %d %d, line %zu, games %u", g_room.rev,
          g_room.mode == Mode::WinnerStays ? "winner stays" : g_room.mode == Mode::TakeTurns ? "take turns" : "ask",
          (int)g_room.ring[0], (int)g_room.ring[1], (int)g_room.ring[2], (int)g_room.ring[3], g_room.line.size(), g_room.games);
  else if (ffa(g_room))
    event("room rev %u: free-for-all %s, ring %d %d %d %d, line %zu, games %u", g_room.rev,
          g_room.mode == Mode::WinnerStays ? "winner stays" : g_room.mode == Mode::TakeTurns ? "take turns" : "ask",
          (int)g_room.ring[0], (int)g_room.ring[1], (int)g_room.ring[2], (int)g_room.ring[3], g_room.line.size(), g_room.games);
  else
    event("room rev %u: %s, ring %d %d, line %zu, games %u", g_room.rev,
          g_room.mode == Mode::WinnerStays ? "winner stays" : g_room.mode == Mode::TakeTurns ? "take turns" : "ask",
          (int)g_room.ring[0], (int)g_room.ring[1], g_room.line.size(), g_room.games);
}

bool apply_action(uint8_t who, Act a, uint8_t arg, uint8_t extra = 0, uint8_t level = kBotLevelMax) {
  switch (a) {
    case Act::SetCharacter: return set_character(g_room, who, arg, extra);
    case Act::AddBot: {
      const uint8_t bot = bot_of(g_room, who);
      // A 20XX CPU runs on every machine: only when every member's build has it (wire 4).
      if ((extra & 0x7F) == kPro20xx && room_wire() < kWireLevels) { event("20XX CPU refused: a member's build is older"); return false; }
      if (bot == kNone) {
        const uint8_t id = add_bot(g_room, who, arg, extra, level);
        if (id != kNone) event("%s added a %s (character %u, pro %u, level %u)", find(g_room, who) ? find(g_room, who)->code.c_str() : "?",
                               (extra & 0x7F) == kPro20xx ? "20XX CPU" : "Pro AI", arg, extra, level);
        return id != kNone;
      }
      // Already in: its character and pro change (between games only: a game's fighters are fixed).
      if (g_room.in_game && ring_slot(g_room, bot) >= 0) return false;
      for (Member& m : g_room.members)
        if (m.id == bot && (m.character != arg || m.pro != (extra & 0x7F) || m.level != level)) {
          m.character = arg; m.pro = (uint8_t)(extra & 0x7F);
          m.level = level < kBotLevelMin || level > kBotLevelMax ? kBotLevelMax : level; ++g_room.rev;
          return true;
        }
      return false;
    }
    case Act::RemoveBot: return remove_bot(g_room, who);
    case Act::AddCouch: {
      // A second controller on `who`'s PC: their couch player (wire 5 rooms only, one per PC).
      std::string why;
      const uint8_t id = add_couch(g_room, who, &why);
      if (id != kNone) {
        set_character(g_room, id, arg < 26 ? arg : 2, 0);
        const Member* o = find(g_room, who);
        event("%s's couch player joined as %u", o ? o->name.c_str() : "?", id);
        return true;
      }
      if (!why.empty()) {
        if (who == g_self) { g_notice = why; g_notice_until = now_ms() + 6000; }
        else if (Link* l = link_of(who)) {
          std::vector<uint8_t> note = {kNote};
          put_str(note, why);
          send(*l, note);
        }
        event("couch player refused: %s", why.c_str());
      }
      return false;
    }
    case Act::RemoveCouch: {
      const bool ok = remove_couch(g_room, who);
      if (ok) event("member %u's couch player left", who);
      return ok;
    }
    case Act::CouchPick: {
      const uint8_t c = couch_of(g_room, who);
      return c != kNone && set_character(g_room, c, arg, extra);
    }
    case Act::ToggleLine: return toggle_line(g_room, who);
    case Act::Spectate: return watch(g_room, who);
    case Act::PlayWithout: {
      // The host's own press only (a member's is refused): every person in the ring not locked in goes to watch.
      if (!g_hosting || who != g_self || g_room.in_game) return false;
      const uint16_t r = ready_mask_now();
      if (g_self >= 16 || !(r & (1u << g_self))) return false;   // the host is locked in (never takes themselves out)
      std::vector<uint8_t> out;
      for (int s = 0; s < ring_size(g_room); ++s) {
        const Member* m = find(g_room, g_room.ring[s]);
        if (m && !is_bot(*m) && m->id < 16 && !(r & (1u << m->id))) out.push_back(m->id);
      }
      bool any = false;
      for (uint8_t id : out) {
        const Member* m = find(g_room, id);
        if (watch(g_room, id)) { any = true; if (m) toast(m->name + " is spectating until they're back", 6000); }
      }
      return any;
    }
    case Act::Ask: return ask(g_room, who);
    case Act::Answer: return answer(g_room, who, (Answer)arg);
    case Act::GiveUp: return give_up(g_room, who, arg != 0);
    case Act::SetMode: return set_mode(g_room, (Mode)arg);
    case Act::ProposeSwitch: return arg == 0 ? propose_switch(g_room, who) : propose_switch(g_room, who, (Ring)(arg - 1));
    case Act::VoteSwitch: return vote_switch(g_room, who, arg != 0);
    case Act::Leave: {
      if (g_room.in_game && ring_slot(g_room, who) >= 0) game_end(g_room, kNone);
      return leave(g_room, who);
    }
    default: return false;
  }
}

void member_gone(uint8_t id) {
  if (!find(g_room, id)) return;
  event("member %u left", id);
  apply_action(id, Act::Leave, 0);
}

// The room's game is over: `team` won (kNone: nobody).
void finish_game(uint32_t tag, uint8_t team, const char* how) {
  g_ended_tag = tag;
  g_pending_end_tag = 0;
  if (!g_room.in_game) game_start(g_room);   // the start report was lost or late
  const Member* w = team == kNone ? nullptr : find(g_room, g_room.ring[doubles(g_room) ? team * 2 : team]);
  game_end(g_room, team);
  event("game %08X ended, winner %s%s", tag, w ? w->code.c_str() : "none", how);
}

// A fighter's report of its game: the first report of each game counts. `result` is the reporter's
// own (1 won, 0 lost, 2 no result); -1 from builds before free-for-all, which name the winner's
// code instead (a loser names the other side).
void apply_report(uint8_t what, uint32_t tag, const std::string& winner_code, int result, uint8_t from,
                  const std::vector<std::string>* winners = nullptr) {
  if (what == kStarted) {
    if (tag == g_ended_tag || tag == g_started_tag) return;
    g_started_tag = tag;
    if (game_start(g_room)) event("game %08X started", tag);
    return;
  }
  if (what != kEnded || tag == g_ended_tag) return;
  if (result == 4) {
    // A wide room's plan match: everyone who placed first, by member code (a couch player's and a Pro AI's too).
    uint8_t mask = 0;
    for (const std::string& code : winners ? *winners : std::vector<std::string>{})
      for (const Member& m : g_room.members)
        if (m.code == code) { const int s = ring_slot(g_room, m.id); if (s >= 0) mask |= (uint8_t)(1u << s); }
    g_ended_tag = tag;
    g_pending_end_tag = 0;
    if (!g_room.in_game) game_start(g_room);
    const Member* w = nullptr;
    for (int s = 0; s < kRingMax && !w; ++s) if ((mask >> s) & 1) w = find(g_room, g_room.ring[s]);
    if (teams(g_room) || !mask) game_end_slots(g_room, mask);
    else {
      int s = 0;
      while (!((mask >> s) & 1)) ++s;
      game_end(g_room, (uint8_t)team_of_slot(g_room, s));
    }
    event("game %08X ended, winner %s%s", tag, w ? w->code.c_str() : "none", mask && teams(g_room) ? " (and their team)" : "");
    return;
  }
  if (result == 3) {
    // A match with Pro AI seats: every machine knows whose each port is, so the reporter names the winner
    // (a Pro AI too, which has no machine to report for itself).
    for (const Member& m : g_room.members)
      if (!winner_code.empty() && m.code == winner_code) {
        const int s = ring_slot(g_room, m.id);
        if (s >= 0) { finish_game(tag, (uint8_t)team_of_slot(g_room, s), ""); return; }
      }
    finish_game(tag, kNone, " (the winner is not in the ring)");
    return;
  }
  const int slot = ring_slot(g_room, from);
  if (result == 1 && slot >= 0) { finish_game(tag, (uint8_t)team_of_slot(g_room, slot), ""); return; }
  if (result == 0 && slot >= 0 && !ffa(g_room)) {
    // Singles and doubles: the other side won.
    const uint8_t team = (uint8_t)(1 - team_of_slot(g_room, slot));
    if (doubles(g_room) || g_room.ring[team] != kNone) { finish_game(tag, team, " (the loser's word)"); return; }
  }
  if ((result == 0 || (result == 2 && fighters(g_room) > 2)) && slot >= 0) {
    // A free-for-all (or a no-result report where others may still be playing on): wait for the
    // winner's own report (they may still be at the results screen); none in a few seconds, no winner.
    if (g_pending_end_tag != tag) {
      g_pending_end_tag = tag; g_pending_end_ms = now_ms();
      event("game %08X: a %s reported, waiting for the winner", tag, result == 0 ? "loser" : "player with no result");
    }
    return;
  }
  if (result >= 0) { finish_game(tag, kNone, ""); return; }
  uint8_t team = kNone;
  for (const Member& m : g_room.members)
    if (!winner_code.empty() && m.code == winner_code) {
      const int s = ring_slot(g_room, m.id);
      if (s >= 0) team = (uint8_t)team_of_slot(g_room, s);
    }
  finish_game(tag, team, "");
}

// The winner of a free-for-all never reported (they left at the results screen): no winner.
void pending_end_tick() {
  if (!g_hosting || !g_pending_end_tag || now_ms() - g_pending_end_ms < 8000) return;
  finish_game(g_pending_end_tag, kNone, " (the winner never reported)");
}

void say_room_full(bool theirs) {
  g_notice = std::string(theirs ? "That" : "The") + " room is full (" + std::to_string(room_limit()) + " players at most)";
  g_notice_until = now_ms() + 10000;
}

// kScore: tag, frame, then per port: present, character (external), costume, stocks, percent x 10.
void take_score(const std::vector<uint8_t>& m) {
  if (m.size() < 9 + 4 * 6) return;
  LiveScore s;
  s.live = true;
  s.frame = get32(&m[5]);
  for (int i = 0; i < 4; ++i) {
    const size_t at = 9 + 6 * (size_t)i;
    auto& f = s.fighter[i];
    f.present = m[at] != 0;
    f.character = m[at + 1];
    f.costume = m[at + 2];
    f.stocks = m[at + 3];
    f.percent = (float)((m[at + 4] << 8) | m[at + 5]) / 10.0f;
  }
  for (size_t at = 9 + 6 * 4, i = 0; i < 4 && at < m.size(); ++i) {   // names, from builds that send them
    const size_t len = std::min<size_t>(m[at], 15);
    if (at + 1 + len > m.size()) break;
    s.fighter[i].name.assign(m.begin() + (long)at + 1, m.begin() + (long)(at + 1 + len));
    at += 1 + len;
  }
  const uint32_t tag = get32(&m[1]);
  if (tag != g_score_tag) {
    int shown = 0;
    for (const auto& f : s.fighter) shown += f.present;
    event("live score for game %08X: %d fighters, frame %u", tag, shown, s.frame);
  }
  g_score = s;
  g_score_tag = tag;
}

// ---- chat (chat.h) ----
// The host passes a member's line to every other member with the sender's id, and shows it itself; a
// member shows the host's. Names and keys come from the room, never from the line.
std::mutex g_chat_mutex;
std::deque<std::vector<uint8_t>> g_chat_out;   // this game's own lines to send (game thread in, tick out)
void chat_deliver(uint8_t id, const uint8_t* data, size_t size) {
  const Member* who = find(g_room, id);
  if (!who || is_bot(*who)) return;
  chat::receive_room(who->name, "code:" + who->code, data, size);
}
void chat_fan_out(uint8_t from_id, const std::vector<uint8_t>& payload) {
  std::vector<uint8_t> out = {kChat, from_id};
  out.insert(out.end(), payload.begin(), payload.end());
  for (Link& l : g_links)
    if (l.id != kNone && l.id != from_id) send(l, out);
}
void chat_from_member(uint8_t id, const std::vector<uint8_t>& payload) {
  if (!g_hosting || payload.size() > 1000) return;
  chat_fan_out(id, payload);
  chat_deliver(id, payload.data(), payload.size());
}
void chat_tick() {
  chat::set_room(g_active && g_self != kNone, g_name);
  std::deque<std::vector<uint8_t>> out;
  { std::lock_guard<std::mutex> lk(g_chat_mutex); out.swap(g_chat_out); }
  if (!g_active || g_self == kNone) return;
  for (const auto& payload : out) {
    if (g_hosting) chat_fan_out(g_self, payload);
    else if (!g_links.empty()) {
      std::vector<uint8_t> m = {kChat};
      m.insert(m.end(), payload.begin(), payload.end());
      send(g_links[0], m);
    }
  }
}

void host_message(Link& from, const std::vector<uint8_t>& m) {
  if (m.empty()) return;
  switch (m[0]) {
    case kHello: {
      size_t at = 1;
      std::string code, name;
      if (!get_str(m, at, code) || !get_str(m, at, name) || from.id != kNone) return;
      const bool they_host = at + 2 <= m.size() && m[at] != 0;
      const size_t their_count = at + 2 <= m.size() ? m[at + 1] : 1;
      const uint8_t wire = at + 3 <= m.size() ? m[at + 2] : kWireLegacy;   // builds before free-for-all say nothing
      {
        size_t yg_at = at + 3;
        std::string yg;
        if (yg_at < m.size() && get_str(m, yg_at, yg) && !yg.empty()) g_member_yg[code] = upper(yg);
      }
      bool full = g_room.members.size() >= (size_t)room_limit();
      // A free-for-all is on (or voted on): a build that cannot read it waits outside; between games it
      // joins and the room goes back to what every build plays (set_ffa_allowed).
      const bool ffa_busy = (wire < kWireFfa && (ffa(g_room) || (g_room.switch_pending && g_room.switch_to == Ring::Ffa))) ||
                            // A game with a 20XX CPU is on, which their build cannot play (owner 11-24): they come in
                            // between games, and the 20XX CPUs go then.
                            (wire < kWireLevels && g_room.in_game && has_cpu_bot(g_room));
      // Couch players, Teams or a ring of five or six are on, which a build before wire 5 cannot read (owner 11-28):
      // that build waits outside, with a line that says why.
      bool wide_in_use = teams(g_room) || fighters(g_room) > kRingMaxLegacy || (g_room.switch_pending && g_room.switch_to == Ring::Teams);
      for (const Member& mm : g_room.members) wide_in_use = wide_in_use || is_couch(mm);
      const bool wide_busy = wire < kWireWide && wide_in_use && !ffa_busy;
      if (they_host && !g_test.on) {
        // Two rooms met: the bigger one keeps its host; between equals, the lower connect code hosts.
        // Not when both together would pass the limit: then neither moves (a host that joined a full
        // room would leave its own players behind) and the asking room is told it does not fit.
        const size_t mine = g_room.members.size();
        if (mine + their_count > (size_t)room_limit()) full = true;
        else if (their_count > mine || (their_count == mine && code < g_code)) {
          g_yield_to = (void*)&from;   // done once this link's messages are read (the list may not change mid-loop)
          return;
        }
      }
      const bool kicked = g_kicked.count(code) && g_kicked[code] > now_ms();
      uint8_t id = full || ffa_busy || wide_busy || kicked ? kNone : join(g_room, code, name);
      bool again = false;
      if (id == kNone && !full && !ffa_busy && !wide_busy && !kicked && g_lobby)
        for (const Member& mm : g_room.members)
          if (!is_bot(mm) && mm.code == code) { id = mm.id; again = true; }
      if (again) for (Link& other : g_links) if (&other != &from && other.id == id) other.id = kNone;
      if (id != kNone && !again && g_lobby) lobby_note_join(name);
      from.id = id;
      from.wire = wire;
      if (id != kNone && wire < kWireLevels && has_cpu_bot(g_room)) {
        // Their build has no 20XX CPU: the room goes back to what every build plays.
        std::vector<uint8_t> owners;
        for (const Member& b : g_room.members) if (is_cpu_bot(b)) owners.push_back(b.bot_of);
        for (uint8_t o : owners) remove_bot(g_room, o);
        event("20XX CPUs off: %s's build is older", code.c_str());
      }
      std::vector<uint8_t> w = {kWelcome, id};
      if (full) w.push_back(1);   // why: the room is full (older members ignore the extra byte)
      else if (ffa_busy) w.push_back(2);   // why: a free-for-all their build cannot play
      else if (kicked) w.push_back(3);     // why: the host removed them (the Lobby)
      else if (wide_busy) w.push_back(4);  // why: couch players or five and six their build cannot read
      send(from, w);
      g_sent_rev = 0xFFFFFFFFu;   // everyone gets the room with the new member
      if (wide_busy) {
        event("refused %s for now (couch players or 5-6 fighters their build cannot read)", code.c_str());
        from.refused_at = now_ms();
      } else if (ffa_busy) {
        event("refused %s for now (a free-for-all their build cannot play)", code.c_str());
        from.refused_at = now_ms();
      } else if (full) {
        event("refused %s (the room is full: %d players)", code.c_str(), room_limit());
        from.refused_at = now_ms();
        if (!g_test.on) say_room_full(they_host && their_count > g_room.members.size());   // the smaller side: "That room"
      } else {
        event(id == kNone ? "refused %s (already in the room)" : "%s joined as %u", code.c_str(), id);
      }
      return;
    }
    case kWelcome:
      // This game was hosting a room of its own when it asked to join another (two rooms met), and
      // that room had no place for it: say so; a room of just this player is closed, a bigger one
      // stays as it was.
      if (m.size() >= 3 && m[1] == kNone && m[2] == 1 && !g_test.on) {
        event("the other room has no place for this one (%d players at most): not joining it", room_limit());
        from.refused_at = now_ms();
        if (g_room.members.size() <= 1) { say_room_full(true); g_close_room = true; }
      }
      return;
    case kAction:
      if (from.id != kNone && m.size() >= 3) {
        const uint8_t who = from.id;
        apply_action(who, (Act)m[1], m[2], m.size() >= 4 ? m[3] : 0, m.size() >= 5 ? m[4] : kBotLevelMax);
        if ((Act)m[1] == Act::Leave) {
          // Left on purpose: the link closes and that friend is not searched for again (their next
          // Direct search for this player's code is a plain one).
          event("member %u left the room", who);
          from.id = kNone;
          from.refused_at = now_ms();
        }
      }
      return;
    case kReport: {
      // Only the players of the game report it (by machine: a couch player's game is their owner's).
      if (m.size() < 6 || from.id == kNone || !machine_in_ring(from.id)) return;
      size_t at = 6;
      std::string winner;
      get_str(m, at, winner);
      const int result = at < m.size() ? (int)m[at] : -1;
      std::vector<std::string> winners;
      if (result == 4 && at + 1 < m.size()) {
        size_t k = at + 2;
        for (int i = 0, n = m[at + 1]; i < n && i < kRingMax; ++i) {
          std::string w;
          if (!get_str(m, k, w)) break;
          winners.push_back(w);
        }
      }
      apply_report(m[1], get32(&m[2]), winner, result, from.id, &winners);
      return;
    }
    case kFeed: {
      // A game starts from the first player only; the rest of it comes from the same player under
      // the same tag even after the room has moved on. Passed on to everyone who was not playing
      // in it, and kept here when the host was watching.
      if (from.id == kNone || m.size() < 6) return;
      const uint32_t tag = get32(&m[2]);
      if (m[1] == feed::kStart && from.id == first_person()) {
        g_relay_tag = tag;
        g_relay_from = from.id;
        std::copy(std::begin(g_room.ring), std::end(g_room.ring), g_relay_ring.begin());
      } else if (from.id != g_relay_from || tag != g_relay_tag) {
        return;
      }
      for (Link& l : g_links)
        if (&l != &from && l.id != kNone && !in_ring_of(g_relay_ring, l.id)) send(l, m, true);
      if (!in_ring_of(g_relay_ring, g_self)) watch_feed(m.data() + 1, m.size() - 1);
      return;
    }
    case kMeshReady:
      if (from.id != kNone && m.size() >= 5) mesh_note_ready(from.id, get32(&m[1]));
      return;
    case kWarmup:
      if (from.id != kNone && from.id < 16 && m.size() >= 2) {
        const uint16_t bit = (uint16_t)(1u << from.id);
        g_warming_mask = m[1] ? (uint16_t)(g_warming_mask | bit) : (uint16_t)(g_warming_mask & ~bit);
      }
      return;
    case kMedia: {
      // A member's Together message: passed on to everyone else with who sent it, and taken here too (plugin loaded).
      if (!mu_plugin::media_loaded() || from.id == kNone || m.size() < 2 || m.size() > 200) return;
      std::vector<uint8_t> out = {kMedia, from.id};
      out.insert(out.end(), m.begin() + 1, m.end());
      for (Link& l : g_links) if (&l != &from && l.id != kNone) send(l, out);
      mu_plugin::room_message(2, from.id, m.data() + 1, m.size() - 1);
      return;
    }
    case kScore: {
      // The first fighter's score of the game it is sending: passed on like the feed.
      if (from.id == kNone || m.size() < 5 || from.id != g_relay_from || get32(&m[1]) != g_relay_tag) return;
      for (Link& l : g_links)
        if (&l != &from && l.id != kNone && !in_ring_of(g_relay_ring, l.id)) send(l, m);
      if (!in_ring_of(g_relay_ring, g_self)) take_score(m);
      return;
    }
    case kChat:
      if (from.id != kNone && m.size() > 1) chat_from_member(from.id, std::vector<uint8_t>(m.begin() + 1, m.end()));
      return;
    default:
      return;
  }
}

// ---- watching (any member who is not fighting) ----
bool viewer_running() {
  DWORD code = 0;
  return g_viewer && GetExitCodeProcess(g_viewer, &code) && code == STILL_ACTIVE;
}

void close_viewer() {
  if (!g_viewer) return;
  DWORD code = 0;
  if (GetExitCodeProcess(g_viewer, &code) && code == STILL_ACTIVE) TerminateProcess(g_viewer, 0);   // the window we opened
  CloseHandle(g_viewer);
  g_viewer = nullptr;
  host::g_viewer_pid.store(0);
}

// ---- the warm-up room's two windows (RenderOptions::live_warmup_watch) ----
// Warming up in a room with the room's match on: 1 the match's viewer window small on top of this
// game (its sound off), 2 the viewer filling the area this game had and this game small on top (its
// sound off). Size and corner from the settings (the Practice menu changes them too); the small
// window can be dragged and sized with the mouse as well, which is left alone until the settings
// change again. Both windows go back exactly as they were when the warm-up ends.
struct Pip {
  int applied = 0;
  int size = -1, corner = -1;
  void* viewer = nullptr;   // the viewer's game window the layout is on
  long area[4] = {0, 0, 0, 0};   // this game's window when the layout began (screen: left, top, right, bottom)
  long client[4] = {0, 0, 0, 0}; // its inside (the picture and its bars), on the screen
  uint64_t next_find_ms = 0;
  int viewer_mode = 0;           // what the viewer said it took (1 small, 2 big)
  int asked = 0;                 // what it was last asked, and when
  uint64_t asked_ms = 0;
  float cx = -1, cy = -1, cw = -1;   // the controller's place it was laid out with (live_warmup_pip_*)
  bool adjusting = false;            // picked with the controller (Practice menu, Move and resize)
  bool on_select = false;            // laid out for the room's select (under its side card)
};
Pip g_pip;
std::atomic<int> g_pip_adjust_req{0};   // 1 pick the small window with the controller, 2 let it go
// Watching on the room's character select: the match as the setting says (room_watch: 0 its own
// window, 1 small, 2 big), or as the player asked for this wait (PICTURE IN PICTURE on it, or the
// side bar's button). -1: the setting; the setting again for each new wait.
std::atomic<int> g_watch_layout{-1};
std::atomic<bool> g_watch_open{false};  // the room's match window is up while this player watches
std::atomic<int> g_watch_toggle{0};     // the side bar's button pressed (any thread): 1 toggle
std::atomic<bool> g_pip_warm{false};    // the side bar's Picture in picture + warm up pressed (any thread)
// The right side bar's top card on the select (arena_panel): its bottom as a share of the window's
// height, and when it was said (ms); the small window sits under it there.
std::atomic<float> g_card_bottom{0.0f};
std::atomic<uint64_t> g_card_bottom_ms{0};
std::atomic<bool> g_pip_up{false};      // the two windows are laid out (pip_active)

#ifdef _WIN32
void pip_rect(const long area[4], const long client[4], int size, int corner, long out[4]) {
  // A place picked with the controller: its centre and width as fractions of the area, kept inside it.
  const float cw = gx::RenderOptions::live_warmup_pip_cw().load();
  if (cw > 0.01f) {
    const long aw = area[2] - area[0], ah = area[3] - area[1];
    long w = std::clamp((long)(aw * cw), std::min<long>(120, aw), std::max<long>(120, aw * 9 / 10)), h = w * 3 / 4;
    if (h > ah * 9 / 10) { h = ah * 9 / 10; w = h * 4 / 3; }
    const long x = area[0] + (long)(aw * gx::RenderOptions::live_warmup_pip_cx().load()) - w / 2;
    const long y = area[1] + (long)(ah * gx::RenderOptions::live_warmup_pip_cy().load()) - h / 2;
    out[0] = std::clamp(x, area[0], std::max(area[0], area[2] - w));
    out[1] = std::clamp(y, area[1], std::max(area[1], area[3] - h));
    out[2] = out[0] + w;
    out[3] = out[1] + h;
    return;
  }
  // Corner 4: inside the black bar right of the 4:3 picture, level with the warm-up panel in the bar
  // on the left, so it covers nothing. A bar too narrow for it (true widescreen): the bottom right.
  if (corner == 4) {
    const long cw = client[2] - client[0], ch = client[3] - client[1];
    const long pic = std::min<long>(cw, (long)(ch * std::max(0.5f, host::window_picture_aspect())));
    const long bar = (cw - pic) / 2;
    if (bar >= 110 && ch > 0) {
      const long m = std::max<long>(6, bar / 20);
      long w = bar - 2 * m, h = w * 3 / 4;
      if (h > ch * 6 / 10) { h = ch * 6 / 10; w = h * 4 / 3; }
      out[0] = client[2] - bar + (bar - w) / 2;
      // level with the warm-up panel across the picture: at the top when the panel is flush in its bar;
      // on the room's select (the Arena panel's cards in the bars), under the right bar's top card
      const float card = g_card_bottom.load();
      if (!g_warming && card > 0.0f && now_ms() - g_card_bottom_ms.load() < 1000)
        out[1] = client[1] + (long)(ch * card) + 2 * m;
      else
        out[1] = client[1] + (gx::RenderOptions::live_warmup_panel_style() == 2 ? m : (long)(ch * 0.17f));
      out[2] = out[0] + w;
      out[3] = out[1] + h;
      return;
    }
    corner = 1;
  }
  static const float kWidth[3] = {0.25f, 0.34f, 0.45f};   // of the area's width
  const long aw = area[2] - area[0], ah = area[3] - area[1];
  long w = (long)(aw * kWidth[std::clamp(size, 0, 2)]), h = w * 3 / 4;
  if (h > ah * 6 / 10) { h = ah * 6 / 10; w = h * 4 / 3; }
  const long m = std::max<long>(12, aw / 80);
  const bool left = corner == 2 || corner == 3, bottom = corner == 1 || corner == 2;
  out[0] = left ? area[0] + m : area[2] - m - w;
  out[1] = bottom ? area[3] - m - h : area[1] + m;
  out[2] = out[0] + w;
  out[3] = out[1] + h;
}

void pip_restore(const char* why) {
  if (g_pip.adjusting) {   // no small window to move any more
    host::window_set_selected(false);
    if (g_pip.viewer && IsWindow((HWND)g_pip.viewer)) host::window_send_selected(g_pip.viewer, false);
    g_pip.adjusting = false;
  }
  if (!g_pip.applied) { g_pip.viewer = nullptr; return; }
  if (g_pip.applied == 2) host::window_set_pip(0, false);
  if (g_pip.viewer && IsWindow((HWND)g_pip.viewer)) host::window_send_pip(g_pip.viewer, 0, false);
  event("the two windows are back as they were (%s)", why);
  g_pip_up.store(false);
  g_pip = Pip{};
}

void pip_tick() {
  // The match window's buttons, and the side bar's: warm up (from the big window), small, full size.
  int action = host::window_spectate_action();
  if (action == 1) {
    event("WARM UP pressed on the match window");
    native_practice::submit_warmup();
  }
  // Picture in picture + warm up (owner 11-28), from the match window's button (4) or the side bar's: the match goes
  // small and this game goes to Training against Fight a pro's Fox AI, playing, with Fight a pro open over it.
  if (action == 4 || g_pip_warm.exchange(false)) {
    event("picture in picture + warm up: the match small, Training against a pro");
    gx::RenderOptions::live_warmup_watch() = 1;
    g_watch_layout.store(1);
    native_practice::submit_warmup_pro();
    action = 0;
  }
  // On the select: the setting, or this wait's own choice. "Full size" there is what the setting calls
  // it: the match's own window (0, the default), or big with this game small (2).
  const int room = std::clamp(gx::RenderOptions::live_room_watch(), 0, 2);
  const int full = g_warming ? 2 : room == 2 ? 2 : 0;
  int on_select_layout = g_watch_layout.load();
  if (on_select_layout < 0) on_select_layout = room;
  if (action == 2 || action == 3 || g_watch_toggle.exchange(0)) {
    const int now = g_warming ? gx::RenderOptions::live_warmup_watch() : on_select_layout;
    const int to = action == 2 ? 1 : action == 3 ? full : now == 1 ? full : 1;
    // Away (warming up, another mode) the setting says how it shows, so the choice is the setting's;
    // on the select it is this wait's own.
    if (g_warming) gx::RenderOptions::live_warmup_watch() = to;
    else { g_watch_layout.store(to); on_select_layout = to; }
    event("the room's match %s (%s)", to == 1 ? "small: picture in picture" : to == 2 ? "full size" : "in its own window",
          g_warming ? "while away" : "on the select");
  }
  // Called for the turn: the windows go back at once, so the countdown shows full size; and the next
  // wait starts big again.
  const int setting = std::clamp(gx::RenderOptions::live_warmup_watch(), 0, 2);
  if (turn_called()) g_watch_layout.store(-1);
  g_watch_open.store(viewer_running() && !turn_called() && setting != 0);
  if (!setting && viewer_running()) {   // turned to "Not shown": the window goes (it opens again when turned back on)
    pip_restore("the match window is off");
    close_viewer();
    g_viewer_open_for_tag = false;
    event("viewer closed: the room's match is not shown");
    return;
  }
  const int want = viewer_running() && !turn_called() && setting ? (g_warming ? setting : on_select_layout) : 0;
  if (!want) {
    pip_restore(!viewer_running() ? "no match window now" : turn_called() ? "this player's turn"
                : setting ? "the match in its own window" : "the match window is off");
    return;
  }
  // The viewer's game window, found by its process (it takes a moment to open). A new one (the
  // room's next game) gets the layout afresh.
  if (!g_pip.viewer || !IsWindow((HWND)g_pip.viewer)) {
    if (now_ms() < g_pip.next_find_ms) return;
    g_pip.next_find_ms = now_ms() + 250;
    void* found = host::window_of_process(GetProcessId(g_viewer));
    if (!found) return;
    if (g_pip.applied == 2) host::window_set_pip(0, false);   // this game full again until it is laid out anew
    if (g_pip.applied) event("a new match window: laying it out again");
    const bool had_area = g_pip.applied != 0;
    long area[4], client[4];
    std::copy(std::begin(g_pip.area), std::end(g_pip.area), area);
    std::copy(std::begin(g_pip.client), std::end(g_pip.client), client);
    g_pip = Pip{};
    if (had_area) {
      std::copy(std::begin(area), std::end(area), g_pip.area);
      std::copy(std::begin(client), std::end(client), g_pip.client);
    }
    g_pip.viewer = found;
  }
  // Test: MELEE_TEST_PIP_ADJUST=<seconds>: that long after the first layout, the controller picks the
  // small window, moves it to the left middle at a third of the width, and puts it down 5 seconds later.
  if (g_pip.applied) {
    static const char* t = host::test_env::getenv("MELEE_TEST_PIP_ADJUST");
    static uint64_t first = 0;
    static int step = 0;
    if (t && step < 3) {
      if (!first) first = now_ms();
      const uint64_t at = first + (uint64_t)std::atoi(t) * 1000;
      if (step == 0 && now_ms() >= at) { g_pip_adjust_req.store(1); step = 1; event("test: pick the small window"); }
      else if (step == 1 && now_ms() >= at + 1500) {
        gx::RenderOptions::live_warmup_pip_cx().store(0.22f);
        gx::RenderOptions::live_warmup_pip_cy().store(0.55f);
        gx::RenderOptions::live_warmup_pip_cw().store(0.33f);
        step = 2;
      } else if (step == 2 && now_ms() >= at + 6000) { g_pip_adjust_req.store(2); step = 3; }
    }
  }
  // The controller picks the small window (Practice menu, Move and resize): where it is now (the mouse
  // may have moved it) becomes the place it is then moved from, and it shows it is picked.
  int req = g_pip_adjust_req.exchange(0);
  if (req == 1 && !g_pip.applied) { g_pip_adjust_req.store(1); req = 0; }   // the small window is not up yet: pick it once it is
  if (req == 1 && g_pip.applied && !g_pip.adjusting) {
    const HWND little = (HWND)(g_pip.applied == 1 ? g_pip.viewer : host::window_native());
    RECT r{};
    const long aw = g_pip.area[2] - g_pip.area[0], ah = g_pip.area[3] - g_pip.area[1];
    if (little && aw > 0 && ah > 0 && GetWindowRect(little, &r)) {
      gx::RenderOptions::live_warmup_pip_cx().store(((r.left + r.right) * 0.5f - g_pip.area[0]) / aw);
      gx::RenderOptions::live_warmup_pip_cy().store(((r.top + r.bottom) * 0.5f - g_pip.area[1]) / ah);
      gx::RenderOptions::live_warmup_pip_cw().store((float)(r.right - r.left) / aw);
    }
    if (g_pip.applied == 1) host::window_send_selected(g_pip.viewer, true);
    else host::window_set_selected(true);
    g_pip.adjusting = true;
    event("the small window is picked with the controller");
  } else if (req == 2 && g_pip.adjusting) {
    if (g_pip.applied == 1) host::window_send_selected(g_pip.viewer, false);
    else host::window_set_selected(false);
    g_pip.adjusting = false;
    event("the small window is put down: %.0f%% wide at %.0f%%, %.0f%% of the area", gx::RenderOptions::live_warmup_pip_cw().load() * 100,
          gx::RenderOptions::live_warmup_pip_cx().load() * 100, gx::RenderOptions::live_warmup_pip_cy().load() * 100);
  }
  const int size = gx::RenderOptions::live_warmup_pip_size(), corner = gx::RenderOptions::live_warmup_pip_corner();
  const float cx = gx::RenderOptions::live_warmup_pip_cx().load(), cy = gx::RenderOptions::live_warmup_pip_cy().load(),
              cw = gx::RenderOptions::live_warmup_pip_cw().load();
  // Where corner 4 puts it moves between the select (under the side card) and away: laid out again then.
  const bool on_select = !g_warming && g_card_bottom.load() > 0.0f && now_ms() - g_card_bottom_ms.load() < 1000;
  if (want == g_pip.applied && size == g_pip.size && corner == g_pip.corner && cx == g_pip.cx && cy == g_pip.cy && cw == g_pip.cw &&
      on_select == g_pip.on_select)
    return;
  g_pip.on_select = on_select;
  const HWND main = (HWND)host::window_native(), viewer = (HWND)g_pip.viewer;
  if (!main) return;
  if (!g_pip.area[2]) {   // where this game's window is now: the area both layouts share
    RECT r{};
    GetWindowRect(main, &r);
    g_pip.area[0] = r.left; g_pip.area[1] = r.top; g_pip.area[2] = r.right; g_pip.area[3] = r.bottom;
    RECT c{};
    GetClientRect(main, &c);
    POINT tl{c.left, c.top}, br{c.right, c.bottom};
    ClientToScreen(main, &tl);
    ClientToScreen(main, &br);
    g_pip.client[0] = tl.x; g_pip.client[1] = tl.y; g_pip.client[2] = br.x; g_pip.client[3] = br.y;
  }
  // First the viewer takes its new state (it saves where it was), answering when done; only then is
  // anything moved. A viewer still loading answers late: asked again each second until it does.
  if (g_pip.viewer_mode != want) {
    if (g_pip.asked != want || now_ms() - g_pip.asked_ms > 1000) {
      host::window_send_pip(viewer, want, want == 1);
      g_pip.asked = want;
      g_pip.asked_ms = now_ms();
      return;
    }
    if (host::window_pip_answer() != want) return;
    g_pip.viewer_mode = want;
  }
  long box[4];
  pip_rect(g_pip.area, g_pip.client, size, corner, box);
  const long* a = g_pip.area;
  if (want == 1) {
    if (g_pip.applied == 2) host::window_set_pip(0, false);
    SetWindowPos(viewer, HWND_TOPMOST, box[0], box[1], box[2] - box[0], box[3] - box[1], SWP_NOACTIVATE);
  } else {
    SetWindowPos(viewer, HWND_NOTOPMOST, a[0], a[1], a[2] - a[0], a[3] - a[1], SWP_NOACTIVATE);
    if (g_pip.applied != 2) host::window_set_pip(1, true);
    SetWindowPos(main, HWND_TOPMOST, box[0], box[1], box[2] - box[0], box[3] - box[1], SWP_NOACTIVATE);
  }
  if (!g_pip.adjusting || want != g_pip.applied)   // not every step while the controller moves it
    event("the room's match %s: small window %ldx%ld at %ld,%ld in %ldx%ld (inside %ldx%ld at %ld,%ld, picture %.3f, %s)",
          want == 1 ? "small over this game" : "big, this game small", box[2] - box[0], box[3] - box[1], box[0] - a[0], box[1] - a[1],
          a[2] - a[0], a[3] - a[1], g_pip.client[2] - g_pip.client[0], g_pip.client[3] - g_pip.client[1], g_pip.client[0] - a[0],
          g_pip.client[1] - a[1], host::window_picture_aspect(), on_select ? "under the side card" : "level with the panel");
  g_pip.applied = want;
  g_pip_up.store(true);
  g_pip.size = size;
  g_pip.corner = corner;
  g_pip.cx = cx;
  g_pip.cy = cy;
  g_pip.cw = cw;
}
// The match window's view (RenderOptions::live_spectate_view): a change here (the settings, the
// Practice menu) goes to the window; a choice made at its corner comes back and is kept here.
void view_tick() {
  static void* window = nullptr;
  static uint64_t next_find_ms = 0;
  static int sent = -1;
  if (!viewer_running()) { window = nullptr; sent = -1; return; }
  if (!window || !IsWindow((HWND)window)) {
    window = nullptr;
    if (now_ms() < next_find_ms) return;
    next_find_ms = now_ms() + 250;
    window = host::window_of_process(GetProcessId(g_viewer));
    sent = gx::RenderOptions::live_spectate_view();   // it started with this (--spectate-view)
    if (!window) return;
  }
  // Test: MELEE_TEST_ARENA_VIEW=<view>@<seconds>: this game switches the match window's view once.
  static uint64_t found_ms = 0;
  if (!found_ms) found_ms = now_ms();
  static bool test_done = false;
  if (!test_done) {
    if (const char* t = host::test_env::getenv("MELEE_TEST_ARENA_VIEW")) {
      int view = 0, secs = 0;
      if (std::sscanf(t, "%d@%d", &view, &secs) == 2 && now_ms() >= found_ms + (uint64_t)secs * 1000) {
        gx::RenderOptions::live_spectate_view() = std::clamp(view, 0, 2);
        test_done = true;
        event("test: match view %d", view);
      }
    } else test_done = true;
  }
  const int chosen = host::window_spectate_choice();
  if (chosen >= 0 && chosen <= 2) {
    gx::RenderOptions::live_spectate_view() = chosen;
    sent = chosen;
    event("match view %d chosen in its window", chosen);
  }
  const int want = std::clamp(gx::RenderOptions::live_spectate_view(), 0, 2);
  if (want != sent) {
    host::window_send_spectate_view(window, want);
    sent = want;
    event("match view %d sent to its window", want);
  }
}
#else
void pip_restore(const char*) {}
void pip_tick() {}
void view_tick() {}
#endif

std::string live_path(uint32_t tag) {
  std::error_code ec;
  std::filesystem::path dir = std::filesystem::u8path(online::config().user_dir) / "arena";
  std::filesystem::create_directories(dir, ec);
  // Old live recordings of this room's earlier games are removed as the next one starts.
  static const bool keep = [] { const char* v = std::getenv("MELEE_ARENA_KEEP_LIVE"); return v && *v == '1'; }();   // tests
  for (const auto& f : std::filesystem::directory_iterator(dir, ec))
    if (!keep && f.path().filename().u8string().rfind("live-", 0) == 0) std::filesystem::remove(f.path(), ec);
  char name[32];
  std::snprintf(name, sizeof name, "live-%08X.slp", tag);
  return (dir / name).u8string();
}

}  // namespace

void watch_feed(const uint8_t* data, size_t size) {
  if (size < 5) return;
  const uint32_t tag = get32(data + 1);
  if (data[0] == feed::kStart && tag != g_receiver_tag) {
    g_receiver.close();
    close_viewer();
    g_receiver_tag = tag;
    g_viewer_open_for_tag = false;
    if (!g_receiver.open(live_path(tag), g_codes, tag)) { event("cannot write the live recording: %s", g_receiver.error().c_str()); return; }
    event("watching game %08X", tag);
  }
  if (tag != g_receiver_tag) return;
  if (!g_receiver.message(0, data, (uint32_t)size)) event("feed message refused: %s", g_receiver.error().c_str());
  // The viewer opens once the recording has its first frames (it reads the players from them).
  // Tests with many members (MELEE_ARENA_NO_VIEWER=1): the live recording only, no viewer window.
  static const bool no_viewer = [] { const char* v = std::getenv("MELEE_ARENA_NO_VIEWER"); return v && *v == '1'; }();
  // The setting "Not shown": no window at all, the warm-up panel's score only.
  const bool shown = gx::RenderOptions::live_warmup_watch() != 0;
  if (!g_viewer_open_for_tag && g_receiver.stats().frames >= 2 && g_launch_viewer && !no_viewer && shown) {
    g_viewer_open_for_tag = true;
    char name[32];
    std::snprintf(name, sizeof name, "live-%08X.slp", tag);
    const std::string path = (std::filesystem::u8path(online::config().user_dir) / "arena" / name).u8string();
    g_viewer = (HANDLE)g_launch_viewer(path);
#ifdef _WIN32
    host::g_viewer_pid.store(g_viewer ? GetProcessId(g_viewer) : 0);   // its window in front: this game's pads neutral (#143)
#endif
    event(g_viewer ? "viewer opened on %s" : "viewer did not open on %s", name);
  }
  if (g_receiver.ended()) {
    const auto& s = g_receiver.stats();
    event("game %08X over: %u frames written, %u duplicates, %u gaps", tag, s.frames, s.duplicates, s.gaps);
  }
}

namespace {

void member_message(const std::vector<uint8_t>& m) {
  if (m.empty()) return;
  switch (m[0]) {
    case kWelcome:
      if (m.size() >= 2) {
        g_self = m[1];
        event(g_self == kNone ? "the room refused this member" : "in the room as member %u", g_self);
        if (g_self == kNone && m.size() >= 3 && m[2] == 1 && !g_test.on) {
          // A full room: this player is not in it. Say so beside the room tab for a while.
          say_room_full(true);
          g_close_room = true;
        } else if (g_self == kNone && m.size() >= 3 && m[2] == 2 && !g_test.on) {
          g_notice = "That room is playing a free-for-all this build cannot join";
          g_notice_until = now_ms() + 10000;
          g_close_room = true;
        } else if (g_self == kNone && m.size() >= 3 && m[2] == 4 && !g_test.on) {
          g_notice = "That lobby has couch players or 5-6 players: update Melee Unlocked to join";
          g_notice_until = now_ms() + 10000;
          g_close_room = true;
        } else if (g_self == kNone && m.size() >= 3 && m[2] == 3 && !g_test.on) {
          g_notice = "The host removed you from that lobby";
          g_notice_until = now_ms() + 10000;
          g_kicked_room = g_room_code;
          g_kicked_until = now_ms() + 10 * 60 * 1000;
          g_close_room = true;
        }
      }
      return;
    case kRoomState: {
      Room r;
      if (!decode(m.data() + 1, m.size() - 1, r)) { event("room message refused"); return; }
      if (r.rev != g_room.rev) {
        if (g_lobby && g_self != kNone)
          for (const Member& nm : r.members)
            if (!is_bot(nm) && nm.id != g_self && !find(g_room, nm.id)) lobby_note_join(nm.name);
        g_room = r;
        if (!r.in_game) g_wait_room = false;
        event("room rev %u: ring %d %d, line %zu, games %u%s", r.rev, (int)r.ring[0], (int)r.ring[1], r.line.size(), r.games,
              ring_slot(r, g_self) >= 0 ? " (fighting)" : "");
      }
      return;
    }
    case kPings:
      for (size_t k = 0; m.size() >= 2 && k < m[1] && 2 + 3 * k + 3 <= m.size(); ++k) {
        const size_t at = 2 + 3 * k;
        if (m[at] < kMaxMembers) g_ping[m[at]] = (int16_t)(m[at + 1] << 8 | m[at + 2]);
      }
      return;
    case kFeed:
      watch_feed(m.data() + 1, m.size() - 1);
      return;
    case kScore:
      take_score(m);
      return;
    case kMedia:
      if (mu_plugin::media_loaded() && m.size() > 2 && m.size() <= 202 && m[1] != g_self) mu_plugin::room_message(2, m[1], m.data() + 2, m.size() - 2);
      return;
    case kMeshGo:
      if (m.size() >= 5) mesh_go(get32(&m[1]));
      return;
    case kReadyAll:
      if (m.size() >= 3) g_ready_mask = (uint16_t)(m[1] << 8 | m[2]);
      return;
    case kWarming:
      if (m.size() >= 3) {
        const uint16_t mask = (uint16_t)(m[1] << 8 | m[2]);
        if (mask != g_warming_mask) event("warming up in Training: mask %04X", mask);
        g_warming_mask = mask;
      }
      return;
    case kClosed:
      g_member_closed = true;   // handled after the links are read (this closes them)
      return;
    case kNote: {
      size_t at = 1;
      std::string line;
      if (get_str(m, at, line) && !line.empty()) { g_notice = line; g_notice_until = now_ms() + 6000; }
      return;
    }
    case kChat:
      if (m.size() > 2 && m[1] != g_self) chat_deliver(m[1], m.data() + 2, m.size() - 2);
      return;
    default:
      return;
  }
}

void send_to_host(const std::vector<uint8_t>& m, bool bulk = false) {
  if (!g_hosting && !g_links.empty()) send(g_links[0], m, bulk);
}

void open_room() {
  g_active = true;
  g_hosting = true;
  g_room = Room{};
  g_self = join(g_room, g_code, g_name);
  g_ping.fill(-1);
  event("room opened by %s", g_code.c_str());
}

// Links of a room this game has left: kept up a moment so the goodbye gets out, then closed.
std::vector<std::pair<uint64_t, Link>> g_closing;

void close_links_soon() {
  const uint64_t at = now_ms() + 800;
  for (Link& l : g_links) {
    drop_later(l.mm);
    if (l.np) g_closing.emplace_back(at, std::move(l));
  }
  g_links.clear();
}

// This game is in no room any more: links closed, its viewer window closed, the search the room
// started on the online character select ended (a player who left is free to play anyone).
void room_over_here(const char* why, bool end_search) {
  g_room_over_ms.store(now_ms() | 1);
  close_links_soon();
  close_viewer();
  g_receiver.close();
  g_viewer_open_for_tag = false;
  g_sending = false;
  if (end_search && online::in_online_menus()) {
    const online::ArenaMatchStatus st = online::arena_match_status();
    const bool searching = st.state >= (int)Matchmaking::INITIALIZING && st.state <= (int)Matchmaking::CONNECTION_SUCCESS;
    if (searching && !st.in_match && (st.mode == Matchmaking::DIRECT || st.mode == Matchmaking::TEAMS)) online::native_cleanup_match();
  }
  if (g_yg) {
    g_yg = false; g_yg_seen_host = false; g_yg_invite = false;
    g_yg_close_at = now_ms() + 800;
  }
  g_active = false; g_hosting = false; g_room = Room{}; g_self = kNone; g_status.clear();
  g_lobby = false; g_room_code.clear(); g_host_conn.clear(); g_host_code.clear(); g_hello_since = 0; g_ready.fill(false);
  g_wait_room = false; g_pair_code.clear(); g_yield_to = nullptr; g_sent_rev = 0xFFFFFFFFu;
  g_next_match_ms = 0; g_test_wait_since = 0; g_relay_tag = 0; g_relay_from = kNone; g_pending_end_tag = 0;
  mesh_reset();
  mesh_clear_peer();
  g_ping.fill(-1);
  event("%s", why);
}

// Rules > Leave the room. A member says goodbye to the host (the host takes it as that member
// leaving); a host tells everyone the room is over. Only between games (the panel is on the
// character select).
void leave_room() {
  clear_plan();
  if (!g_active) return;
  if (g_hosting) {
    for (Link& l : g_links) if (l.id != kNone) send(l, std::vector<uint8_t>{kClosed});
    room_over_here("left the room (it closes for everyone)", true);
  } else {
    if (!g_links.empty()) send(g_links[0], std::vector<uint8_t>{kAction, (uint8_t)Act::Leave, 0});
    room_over_here("left the room", true);
  }
  g_notice = "You left the room";
  g_notice_until = now_ms() + 5000;
}

// Under YouGame: this player's YouGame id and name stand for them in the room (the room's seats carry
// the same id, which the arena's games are found by).
bool yg_identity() {
  const yougame::Identity id = yougame::identity();
  if (!id.ok || id.player_id.empty()) {
    g_notice = id.error.empty() ? "YouGame is not signed in yet" : id.error;
    g_notice_until = now_ms() + 6000;
    return false;
  }
  g_code = id.player_id;
  g_name = id.name.empty() ? std::string("Player") : id.name;
  return true;
}

// Under the launcher with no YouGame app (no friend flow, so no app invites): friends meet by connect code, as on
// Slippi. A host's arena room is named by its own YouGame connect code (arena_by_code_room), so a friend who adds
// that code joins it. When two players each alone add each other, the lower code keeps hosting and the other
// joins; a host still alone 60 s after adding a code joins that friend's room (the friend may be hosting others; the
// wait is long so a friend whose first room opens slowly still finds the host there).
bool yg_by_code() { return !yougame::friends_flow(); }
// The by-code Lobby (1.0.40 to 1.0.57) is off (owner 12-03: "disable Arena for YouGame", one path): under YouGame a
// typed code or name joins that player's native Friends room (slippi_online.cpp join_friends_typed) and the
// Friends row opens this player's own Friends room. The Arena stays Slippi's.
constexpr bool kLobbyOn = false;
struct YgByCode {
  std::string adding;           // the code this lone host added and waits for
  uint64_t adding_since = 0;
  std::string rejoin;           // the friend's room this player is joining, tried again while its host is not in
  std::string rejoin_code;
  uint64_t rejoin_at = 0, rejoin_until = 0;
} g_ygc;

std::string player_code_room(const std::string& code) {
  return arena_by_code_room(yougame::arena_room::code_scope() + ":" + code);
}

void yg_open(const std::string& room, bool own = false) {
  g_yg = true;
  g_yg_seen_host = false;
  g_yg_close_at = 0;
  g_links.clear();
  g_ping.fill(-1);
  std::string code = room;
  if (room.empty() || own) {
    open_room();
    if (room.empty() && yg_by_code()) {
      const std::string mine = yougame::identity().code;
      if (!mine.empty()) code = player_code_room(mine);
    }
  } else {
    g_active = true; g_hosting = false; g_room = Room{}; g_self = kNone;
    event("joining the arena %s", room.c_str());
  }
  g_lobby = kLobbyOn && yougame::session() && yg_by_code() && !g_test.on && launcher_room.empty();
  // This select explicitly opened the standalone Friends room. Keep it while the YouGame Friends
  // CSS is visible; the old Arena-only guard must not close the room on the next tick.
  if (g_lobby) g_keep_room = true;
  g_room_code = code;
  g_host_conn.clear(); g_host_code.clear();
  g_hello_since = 0; g_hello_at = 0; g_hostmsg_at = 0;
  g_ready.fill(false);
  yougame::arena_room::open(code);
}

void yg_join_code(const std::string& other) {
  const std::string room = player_code_room(other);
  if (g_active) leave_room();
  g_ygc.adding.clear();
  g_ygc.rejoin = room; g_ygc.rejoin_code = other;
  g_ygc.rejoin_at = 0; g_ygc.rejoin_until = now_ms() + 90000;
  event("joining %s's arena by code", other.c_str());
  yg_open(room);
}

// Each frame under YouGame by code: a lone host's wait for the code it added, and a join whose host is not in yet.
void yg_by_code_tick() {
  const uint64_t now = now_ms();
  if (!g_ygc.adding.empty()) {
    if (!g_active || !g_hosting || people(g_room) > 1) g_ygc.adding.clear();
    else if (now - g_ygc.adding_since > 60000 && g_lobby) {
      // The lower-code player owns the meeting room. Moving it after a timeout can make two
      // reciprocal entries cross paths, so keep the room open for a later join instead.
      g_ygc.adding.clear();
    } else if (now - g_ygc.adding_since > 60000) {
      const std::string other = g_ygc.adding;
      event("%s has not come in: joining their room", other.c_str());
      yg_join_code(other);
    }
  }
  if (g_ygc.rejoin.empty()) return;
  if (g_active && !g_hosting && g_yg_seen_host) { g_ygc.rejoin.clear(); return; }   // in the friend's room
  if (now > g_ygc.rejoin_until) {
    event("%s's arena never opened", g_ygc.rejoin_code.c_str());
    g_notice = g_ygc.rejoin_code + "'s room is not open. They add your code to start one.";
    g_notice_until = now + 8000;
    g_ygc.rejoin.clear();
    return;
  }
  if (!g_active && g_ygc.rejoin_at && now >= g_ygc.rejoin_at) {
    g_ygc.rejoin_at = 0;
    yg_open(g_ygc.rejoin);
  }
}

// ---- the Lobby ----
bool lobby_mode() { return kLobbyOn && yougame::session() && yg_by_code() && !g_test.on && launcher_room.empty(); }
std::string upper(std::string s) { for (char& c : s) c = (char)std::toupper((unsigned char)c); return s; }
std::string my_yg_code() { return upper(yougame::identity().code); }
std::string home_room() { const std::string c = my_yg_code(); return c.empty() ? std::string() : player_code_room(c); }
void toast(const std::string& line, uint64_t ms = 6000) { g_toast = line; g_toast_until = now_ms() + ms; }
std::vector<uint8_t> hello_bytes() {
  std::vector<uint8_t> h = {kHello};
  put_str(h, g_code);
  put_str(h, g_name);
  h.push_back(0);
  h.push_back(1);
  h.push_back(kWireVersion);
  put_str(h, my_yg_code());   // the Lobby: who this is by YouGame code (older builds stop at the wire byte)
  return h;
}
void lobby_note_join(const std::string& name) {
  const bool fighting = g_room.in_game && my_slot() >= 0;
  toast(name + (fighting ? " is watching your match" : " joined the lobby"));
  event("%s %s", name.c_str(), fighting ? "is watching (came in during the match)" : "joined the lobby");
}

// Out of this lobby on the way to another: a host with people hands it on (they make the lowest member left the
// host themselves), a member just goes (the host sees the seat leave).
void lobby_leave_for_move() {
  if (!g_active) return;
  if (!g_hosting && !g_links.empty()) send(g_links[0], std::vector<uint8_t>{kAction, (uint8_t)Act::Leave, 0});
  room_over_here(g_hosting && people(g_room) > 1 ? "left the lobby: it goes on with a new host" : "left the lobby", false);
}

// This player's own lobby, on their code's room.
void lobby_open_home() {
  if (g_active) lobby_leave_for_move();
  g_join = {};
  event("this player's own lobby opens (their code's room)");
  yg_open({});
}

// To wherever `other` is: their code's room, where they are, or their door that sends this player on. A room with
// nobody in it yet is this player's to hold until the friend comes (they join it then).
void lobby_go(std::string other) {
  other = upper(other);
  const std::string mine = my_yg_code();
  if (other.empty() || other == mine) return;
  const std::string room = player_code_room(other);
  if (g_kicked_until > now_ms() && g_kicked_room == room) {
    g_notice = "The host removed you from that lobby";
    g_notice_until = now_ms() + 6000;
    return;
  }
  if (g_active && g_room_code == room) return;
  if (g_active && g_hosting)
    for (const Member& mm : g_room.members) {
      if (is_bot(mm) || mm.id == g_self) continue;
      const auto it = g_member_yg.find(mm.code);
      if (it == g_member_yg.end() || it->second != other) continue;
      event("%s is already in this lobby: staying", other.c_str());
      g_notice = mm.name + " is already in your lobby";
      g_notice_until = now_ms() + 5000;
      return;
    }
  if (g_active) lobby_leave_for_move();
  g_join = {other, 0, 0};
  event("going to %s's lobby", other.c_str());
  g_notice = "Going to " + other + "'s lobby";
  g_notice_until = now_ms() + 6000;
  yg_open(room);
}

void lobby_take_over(const char* why) {
  g_hosting = true;
  g_room = Room{};
  g_self = join(g_room, g_code, g_name);
  g_links.clear();
  g_host_conn.clear(); g_host_code.clear();
  g_sent_rev = 0xFFFFFFFFu;
  g_ready.fill(false);
  event("%s: this game holds the lobby %s", why, g_room_code.c_str());
  g_status = g_join.code.empty() ? std::string("Waiting for friends") : "Waiting for " + g_join.code;
}

void lobby_adopt_host(const std::string& conn, const std::vector<yougame::arena_room::Seat>& seats, bool hello_now) {
  g_host_conn = conn;
  g_host_code.clear();
  for (const auto& s : seats) if (s.conn == conn) g_host_code = s.id;
  g_links.clear();
  Link l;
  l.yg = conn;
  l.was_ready = true;
  l.hello_sent = !hello_now;
  l.ready_at = now_ms();
  g_links.push_back(std::move(l));
  g_yg_seen_host = true;
}

// The host's seat left the room: the lowest member left hosts (every member works it out the same way from the
// room they all have), with the games, the line and the scores as they were.
void lobby_host_gone(const std::vector<yougame::arena_room::Seat>& seats, const std::string& me) {
  Room r = g_room;
  uint8_t old = kNone;
  for (const Member& m : r.members) if (!is_bot(m) && m.code == g_host_code) old = m.id;
  if (old == kNone) old = owner(r);
  const Member* om = find(r, old);
  const std::string old_name = om ? om->name : std::string("The host");
  if (old != kNone) {
    if (r.in_game && ring_slot(r, old) >= 0) game_end(r, kNone);
    leave(r, old);
  }
  std::vector<uint8_t> gone;   // whoever's seat is gone too (left with the host, or dropped)
  for (const Member& m : r.members) {
    if (is_bot(m) || m.id == g_self) continue;
    bool there = false;
    for (const auto& s : seats) there |= s.id == m.code;
    if (!there) gone.push_back(m.id);
  }
  for (uint8_t id : gone) leave(r, id);
  const uint8_t next = owner(r);
  const Member* nm = find(r, next);
  if (!nm) { lobby_take_over("the lobby emptied"); return; }
  g_room = r;
  g_ready.fill(false);
  if (next == g_self) {
    g_hosting = true;
    g_host_conn.clear(); g_host_code.clear();
    g_links.clear();
    for (const auto& s : seats) {
      if (s.conn == me) continue;
      for (const Member& m : g_room.members)
        if (!is_bot(m) && m.code == s.id) {
          Link l;
          l.yg = s.conn; l.id = m.id; l.wire = kWireVersion; l.was_ready = true; l.hello_sent = true;
          g_links.push_back(std::move(l));
        }
    }
    ++g_room.rev;
    g_sent_rev = 0xFFFFFFFFu;
    event("%s left: this game hosts the lobby now (%d people)", old_name.c_str(), people(g_room));
    toast(old_name + " left: you're the host now");
    return;
  }
  std::string conn;
  for (const auto& s : seats) if (s.id == nm->code) conn = s.conn;
  event("%s left: %s hosts the lobby now", old_name.c_str(), nm->name.c_str());
  toast(old_name + " left: " + nm->name + " is the host now");
  g_links.clear();
  if (conn.empty()) { g_host_conn.clear(); g_host_code.clear(); g_hello_since = 0; return; }   // their seat shows next
  g_host_conn = conn;
  g_host_code = nm->code;
  Link l;
  l.yg = conn; l.was_ready = true; l.hello_sent = true; l.ready_at = now_ms();
  g_links.push_back(std::move(l));
}

// A member each frame, before the room's messages: the host, a hello until it answers (to everyone while nobody has),
// a lobby nobody holds taken over, a host that left followed.
void lobby_member_links(const std::vector<yougame::arena_room::Seat>& seats, const std::string& me) {
  namespace ar = yougame::arena_room;
  const uint64_t now = now_ms();
  const auto present = [&seats](const std::string& conn) {
    for (const auto& s : seats) if (s.conn == conn) return true;
    return false;
  };
  if (!g_host_conn.empty() && !present(g_host_conn)) {
    if (g_self != kNone) { lobby_host_gone(seats, me); return; }
    g_host_conn.clear(); g_host_code.clear(); g_links.clear();   // it answered, then went before the room came
  }
  if (!g_host_conn.empty() && !g_links.empty()) {
    Link& l = g_links[0];
    if (g_self == kNone && (!l.hello_sent || now - l.ready_at > 3000)) {
      l.hello_sent = send(l, hello_bytes());
      l.ready_at = now;
    }
    g_hello_since = 0;
    return;
  }
  if (!g_hello_since) g_hello_since = now;
  if (now - g_hello_at > 1500) { g_hello_at = now; ar::send("", hello_bytes()); }
  g_status = g_join.code.empty() ? std::string("Joining the lobby") : "Looking for " + g_join.code;
  if (now - g_hello_since > 5000) lobby_take_over("nobody holds this lobby yet");
}

// A door's word: the friend this player came for is in another lobby. Followed only for that friend, and only while
// this player has nobody else here.
void lobby_redirect(const std::vector<uint8_t>& m) {
  size_t at = 1;
  std::string owner_code, room;
  if (!get_str(m, at, owner_code) || !get_str(m, at, room) || room.empty()) return;
  owner_code = upper(owner_code);
  if (!g_lobby || g_join.code.empty() || owner_code != g_join.code) return;
  if (g_self != kNone && people(g_room) > 1) return;
  if (room == g_room_code) return;
  if (g_join.hops >= 4) {
    if (g_join.hops == 4) { event("%s's lobby keeps moving: staying here", owner_code.c_str()); g_join.hops = 5; }
    return;
  }
  if (room == home_room()) {
    // They went to this player's code while this player went to theirs (both typed the other's): the lower code
    // holds the lobby at home, the other comes to it a moment later.
    if (my_yg_code() < owner_code) {
      event("%s is coming to this player's code: holding the lobby here", owner_code.c_str());
      lobby_open_home();
    } else if (!g_join.retry_at) {
      g_join.retry_at = now_ms() + 2500;
      event("%s is on the way here: going to them again in a moment", owner_code.c_str());
    }
    return;
  }
  const LobbyJoin keep{g_join.code, g_join.hops + 1, 0};
  event("%s is in another lobby: going there", owner_code.c_str());
  lobby_leave_for_move();
  g_join = keep;
  yg_open(room);
}

void lobby_invite_in(const std::vector<uint8_t>& m) {
  size_t at = 1;
  std::string target, from, room, from_code;
  if (!get_str(m, at, target) || !get_str(m, at, from) || !get_str(m, at, room)) return;
  get_str(m, at, from_code);
  if (upper(target) != my_yg_code() || room.empty() || room == g_room_code) return;
  if (g_invite.room == room && now_ms() < g_invite.until) return;   // the same invite again
  g_invite = {from.empty() ? from_code : from, upper(from_code), room, now_ms() + 120000};
  event("%s invites this player to their lobby", g_invite.from.c_str());
  toast(g_invite.from + " invites you to their lobby", 10000);
}

void lobby_accept_invite() {
  if (g_invite.room.empty() || now_ms() > g_invite.until) return;
  const LobbyInvite inv = g_invite;
  g_invite = {};
  if (g_active) lobby_leave_for_move();
  g_join = {inv.from_code, 0, 0};
  event("going to %s's lobby (their invite)", inv.from.c_str());
  yg_open(inv.room);
}

void lobby_send_invite(std::string code) {
  code = upper(code);
  if (code.empty() || code == my_yg_code()) return;
  if (!g_active) lobby_open_home();
  g_msgr = {code, player_code_room(code), now_ms() + 15000, 0, 0};
  yougame::arena_room::side_open(1, g_msgr.room);
  event("inviting %s to this lobby", code.c_str());
  g_notice = "Inviting " + code;
  g_notice_until = now_ms() + 6000;
}

void lobby_kick(uint8_t id) {
  if (!g_hosting || id == g_self) return;
  const Member* m = find(g_room, id);
  if (!m || is_bot(*m)) return;
  const std::string name = m->name, code = m->code;
  if (Link* l = link_of(id)) { send(*l, std::vector<uint8_t>{kKicked}); l->id = kNone; }
  g_kicked[code] = now_ms() + 10 * 60 * 1000;
  member_gone(id);
  event("removed %s from the lobby", name.c_str());
  g_notice = "Removed " + name;
  g_notice_until = now_ms() + 5000;
}

void lobby_set_kind(Ring kind) {
  if (!g_hosting) return;
  std::string why;
  if (kind == g_room.kind) return;
  if (!switch_offered(g_room, kind, &why)) {
    g_notice = why.empty() ? std::string("Not now") : why;
    g_notice_until = now_ms() + 4000;
    event("the host's pick of %s was refused: %s", ring_name(kind), g_notice.c_str());
    return;
  }
  if (propose_switch(g_room, g_self, kind))
    for (uint8_t v : switch_voters(g_room)) vote_switch(g_room, v, true);
  event("the host set the lobby to %s", ring_name(kind));
}

bool lobby_host_message(const std::string& from, const std::vector<uint8_t>& m, const std::vector<yougame::arena_room::Seat>& seats) {
  switch (m[0]) {
    case kRedirect: if (people(g_room) <= 1) lobby_redirect(m); return true;
    case kInvite: lobby_invite_in(m); return true;
    case kHostHere: {
      // Two games hold one room (both came in first): the one with fewer people, then the higher id, goes over.
      if (m.size() < 2) return true;
      size_t at = 2;
      std::string their_id;
      get_str(m, at, their_id);
      const int theirs = m[1], mine = people(g_room);
      if (mine <= 1 && (theirs > mine || (theirs == mine && !their_id.empty() && their_id < g_code))) {
        event("another game holds this lobby: joining it");
        g_hosting = false; g_room = Room{}; g_self = kNone; g_sent_rev = 0xFFFFFFFFu;
        lobby_adopt_host(from, seats, true);
      }
      return true;
    }
    case kReady:
      for (Link& l : g_links) if (l.yg == from && l.id < kMaxMembers && m.size() >= 2) g_ready[l.id] = m[1] != 0;
      return true;
    default:
      return false;
  }
}

void lobby_member_message(const std::string& from, const std::vector<uint8_t>& m, const std::vector<yougame::arena_room::Seat>& seats) {
  switch (m[0]) {
    case kRedirect: lobby_redirect(m); return;
    case kInvite: lobby_invite_in(m); return;
    case kHello: return;   // another arrival's hello to everyone
    case kHostHere: if (g_host_conn.empty()) lobby_adopt_host(from, seats, true); return;
    case kWelcome:
      if (!g_host_conn.empty() && from != g_host_conn) return;
      if (g_host_conn.empty() && m.size() >= 2 && m[1] != kNone) lobby_adopt_host(from, seats, false);
      member_message(m);
      return;
    case kMove: {
      // Two teams met: this player goes with their team to the other Lobby (their couch player comes back with them).
      if (from != g_host_conn) return;
      size_t at = 1;
      std::string to;
      if (!get_str(m, at, to) || to.empty()) return;
      event("the host takes the team to %s's lobby", to.c_str());
      toast("Your team found a team: going to their lobby");
      lobby_go(to);
      return;
    }
    case kKicked:
      if (from != g_host_conn) return;
      g_kicked_room = g_room_code;
      g_kicked_until = now_ms() + 10 * 60 * 1000;
      room_over_here("the host removed this player from the lobby", true);
      g_notice = "The host removed you from the lobby";
      g_notice_until = now_ms() + 8000;
      g_home_left = false;
      return;
    default:
      if (from == g_host_conn) member_message(m);
      return;
  }
}

// The door: while this player is in someone else's lobby, a connection on their own code's room that sends whoever
// arrives there on to them, and hears invites meant for them.
void lobby_door_tick() {
  namespace ar = yougame::arena_room;
  const std::string home = home_room();
  const bool want = g_lobby && g_active && g_yg && !home.empty() && !g_room_code.empty() && g_room_code != home;
  if (!want) {
    if (ar::side_state(0) != 0) { ar::side_close(0); g_door_told.clear(); event("the door on this player's code closed"); }
    return;
  }
  const int st = ar::side_state(0);
  if (ar::side_code(0) != home || st == 0) {
    if (now_ms() >= g_door_retry_at) { ar::side_open(0, home); g_door_told.clear(); event("the door on this player's code opens"); }
    return;
  }
  if (st == -1) { ar::side_close(0); g_door_retry_at = now_ms() + 5000; return; }
  if (st != 2) return;
  if (g_door_room != g_room_code) { g_door_room = g_room_code; g_door_told.clear(); }
  std::vector<uint8_t> redirect = {kRedirect};
  put_str(redirect, my_yg_code());
  put_str(redirect, g_room_code);
  const std::string me = ar::side_me(0);
  const uint64_t now = now_ms();
  for (const auto& seat : ar::side_roster(0)) {
    if (seat.conn == me || seat.conn.empty()) continue;
    uint64_t& told = g_door_told[seat.conn];
    if (told && now - told < 4000) continue;
    told = now;
    ar::side_send(0, seat.conn, redirect);
  }
  std::string from;
  std::vector<uint8_t> m;
  for (int n = 0; n < 64 && ar::side_pop(0, &from, &m); ++n) {
    if (m.empty()) continue;
    if (m[0] == kHello) ar::side_send(0, from, redirect);
    else if (m[0] == kInvite) lobby_invite_in(m);
  }
}

void lobby_messenger_tick() {
  namespace ar = yougame::arena_room;
  if (g_msgr.room.empty()) return;
  const uint64_t now = now_ms();
  if (now > g_msgr.until || (g_msgr.sent >= 2 && now > g_msgr.next_at)) {
    if (!g_msgr.sent) { g_notice = "Could not reach " + g_msgr.target; g_notice_until = now + 6000; }
    ar::side_close(1);
    g_msgr = {};
    return;
  }
  const int st = ar::side_state(1);
  if (st == -1) {
    g_notice = "Could not reach " + g_msgr.target;
    g_notice_until = now + 6000;
    ar::side_close(1);
    g_msgr = {};
    return;
  }
  if (st != 2 || !g_active || g_room_code.empty() || ar::state() != 2 || now < g_msgr.next_at) return;
  std::vector<uint8_t> inv = {kInvite};
  put_str(inv, g_msgr.target);
  put_str(inv, g_name);
  put_str(inv, g_room_code);
  put_str(inv, my_yg_code());
  ar::side_send(1, "", inv);
  ++g_msgr.sent;
  g_msgr.next_at = now + 1500;
  if (g_msgr.sent == 1) {
    g_notice = "Invite sent to " + g_msgr.target;
    g_notice_until = now + 6000;
    event("invite sent to %s", g_msgr.target.c_str());
  }
}

// The host: a fighter who has not locked in for 45 s while the others in the ring have, with someone waiting to
// play, goes out to watch, and the next in line plays (owner 11-27: an away friend held everyone up).
void lobby_afk_tick() {
  if (!g_hosting || !g_lobby || g_room.in_game || !ring_ready(g_room) || g_room.line.empty()) { g_afk_key.clear(); return; }
  std::string key = std::to_string(g_room.games);
  for (int s = 0; s < ring_size(g_room); ++s) key += "/" + std::to_string(g_room.ring[s]);
  if (key != g_afk_key) { g_afk_key = key; g_afk_since = now_ms(); return; }
  uint8_t lagging = kNone;
  int unready = 0, ready = 0;
  for (int s = 0; s < ring_size(g_room); ++s) {
    const uint8_t id = g_room.ring[s];
    const Member* m = find(g_room, id);
    if (!m || is_bot(*m)) continue;
    const bool r = id == g_self ? online::arena_match_status().local_ready : (id < kMaxMembers && g_ready[id]);
    if (r) ++ready;
    else { ++unready; lagging = id; }
  }
  if (unready != 1 || ready == 0) { g_afk_since = now_ms(); return; }
  if (now_ms() - g_afk_since < 45000) return;
  const Member* m = find(g_room, lagging);
  const std::string name = m ? m->name : std::string("A player");
  event("%s has not locked in for 45 s with the others ready: the next in line plays", name.c_str());
  give_up(g_room, lagging);
  if (line_place(g_room, lagging) >= 0) toggle_line(g_room, lagging);   // out of the line too: watching
  toast(name + " was away: the next in line plays");
  g_afk_key.clear();
}

// Each frame under YouGame by code, before the room's own work: this player's lobby on the select, the door, an
// invite on its way, the ready word, the away rule, a move to a friend tried again.
// ---- public Lobbies (owner 11-28) ----
// A host marks the Lobby "Looking for" a format (Rules > Looking for: 2v2, 3v3 or Free-for-all). It then says so on
// the board, a room of the same transport every Lobby can open (no YouGame matchmaking): its host, how many are in
// and how many it needs. Anyone alone (or with their couch player) on the Lobby select sees the first one that has room
// for them on the Join page and joins it with one press (Y). A team that is complete (2 of 2v2, 3 of 3v3) goes on
// listing itself as a team looking for another team of its size; two such meet, the team with the lower host code
// goes to the other Lobby (kMove), and the bigger Lobby plays the format.
const char* const kBoardCode = "MU#PUBLIC";   // the board's room is arena_by_code_room of it
// Public Lobbies: on from 1.0.45 (owner 11-29, the couch pair's Doubles when YouGame's queue counts tickets): proven
// end to end by tri_tools/yg_lobby.py scenarios team (3v3 teams meet) and pair (a couch pair and two solos: 2v2).
constexpr bool kPublicLobbies = true;
uint8_t g_want = 0;                           // the host's "Looking for": 0 off, 1 2v2, 2 3v3, 3 free-for-all
uint64_t g_seek_until = 0;                    // this player looks for public Lobbies until then (Act::SeekPublic)
struct Listing { std::string code, name, room; uint8_t want = 0, players = 0; uint64_t seen = 0; };
std::vector<Listing> g_listings;
uint64_t g_board_sent = 0, g_move_at = 0;
std::string g_move_to;
int team_size(uint8_t want) { return want == 1 ? 2 : want == 2 ? 3 : want == 3 ? 6 : 0; }
const char* want_name(uint8_t want) { return want == 1 ? "2v2" : want == 2 ? "3v3" : want == 3 ? "Free-for-all" : "Off"; }
// A listing's line for the Join page: "HERO's lobby: 3v3, needs 1" or "HERO's team of 3: looking for a team".
std::string listing_line(const Listing& l) {
  const int need = team_size(l.want) - (int)l.players;
  if (need > 0) return l.name + "'s lobby: " + want_name(l.want) + ", needs " + std::to_string(need);
  return l.name + "'s team of " + std::to_string(l.players) + ": " + want_name(l.want) + ", looking for a team";
}
// What this Lobby lists now: nothing while it plays the format it wanted (full) or nobody asked.
bool listing_now(int* need) {
  if (!g_hosting || !g_lobby || !g_want) return false;
  const int size = team_size(g_want), have = players(g_room);
  if (need) *need = size - have;
  return have <= size;
}
void public_tick() {
  namespace ar = yougame::arena_room;
  const uint64_t now = now_ms();
  if (!kPublicLobbies) { g_want = 0; g_listings.clear(); return; }
  if (!g_move_to.empty() && now >= g_move_at) {   // this host's team follows its members to the other Lobby
    const std::string to = g_move_to;
    g_move_to.clear();
    event("the team goes to %s's lobby", to.c_str());
    lobby_go(to);
    return;
  }
  const bool on_select = online::in_online_menus() && !online::arena_match_status().in_match;
  const bool alone = g_active && g_hosting && g_lobby && people(g_room) <= 1;
  // Seekers look at the board only while they asked to (the Join page open, two minutes): nobody else opens it.
  const bool seeking = now < g_seek_until;
  const bool want_board = g_active && g_lobby && on_select && (listing_now(nullptr) || (alone && !g_want && seeking));
  const std::string board = arena_by_code_room(kBoardCode);
  // Out of a Lobby, the online menu's Lobbies page reads the board (browse_public): left open while it reads.
  if (!want_board && !g_active && now - g_browse_asked.load() < 5000) return;
  if (!want_board) {
    if (ar::side_state(2) != 0) ar::side_close(2);
    g_listings.clear();
    return;
  }
  const int st = ar::side_state(2);
  if (ar::side_code(2) != board || st == 0 || st == -1) {
    static uint64_t retry = 0;
    if (now >= retry) { retry = now + 5000; ar::side_open(2, board); event("the board of public lobbies opens"); }
    return;
  }
  if (st != 2) return;
  int need = 0;
  if (listing_now(&need) && now - g_board_sent > 3000) {
    g_board_sent = now;
    std::vector<uint8_t> m = {kListing, g_want, (uint8_t)std::min(players(g_room), 255)};
    put_str(m, my_yg_code());
    put_str(m, g_name);
    put_str(m, g_room_code);
    ar::side_send(2, "", m);
  }
  std::string from;
  std::vector<uint8_t> m;
  for (int n = 0; n < 64 && ar::side_pop(2, &from, &m); ++n) {
    if (m.size() < 3 || m[0] != kListing) continue;
    Listing l;
    l.want = m[1]; l.players = m[2];
    size_t at = 3;
    if (!get_str(m, at, l.code) || !get_str(m, at, l.name) || !get_str(m, at, l.room)) continue;
    l.code = upper(l.code);
    if (l.code == my_yg_code() || !team_size(l.want)) continue;
    l.seen = now;
    bool known = false;
    for (Listing& k : g_listings) if (k.code == l.code) { k = l; known = true; }
    if (!known) { g_listings.push_back(l); event("public lobby seen: %s", listing_line(l).c_str()); }
  }
  g_listings.erase(std::remove_if(g_listings.begin(), g_listings.end(), [now](const Listing& l) { return now - l.seen > 10000; }),
                   g_listings.end());
  // Two complete teams of one size looking for each other: the one with the lower host code goes over.
  if (listing_now(&need) && need == 0 && g_want != 3 && g_move_to.empty() && !g_room.in_game) {
    for (const Listing& l : g_listings) {
      if (l.want != g_want || (int)l.players != team_size(g_want) || !(my_yg_code() < l.code)) continue;
      event("a team of %d meets %s's team: this team goes there", team_size(g_want), l.name.c_str());
      toast("Found a team: going to " + l.name + "'s lobby");
      std::vector<uint8_t> mv = {kMove};
      put_str(mv, l.code);
      for (Link& k : g_links) if (k.id != kNone) send(k, mv);
      g_move_to = l.code;
      g_move_at = now + 1500;
      g_want = 0;
      break;
    }
  }
}
// The first public Lobby with room for this player (and their couch player), else null.
const Listing* public_for_me() {
  const int mine = g_active ? std::max(1, players(g_room)) : 1;
  for (const Listing& l : g_listings)
    if (team_size(l.want) - (int)l.players >= mine) return &l;
  return nullptr;
}
// The couch pair's Doubles fallback (public_2v2_fallback): 0 none, 1 a couch pair, 2 a player alone.
std::atomic<int> g_fallback{0};
uint64_t g_fallback_since = 0;
int g_couch_request = -1;   // a controller the fallback asks couch_tick to seat as Player 2
void fallback_tick() {
  const int f = g_fallback.load();
  if (!f) return;
  const bool on_select = online::in_online_menus() && !online::arena_match_status().in_match;
  if (!g_active || !g_hosting || !g_lobby || !on_select) return;
  const uint64_t now = now_ms();
  if (!g_fallback_since) {
    g_fallback_since = now;
    event("Doubles fallback: %s", f == 1 ? "the couch pair lists a public 2v2" : "a player alone looks for a public 2v2");
    toast("Finding a 2v2...");
  }
  if (f == 1) {
    const uint8_t couch = g_self != kNone ? couch_of(g_room, g_self) : kNone;
    if (couch == kNone) {
      if (g_couch_request < 0 && g_couch_pad < 0) {   // Player 2's controller: the first one beside the select's
        host::PadState pads[4];
        host::input_last_pads(pads);
        const int css = g_css_port.load() >= 0 ? g_css_port.load() : 0;
        for (int i = 0; i < 4; ++i)
          if (i != css && pads[i].err == 0) { g_couch_request = i; break; }
      }
      if (now - g_fallback_since > 10000) {   // no second controller came: list as one, a partner joins
        event("Doubles fallback: Player 2 did not come along; this Lobby lists a 2v2 for one");
        if (g_want != 1) act(Act::SetPublic, 1, {});
        g_fallback = 0;
      }
      return;
    }
    if (g_want != 1) act(Act::SetPublic, 1, {});
    event("Doubles fallback: the couch pair is in; Looking for 2v2");
    g_fallback = 0;
    return;
  }
  g_seek_until = now + 120000;   // as the Join page open does
  if (people(g_room) <= 1)
    if (const Listing* l = public_for_me()) {
      event("Doubles fallback: joining %s", listing_line(*l).c_str());
      act(Act::GoCode, 0, l->code);
      g_fallback = 0;
      return;
    }
  if (now - g_fallback_since > 15000) {
    event("Doubles fallback: no public 2v2 yet; this Lobby lists one");
    if (g_want != 1) act(Act::SetPublic, 1, {});
    g_fallback = 0;
  }
}
// Tests (hidden runs): MELEE_TEST_ARENA_PUBLIC=<1 2v2|2 3v3|3 free-for-all> marks this host's Lobby "Looking for" that
// once it is open, as the Rules row does; MELEE_TEST_ARENA_SEEK=1 joins the first public Lobby with room, as Y does.
// The launcher's Create room (--public-lobby): this host's own Lobby, listed on the board for that kind once open,
// so a room made in the launcher is the same lobby, with the same name, in the launcher and in the game (owner 11-29).
std::atomic<int> g_public_on_open{0};
void test_public_hooks() {
  static const int env_want = [] { const char* v = host::test_env::getenv("MELEE_TEST_ARENA_PUBLIC"); return v ? std::atoi(v) : 0; }();
  const int want = env_want ? env_want : g_public_on_open.load();
  static const bool seek = [] { const char* v = host::test_env::getenv("MELEE_TEST_ARENA_SEEK"); return v && *v == '1'; }();
  static bool marked = false, sought = false;
  if (want && !marked && g_active && g_hosting && g_lobby) {
    marked = true;
    event("%sLooking for %s, as the Rules row does", env_want ? "test: " : "the launcher's room: ", want_name((uint8_t)want));
    act(Act::SetPublic, (uint8_t)want);
  }
  if (seek && !sought) g_seek_until = now_ms() + 120000;   // as the Join page open does
  if (seek && !sought && g_active && g_hosting && people(g_room) <= 1)
    if (const Listing* l = public_for_me()) {
      sought = true;
      event("test: joining %s, as Y on the Join page does", listing_line(*l).c_str());
      act(Act::GoCode, 0, l->code);
    }
}

// Under YouGame's launcher sign-in the Friends row's select (Direct on a YouGame row) is this player's own Friends
// room (owner 12-03: one path, no Arena on YouGame): it opens there once per visit, so a friend who types this
// player's code or name finds them in it. The app's own flow and Slippi rows are left alone.
void friends_home_tick() {
  static bool asked = false;
  static int away = 0;
  const auto scene = slippi::native_practice::snapshot();
  const bool on_css = scene.scene_major == 8 && scene.scene_minor == 0;
  if (!on_css || !online::in_online_menus()) { if (++away > 30) asked = false; return; }
  away = 0;
  if (asked || kLobbyOn || g_test.on || !launcher_room.empty() || !yougame::session() || yougame::friends_flow()) return;
  if (yougame::menu_service() != 1 || g_css_mode.load() != (int)Matchmaking::DIRECT || css_friends_lobby() ||
      online::friends_lobby_armed() || online::arena_match_status().active || online::session_mode() >= 0) return;
  if (!yg_identity() || yougame::identity().code.empty()) return;
  asked = true;
  event("the YouGame Friends select opens this player's own Friends room");
  slippi::native_practice::submit_launcher_friends_create(false);
}

void lobby_tick() {
  friends_home_tick();
  if (!lobby_mode()) return;
  const uint64_t now = now_ms();
  // The online menu polls match state, so in_online_menus is true there too. YouGame Friends is Direct
  // until its select reports itself, and that report used to open this player's Arena lobby over Friends.
  const auto scene = slippi::native_practice::snapshot();
  const bool on_css = scene.scene_major == 8 && scene.scene_minor == 0;
  // A scene report can be one frame behind the select. The ARENA card's room is kept until the
  // select has actually been left, so that one late report does not close the room it just opened.
  static int off_css = 0;
  if (!on_css) {
    if (++off_css > 2) g_keep_room = false;
    if (g_css_mode.load() == (int)Matchmaking::DIRECT) g_css_mode.store(-1);
  } else {
    off_css = 0;
  }
  // The standalone Friends select uses Direct mode and hosts this room across games. The native
  // Friends select has its own room, and ranked and unranked do not use this room.
  const bool yougame_friends = yougame::menu_service() == 1 && g_css_mode.load() == (int)Matchmaking::DIRECT;
  if (g_active && !g_keep_room && !online::arena_match_status().in_match &&
      (css_friends_lobby() || (yougame_friends && !g_lobby) || (on_css && css_ranked_or_unranked()))) {
    event("this select is not an Arena lobby; closing it");
    lobby_leave_for_move();
  }
  const bool on_select = on_css && g_css_mode.load() == (int)Matchmaking::DIRECT && !css_friends_lobby() &&
                         !online::friends_lobby_armed();
  if (!online::in_online_menus() && !online::arena_match_status().in_match) g_home_left = false;   // a fresh visit next time
  if (!g_active && !g_home_left && on_select && now >= g_home_retry_at && !my_yg_code().empty() && yg_identity()) {
    g_home_retry_at = now + 5000;
    lobby_open_home();
  }
  if (g_join.retry_at && now >= g_join.retry_at) {
    const LobbyJoin keep{g_join.code, g_join.hops + 1, 0};
    lobby_leave_for_move();
    g_join = keep;
    if (!keep.code.empty()) yg_open(player_code_room(keep.code));
  }
  lobby_door_tick();
  lobby_messenger_tick();
  public_tick();
  test_public_hooks();
  fallback_tick();
  join_on_open_tick();
  invite_on_open_tick();
  // A Lobby that wanted a format and now has it: the host sets it (two teams met, or the last player came in).
  if (g_hosting && g_lobby && g_want && !g_room.in_game && players(g_room) >= team_size(g_want)) {
    const Ring kind = g_want == 1 ? Ring::Doubles : g_want == 2 ? Ring::Teams : Ring::Ffa;
    if (g_room.kind != kind && switch_offered(g_room, kind)) {
      event("the lobby has its %s: playing it", want_name(g_want));
      lobby_set_kind(kind);
    }
  }
  if (g_active && g_lobby && !g_hosting && g_self != kNone && !g_links.empty()) {
    const bool ready = online::arena_match_status().local_ready;
    if (ready != g_ready_sent || now - g_ready_at > 3000) {
      send(g_links[0], std::vector<uint8_t>{kReady, (uint8_t)(ready ? 1 : 0)});
      g_ready_sent = ready;
      g_ready_at = now;
    }
  }
  lobby_afk_tick();
}

// The room's own acts under YouGame; true when handled.
bool yg_act(const Pending& p) {
  if (lobby_mode()) {
    switch (p.a) {
      case Act::GoCode: if (yg_identity()) lobby_go(p.text); return true;
      case Act::InviteCode: if (yg_identity()) lobby_send_invite(p.text); return true;
      case Act::JoinInvite: if (yg_identity()) lobby_accept_invite(); return true;
      case Act::Kick: lobby_kick(p.arg); return true;
      case Act::SeekPublic:
        g_seek_until = now_ms() + 120000;
        return true;
      case Act::SetPublic:
        if (g_hosting && p.arg <= 3) {
          g_want = p.arg;
          g_board_sent = 0;
          event("Looking for: %s", want_name(g_want));
          g_notice = g_want ? std::string("Your lobby is public: looking for ") + want_name(g_want) : std::string("Your lobby is private again");
          g_notice_until = now_ms() + 5000;
        }
        return true;
      case Act::SetKind:
        if (g_hosting) lobby_set_kind((Ring)p.arg);
        return true;
      case Act::LeaveRoom:
        if (!g_active) return true;
        lobby_leave_for_move();
        g_home_left = true;
        g_join = {};
        g_notice = "You left the lobby";
        g_notice_until = now_ms() + 5000;
        return true;
      case Act::AddCode:
        if (!p.text.empty()) { if (yg_identity()) lobby_go(p.text); return true; }
        break;
      default:
        break;
    }
  }
  if (p.a == Act::FromFriends) {
    // The ARENA card on the Friends lobby's select: the lobby closes (the select's unload leaves it), the
    // online select opens in Direct's mode, and the room opens there with its invite (tick, below).
    if (g_active || !yg_identity() || !g_friends_exit) return true;
    event("from the Friends lobby to the online select, then a room");
    g_open_on_arrival = now_ms() + 30000;
    g_friends_exit();
    return true;
  }
  if (p.a == Act::JoinYouGame) {
    if (p.text.empty() || !yg_identity()) return true;
    if (g_active) leave_room();
    yg_open(p.text);
    return true;
  }
  if (p.a == Act::OpenRoom) {
    if (!g_active && yg_identity()) yg_open({});
    return true;
  }
  if (p.a == Act::AddCode && !p.text.empty() && yg_by_code()) {
    // No YouGame app: the friend's connect code, as on Slippi (yg_by_code).
    if (!yg_identity()) return true;
    const std::string mine = yougame::identity().code;
    std::string other = p.text;
    for (char& c : other) c = (char)std::toupper((unsigned char)c);
    if (other == mine) return true;
    if (g_active && !g_hosting) {
      event("only the host adds friends");
      g_notice = "Only the room's host can add friends";
      g_notice_until = now_ms() + 6000;
      return true;
    }
    const bool alone = !g_active || people(g_room) <= 1;
    if (alone && !mine.empty() && other < mine) {
      yg_join_code(other);
      return true;
    }
    if (!g_active) yg_open({});
    if (alone) { g_ygc.adding = other; g_ygc.adding_since = now_ms(); }
    event("adding %s: they add %s to come in", other.c_str(), mine.c_str());
    g_notice = "Waiting for " + other + ". They add your code " + mine;
    g_notice_until = now_ms() + 10000;
    return true;
  }
  if (p.a == Act::AddCode) {
    // Adding a friend is the app's invite for this room: a player not in a room opens one first.
    if (!g_active) {
      if (!yg_identity()) return true;
      yg_open({});
    }
    if (!g_hosting) {
      event("only the host invites");
      g_notice = "Only the room's host can invite";
      g_notice_until = now_ms() + 6000;
      return true;
    }
    g_yg_invite = true;
    return true;
  }
  return false;
}

// Add Pro AI from a Direct game: the room this player opens with the opponent, and the Pro AI that comes in
// once this player is in it; a free-for-all is proposed when the opponent has joined (direct_pro_ai_tick).
struct DirectProAi { bool pending = false; uint8_t character = 2, pro = 3; uint64_t since = 0; } g_direct_ai;

void do_act(const Pending& input) {
  Pending p = input;
  if (p.a == Act::AddCode || p.a == Act::GoCode || p.a == Act::InviteCode)
    p.text = lobby_code::typed_text(p.text);
  if (yougame::session() && !g_test.on) {
    // No Arena under YouGame (owner 12-03): a code or name goes to the Friends room route; nothing else here
    // opens or joins an Arena room on a YouGame sign-in.
    if ((p.a == Act::AddCode || p.a == Act::GoCode || p.a == Act::InviteCode) && !p.text.empty() && p.text[0] != '\x01') {
      online::join_friends_typed(p.text);
      return;
    }
    if (p.a == Act::AddCode || p.a == Act::GoCode || p.a == Act::InviteCode || p.a == Act::OpenRoom ||
        p.a == Act::JoinYouGame || p.a == Act::FromFriends || p.a == Act::JoinInvite) {
      event("no Arena on a YouGame sign-in: %d ignored", (int)p.a);
      return;
    }
  }
  if (p.a == Act::AddCode && !p.text.empty() && !lobby_code::is_connect_code(p.text) && !g_test.on) {
    // A name, a lobby's 3-letter code or its creator's name (owner 12-01: "enter friend code or YG friend name"; "a
    // lobby code could be 3 characters"): the launcher's names give the code. A listed lobby's is gone to as a
    // lobby; anyone else's is added as a code is.
    // Asked off the frame (the launcher answers over local HTTP); the answer comes back as an action. "\x01<typed>":
    // nobody matched. Before the YouGame by-code path: that one would take "User1" as the code USER1 (1.0.50 test).
    if (p.text[0] == '\x01') {
      event("nobody found for %s", p.text.c_str() + 1);
      g_notice = "No player or lobby called " + p.text.substr(1);
      g_notice_until = now_ms() + 6000;
      return;
    }
    event("looking up %s", p.text.c_str());
    std::thread([typed = p.text] {
      bool lobby = false;
      const std::string code = yougame::resolve_typed(typed, &lobby);
      if (!lobby_code::is_connect_code(code)) act(Act::AddCode, 0, "\x01" + typed);   // never loops: a code has #
      else act(lobby ? Act::GoCode : Act::AddCode, 0, code);
    }).detach();
    return;
  }
  if (yougame::session() && !g_test.on) {
    if (yg_act(p)) return;
    if (!g_yg) return;   // a Slippi room never runs on a YouGame row (the app, or one picked under the launcher)
  }
  if (p.a == Act::DirectProAi) {
    const std::string opp = online::direct_code_for_practice();
    if (opp.empty() || g_code.empty()) {
      g_notice = "Connect to a friend in Direct first";
      g_notice_until = now_ms() + 6000;
      return;
    }
    g_direct_ai = {true, p.arg, (uint8_t)(p.text.empty() ? 3 : (uint8_t)p.text[0] & 0x7F), now_ms()};
    event("Add Pro AI: a room with %s and this player's Pro AI", opp.c_str());
    if (!g_active) open_room();
    do_act({Act::AddCode, 0, opp});
    return;
  }
  if (p.a == Act::OpenRoom) {
    if (!g_active && !g_code.empty()) open_room();
    return;
  }
  if (p.a == Act::LeaveRoom) {
    leave_room();
    return;
  }
  if (p.a == Act::AddCode) {
    // Adding a friend: a player not in a room opens one. Only the host searches; a member's room
    // grows through the host (friends enter the host's code).
    if (g_code.empty() || p.text.empty() || p.text == g_code || g_test.on) return;
    if (!g_active) open_room();
    if (!g_hosting) { event("only the host adds friends"); return; }
    for (const Link& l : g_links) if (l.code == p.text) return;
    for (const Member& m : g_room.members) if (m.code == p.text) return;
    if (g_room.members.size() >= (size_t)room_limit()) {
      // Still searched for, so that friend's game is told why it was not let in (the hello decides).
      event("adding %s to a full room (%d players): they will be told", p.text.c_str(), room_limit());
      say_room_full(false);
    }
    Link l;
    l.code = p.text;
    g_links.push_back(std::move(l));
    event("adding %s", p.text.c_str());
    return;
  }
  if (!g_active) return;
  if (g_hosting) {
    if (apply_action(g_self, p.a, p.arg, p.text.empty() ? 0 : (uint8_t)p.text[0],
                     p.text.size() >= 2 ? (uint8_t)p.text[1] : kBotLevelMax) && p.a != Act::SetCharacter)
      event("action %d by the host", (int)p.a);
    return;
  }
  std::vector<uint8_t> m = {kAction, (uint8_t)p.a, p.arg};
  if (p.a == Act::SetCharacter || p.a == Act::AddBot || p.a == Act::CouchPick) m.push_back(p.text.empty() ? 0 : (uint8_t)p.text[0]);
  if (p.a == Act::AddBot && p.text.size() >= 2) m.push_back((uint8_t)p.text[1]);   // the level (older hosts read 4 bytes)
  send_to_host(m);
}

// ---- links: keep them up, read them ----
void service_links() {
  const uint64_t now = now_ms();
  // A link a full room refused (either side) has said why: dropped, so no search for it goes on.
  const auto refused_done = [now](const Link& l) { return l.refused_at && now - l.refused_at > 3000; };
  for (Link& l : g_links) if (refused_done(l)) { drop_later(l.np); drop_later(l.mm); }
  g_links.erase(std::remove_if(g_links.begin(), g_links.end(), refused_done), g_links.end());
  for (Link& l : g_links) {
    if (l.refused_at) continue;   // said no, or left on purpose: only waiting to be dropped (never searched again)
    if (!l.np && l.test_peer >= 0) {
      if (now < l.retry_at) continue;
      l.np = test_link(l.test_peer);
      l.was_ready = false;
      l.hello_sent = false;
      l.retry_at = now + kRetryMs;
      continue;
    }
    if (!l.np) {
      // A real room: search for the friend as Slippi Direct does; they enter this player's code too.
      if (!l.mm) {
        if (now < l.retry_at) continue;
        l.mm = online::arena_matchmaking();
        if (!l.mm) { l.retry_at = now + 5000; continue; }
        Matchmaking::MatchSearchSettings search;
        search.mode = Matchmaking::DIRECT;
        search.connect_code = utf8_to_shiftjis(l.code);
        l.mm->SetLocalPort((uint16_t)(51000 + (now * 7919 + 101 * (uint64_t)(&l - g_links.data())) % 9000));   // links of one tick differ
        l.mm->FindMatch(search);
        event("looking for %s", l.code.c_str());
        continue;
      }
      const auto state = l.mm->GetMatchmakeState();
      if (state == Matchmaking::CONNECTION_SUCCESS) {
        l.np = l.mm->GetNetplayClient();
        drop_later(l.mm);
        l.was_ready = false;
        l.hello_sent = false;
      } else if (state == Matchmaking::ERROR_ENCOUNTERED) {
        event("search for %s: %s", l.code.c_str(), l.mm->GetErrorMessage().c_str());
        drop_later(l.mm);
        l.retry_at = now + 3000;
      }
      continue;
    }
    const auto st = l.np->GetSlippiConnectStatus();
    if (st == NetplayClient::ConnectStatus::FAILED || st == NetplayClient::ConnectStatus::DISCONNECTED) {
      if (l.was_ready) {
        event("link to %s lost", g_hosting ? "a member" : "the host");
        if (g_hosting) member_gone(l.id);
        else { g_room = Room{}; g_self = kNone; }
        if (!g_hosting && !g_test.on) {
          // A real room whose host has gone is over for this member (friends can start a new one).
          drop_later(l.np);
          g_closed_reason = "the room's host left: the room is closed here";
          return;
        }
      }
      l.id = g_hosting ? kNone : l.id;
      drop_later(l.np);
      l.retry_at = now + kRetryMs;
      continue;
    }
    if (!l.np->ArenaReady()) continue;
    if (!l.was_ready) {
      l.was_ready = true;
      l.ready_at = now;
      event("link to %s up", g_hosting ? "a member" : "the host");
    }
    // Up, but the hello never got its answer (the other side was reconnecting when this one came
    // up): reopen it rather than wait for the connection to time out.
    const bool unanswered = g_hosting ? l.id == kNone : g_self == kNone;
    if (unanswered && now - l.ready_at > 6000) {
      event("link to %s up with no answer: reopening", g_hosting ? "a member" : "the host");
      drop_later(l.np);
      l.was_ready = false;
      l.retry_at = now + kRetryMs;
      continue;
    }
    if (!l.hello_sent && (!g_hosting || !g_test.on)) {
      std::vector<uint8_t> h = {kHello};
      put_str(h, g_code);
      put_str(h, g_name);
      h.push_back(g_hosting ? 1 : 0);
      h.push_back((uint8_t)g_room.members.size());
      h.push_back(kWireVersion);   // this build reads free-for-all rooms (builds before it stop at the count)
      l.hello_sent = send(l, h);
    }
    std::vector<uint8_t> m;
    for (int n = 0; n < 4000 && !g_yield_to && l.np->PopArena(m); ++n) {
      if (g_hosting) host_message(l, m);
      else member_message(m);
    }
    if (g_yield_to) break;
  }
  if (g_yield_to) {
    Link* keep = (Link*)g_yield_to;
    g_yield_to = nullptr;
    event("joining %s's room", keep->code.c_str());
    Link kept = std::move(*keep);
    for (Link& l : g_links) { drop_later(l.np); drop_later(l.mm); }
    g_links.clear();
    kept.hello_sent = false;
    kept.id = kNone;
    g_links.push_back(std::move(kept));
    g_hosting = false;
    g_room = Room{};
    g_self = kNone;
  }
}

// Under YouGame: the arena's room in place of the links. The host keeps a link per member's
// connection (made at its first message); a member keeps one to the host's.
void service_yg_links() {
  namespace ar = yougame::arena_room;
  const uint64_t now = now_ms();
  std::string why;
  const int st = ar::state(&why);
  if (st == 1) { g_status = g_hosting ? "Opening the room" : "Joining the room"; return; }
  if (st != 2) {
    room_over_here(("the arena's room is closed: " + (why.empty() ? std::string("left") : why)).c_str(), true);
    g_notice = why.empty() ? std::string("The room closed") : why;
    g_notice_until = now + 8000;
    return;
  }
  if (g_yg_invite && g_hosting) {
    g_yg_invite = false;
    g_yg_invite_seen = 0;   // this invite's answer shows even when it is the same as the last one's (a second failure)
    ar::invite();
  }
  const int invite = ar::invite_state(&why);
  if (invite != g_yg_invite_seen) {
    g_yg_invite_seen = invite;
    if (invite == -1) { g_notice = why.empty() ? std::string("Could not invite") : why; g_notice_until = now + 8000; }
    else if (invite == 2) { g_notice = "Invite sent"; g_notice_until = now + 4000; }
  }
  const std::string me = ar::me(), host = ar::host();
  if (me.empty() || (host.empty() && !g_lobby)) return;   // the room's welcome is on its way
  if (!g_lobby && !g_hosting && host == me && !g_yg_seen_host && !g_ygc.rejoin.empty()) {
    // By code, first into a friend's room: their game has not opened it yet. Out again, and in once more in 3 s
    // (yg_by_code_tick), so the room is theirs when they come.
    room_over_here("the friend's arena is not open yet: trying again", false);
    g_ygc.rejoin_at = now + 3000;
    g_status = "Waiting for " + g_ygc.rejoin_code;
    return;
  }
  const std::vector<ar::Seat> seats = ar::roster();
  const auto seat_of = [&seats](const std::string& conn) -> const ar::Seat* {
    for (const ar::Seat& s : seats) if (s.conn == conn) return &s;
    return nullptr;
  };
  if (g_hosting) {
    // Members who left the room: gone from the arena too.
    for (Link& l : g_links)
      if (!seat_of(l.yg)) { if (l.id != kNone) member_gone(l.id); l.id = kNone; }
    g_links.erase(std::remove_if(g_links.begin(), g_links.end(), [&](const Link& l) { return !seat_of(l.yg); }), g_links.end());
  } else if (g_lobby) {
    lobby_member_links(seats, me);   // the host, found by a hello to everyone; a lobby nobody holds taken over
    if (!g_active) return;
  } else {
    if (!seat_of(host)) {
      if (g_yg_seen_host) g_closed_reason = "the room's host left: the room is closed here";
      return;
    }
    g_yg_seen_host = true;
    if (g_links.empty()) {
      Link l;
      l.yg = host;
      l.was_ready = true;
      g_links.push_back(std::move(l));
      event("in the arena's room: saying hello to the host");
    }
    Link& l = g_links[0];
    if (g_self == kNone && (!l.hello_sent || now - l.ready_at > 6000)) {   // asked again until the host answers
      l.hello_sent = send(l, hello_bytes());
      l.ready_at = now;
    }
  }
  if (g_lobby && g_hosting && now - g_hostmsg_at > 4000) {   // whoever arrives finds who holds the lobby
    g_hostmsg_at = now;
    std::vector<uint8_t> hh = {kHostHere, (uint8_t)std::min(people(g_room), 255)};
    put_str(hh, g_code);
    ar::send("", hh);
  }
  std::string from;
  std::vector<uint8_t> m;
  for (int n = 0; n < 4000 && ar::pop(&from, &m); ++n) {
    if (!g_hosting) {
      if (m.empty() || from == me) continue;
      if (g_lobby) lobby_member_message(from, m, seats);
      else if (from == host) member_message(m);
      if (!g_active) return;
      continue;
    }
    const ar::Seat* seat = seat_of(from);
    if (!seat || from == me || m.empty()) continue;
    if (g_lobby && lobby_host_message(from, m, seats)) {
      if (!g_hosting || !g_active) return;
      continue;
    }
    Link* l = nullptr;
    for (Link& k : g_links) if (k.yg == from) l = &k;
    if (!l) {
      Link k;
      k.yg = from;
      k.was_ready = true;
      g_links.push_back(std::move(k));
      l = &g_links.back();
    }
    if (m[0] == kHello) {
      // A member is the room's seat it says it is, and only joins (never hosts: one host per arena).
      size_t at = 1;
      std::string code;
      if (!get_str(m, at, code) || code != seat->id) { event("a hello from another player's seat: ignored"); continue; }
      std::string name;
      get_str(m, at, name);
      if (at < m.size()) m[at] = 0;
    }
    host_message(*l, m);
    g_yield_to = nullptr;
  }
}

void send_pings() {
  if (!g_hosting || now_ms() < g_next_pings_ms) return;
  g_next_pings_ms = now_ms() + 1000;
  g_ping.fill(-1);
  if (g_self < kMaxMembers) g_ping[g_self] = 0;
  std::vector<uint8_t> m = {kPings, 0};
  for (Link& l : g_links) {
    if (l.id >= kMaxMembers || !l.np) continue;
    const int ms = l.np->PreMatchPingMs();
    g_ping[l.id] = ms > 0 ? ms : -1;
  }
  for (int id = 0; id < kMaxMembers; ++id) {
    if (!find(g_room, (uint8_t)id)) continue;
    m.push_back((uint8_t)id);
    m.push_back((uint8_t)((uint16_t)g_ping[id] >> 8));
    m.push_back((uint8_t)g_ping[id]);
  }
  m[1] = (uint8_t)((m.size() - 2) / 3);
  for (Link& l : g_links) if (l.id != kNone) send(l, m);
}

// ---- the match: start the right Direct search between games ----
const Member* opponent() {
  const int slot = my_slot();
  if (slot < 0 || g_room.kind != Ring::Singles) return nullptr;
  const Member* o = find(g_room, g_room.ring[slot ^ 1]);
  return o ? find(g_room, machine_of(g_room, o->id)) : nullptr;   // a couch player is found by their owner's PC
}

// What this member's game should be searching for between games: the opponent's code (singles), or
// the room's Teams code with everyone in the ring (doubles). False when it should not play.
struct Target { int mode = 0; std::string code, label; uint8_t team = 0; bool ffa = false; std::vector<uint8_t> others; };
bool target(Target& t) {
  const int slot = my_slot();
  if (slot < 0) return false;
  if (teams(g_room)) {
    // Teams (owner 11-28): everyone in the ring searches Teams with the host's code, and each player's team colour
    // on the select makes the teams (the room's setup, make_plan; the match refuses uneven ones).
    const Member* host = find(g_room, owner(g_room));
    if (!host || !ring_ready(g_room)) return false;
    t.mode = Matchmaking::TEAMS;
    t.code = host->code;
    t.label = "teams";
    t.team = (uint8_t)team_of_slot(g_room, slot);
    for (int s = 0; s < kRingMax; ++s)
      if (g_room.ring[s] != kNone && machine_of(g_room, g_room.ring[s]) != g_self) t.others.push_back(g_room.ring[s]);
    return true;
  }
  if (ffa(g_room)) {
    // Free-for-all: everyone in the ring searches Teams with the host's code (the match is made with
    // teams off, see slippi_online arena_ffa); three or four fighters.
    const Member* host = find(g_room, owner(g_room));
    if (!host || !ring_ready(g_room)) return false;
    t.mode = Matchmaking::TEAMS;
    t.code = host->code;
    t.label = "free-for-all";
    t.team = 0;
    t.ffa = true;
    for (int s = 0; s < kRingMax; ++s)
      if (g_room.ring[s] != kNone && machine_of(g_room, g_room.ring[s]) != g_self) t.others.push_back(g_room.ring[s]);
    return fighters(g_room) >= kFfaMin && !t.others.empty();
  }
  if (!doubles(g_room)) {
    const Member* opp = opponent();
    if (!opp) return false;
    t.mode = Matchmaking::DIRECT;
    t.code = opp->code;
    t.label = opp->name;
    t.others = {opp->id};
    return true;
  }
  // Doubles: the four search Teams with the host's code; teams by ring slot (1-2 red, 3-4 blue).
  const Member* host = find(g_room, owner(g_room));
  if (!host) return false;
  t.mode = Matchmaking::TEAMS;
  t.code = host->code;
  t.label = "doubles";
  t.team = (uint8_t)(slot / 2);
  for (int s = 0; s < 4; ++s)
    if (g_room.ring[s] != kNone && machine_of(g_room, g_room.ring[s]) != g_self) t.others.push_back(g_room.ring[s]);
  return fighters(g_room) == 4 && !t.others.empty();
}

// A Slippi free-for-all of three. Slippi's server makes a Teams match only of four, so three fighters
// make the match themselves: each pair finds each other by a Direct search (as the room's links do),
// every one of this fighter's searches on one port of its own, so the pair's address and port are the
// ones the match will use; the match is then made from those addresses (Matchmaking::local_peer, the
// way the local test harness peers games), over the host's code, with the free-for-all rules. Pairs go
// in one order on every PC ((0,1), (0,2), (1,2) by ring slot), so a fighter busy with one pair is
// searched for by the next until it gets there. Only on Slippi (YouGame's room carries any count).
// ---- Pro AI seats: the setup a ring with Pro AIs plays ----
// A ring with a Pro AI plays a setup frozen from the room (yougame_lobby_setup.h, as the Friends lobby does):
// each person in ring order with their Pro AI on the next port (its model runs on its owner's machine and
// goes out as that machine's partner pad, shim/mu_online.c), teams from the ring, the stage and seed from the
// room. Every machine builds the same one; a machine that builds another refuses the match (setup hash).
std::array<uint8_t, kRingMax> g_plan_member{{kNone, kNone, kNone, kNone, kNone, kNone}};      // this search's port -> member
std::array<uint8_t, kRingMax> g_my_plan_member{{kNone, kNone, kNone, kNone, kNone, kNone}};   // the game being played's
bool g_plan_on = false, g_my_plan = false;
std::string g_plan_key;                  // the room state the setup was built from (games, kind, ring, Pro AI characters)
std::vector<int> g_plan_machine_ports;   // the machines' ports, ascending (people)

bool is_person(uint8_t id) { const Member* m = find(g_room, id); return m && !is_bot(*m); }
bool ring_has_bots() {
  for (int s = 0; s < ring_size(g_room); ++s)
    if (const Member* m = find(g_room, g_room.ring[s])) if (is_bot(*m)) return true;
  return false;
}
// The ring plays the room's own setup (make_plan): with Pro AIs or couch players in it (a machine's second port),
// in Teams (the colours make the teams) and with five or six fighters (every port's member must be known).
bool ring_needs_plan() { return ring_has_bots() || teams(g_room) || fighters(g_room) > kRingMaxLegacy; }
// The first machine in the ring (sends the game to the room; slot 0 may hold a Pro AI or a couch player).
uint8_t first_person() {
  for (int s = 0; s < ring_size(g_room); ++s) {
    if (g_room.ring[s] == kNone) continue;
    const uint8_t mach = machine_of(g_room, g_room.ring[s]);
    if (is_person(mach)) return mach;
  }
  return kNone;
}
std::shared_ptr<yougame::lobby::Plan> make_plan(std::string* why) {
  namespace lb = yougame::lobby;
  // Each machine in ring order: its own port (the person, or their couch player while they sit out), then its
  // partner on the next port (their couch player or Pro AI, when in the ring too).
  std::vector<uint8_t> order;
  for (int s = 0; s < ring_size(g_room); ++s) {
    const Member* f = find(g_room, g_room.ring[s]);
    if (!f || is_ai(*f)) continue;
    if (is_couch(*f) && ring_slot(g_room, f->bot_of) >= 0) continue;   // after their owner
    order.push_back(f->id);
    if (is_couch(*f)) continue;
    const uint8_t partner = partner_of(g_room, f->id);
    if (partner != kNone && ring_slot(g_room, partner) >= 0 && !is_cpu_bot(*find(g_room, partner))) order.push_back(partner);
  }
  for (int s = 0; s < ring_size(g_room); ++s) {
    const Member* c = find(g_room, g_room.ring[s]);
    if (c && is_cpu_bot(*c)) order.push_back(c->id);
  }
  bool cpu_20xx = false;
  const Member* host = find(g_room, owner(g_room));
  if (!host || order.size() < 2 || order.size() > (size_t)kRingMax) { if (why) *why = "not enough fighters"; return nullptr; }
  lb::Setup st;
  const std::string base = host->code + ":" + std::to_string(g_room.games);
  uint32_t seed = 2166136261u;
  for (char c : base) { seed ^= (uint8_t)c; seed *= 16777619u; }
  st.seed = seed;
  st.match_id = "arena:" + base;
  st.rules = lb::doubles_rules();
  st.rules.teams = doubles(g_room) || teams(g_room);
  st.rules.friendly_fire = doubles(g_room) || teams(g_room);
  st.stage = stage_pool::agreed_stage(seed, true);
  nlohmann::json ports = nlohmann::json::array();
  g_plan_member.fill(kNone);
  g_plan_machine_ports.clear();
  for (size_t i = 0; i < order.size(); ++i) {
    const Member* m = find(g_room, order[i]);
    lb::SetupSeat x;
    x.seat = x.port = (int)i;
    x.kind = lb::Kind::Human;
    x.pick.color = 0;
    x.pick.team = st.rules.teams ? team_of_slot(g_room, ring_slot(g_room, m->id)) : 0;
    x.name = m->name;
    if (is_cpu_bot(*m)) {
      // A 20XX CPU: a CPU port at its level on every machine (the 20XX AI on for the match).
      x.kind = lb::Kind::Cpu;
      x.id = "cpu:" + std::to_string(i);
      x.level = m->level;
      x.pick.ch = m->character < 26 ? m->character : 2;
      cpu_20xx = true;
      ports.push_back({{"id", x.id}, {"cpu", "20xx"}, {"level", x.level}, {"ch", x.pick.ch}, {"team", x.pick.team}});
    } else if (is_couch(*m)) {
      // A couch player: a person on their owner's PC, by the controller they hold there (CMD_PROAI_SEAT), on the
      // owner's next port, or on the PC's only port while the owner sits out. Their pick is the room's (they have
      // no door of their own on the online select).
      const Member* o = find(g_room, m->bot_of);
      const bool partner = ring_slot(g_room, o->id) >= 0;
      x.id = "couch:" + o->code;
      x.connection_id = o->code;
      x.local_index = partner ? 1 : 0;
      x.pick.ch = m->character < 26 ? m->character : 2;
      x.pick.color = m->costume;
      ports.push_back({{"id", x.id}, {"couch", partner ? 1 : 0}, {"ch", x.pick.ch}, {"color", x.pick.color}, {"team", x.pick.team}});
      if (!partner) g_plan_machine_ports.push_back((int)i);
    } else if (is_bot(*m)) {
      const Member* o = find(g_room, m->bot_of);
      x.id = "proai:" + o->code;
      x.connection_id = o->code;
      x.local_index = 1;
      x.pro = m->pro;
      x.level = m->level;   // its reaction on its owner's machine (CMD_PROAI_SEAT)
      x.pick.ch = m->character < 26 ? m->character : 2;   // Fox when none was picked
      ports.push_back({{"id", x.id}, {"pro", x.pro}, {"ch", x.pick.ch}, {"team", x.pick.team}});
    } else {
      x.id = m->code;
      x.connection_id = m->code;
      x.pick.ch = 2;   // a person's own pick from the select stands (Plan::code_match)
      ports.push_back({{"id", x.id}, {"team", x.pick.team}});
      g_plan_machine_ports.push_back((int)i);
    }
    g_plan_member[i] = m->id;
    st.seats.push_back(x);
  }
  st.frozen = {{"match", st.match_id}, {"seed", seed}, {"stage", st.stage}, {"teams", st.rules.teams}, {"ports", ports}};
  if (cpu_20xx) st.frozen["cpu20xx"] = true;
  auto plan = std::make_shared<lb::Plan>(lb::plan(st, g_code));
  if (!plan->ok) {
    if (why) {
      *why = plan->why + " (this player " + g_code + "; seats";
      for (const auto& x : st.seats) *why += " " + x.id;
      *why += ")";
    }
    return nullptr;
  }
  plan->code_match = true;
  plan->cpu_20xx = cpu_20xx;
  plan->colour_teams = teams(g_room);
  return plan;
}
void clear_plan() {
  if (!g_plan_on) return;
  yougame::set_code_match_plan(nullptr);
  g_plan_on = false;
  g_plan_member.fill(kNone);
  g_plan_machine_ports.clear();
}

struct Mesh {
  bool on = false;
  std::string key;                 // the ring and game it is for
  uint16_t port = 0;
  size_t step = 0;                 // the pair being searched
  std::vector<std::pair<uint8_t, std::string>> pairs;   // the other fighter of each of this one's pairs
  std::map<uint8_t, std::string> found;                 // member -> "ip:port" the pair search named
  std::unique_ptr<Matchmaking> mm;
  std::shared_ptr<std::atomic<bool>> closing;   // the last pair's socket and search being destroyed (set when gone)
  uint64_t retry_at = 0, wait_until = 0;
  bool ready_sent = false;         // told the host every pair met (kMeshReady)
  bool go = false;                 // the host said everyone is ready (kMeshGo)
} g_mesh;
// Tests: MELEE_TEST_ARENA_MESH=1 sends a real Slippi room's pair through the same pairing too, so the
// mesh's steps (a Direct pair on one port, the address it names, the port let go, the ready and go
// through the host, the match peered from that address) are proven through Slippi's own server with
// two accounts.
bool test_mesh() {
  static const bool on = [] { const char* v = host::test_env::getenv("MELEE_TEST_ARENA_MESH"); return v && *v == '1'; }();
  return on;
}
bool g_mesh_peer = false;   // Matchmaking::local_peer is the mesh's (cleared when its match is over)
// The host's roll of fighters ready for the free-for-all of three (kMeshReady), for this game.
std::set<uint8_t> g_mesh_ready;
uint32_t g_mesh_ready_games = 0xFFFFFFFFu;

// The host: every fighter's pairs met and ports are free: everyone starts the match at once (a fighter
// that started first connected to a pair's socket still closing and lost its peers).
void mesh_check_go() {
  if (!g_hosting || !(ffa(g_room) || test_mesh() || ring_has_bots()) || g_mesh_ready_games != g_room.games) return;
  for (int s = 0; s < kRingMax; ++s)
    if (is_person(g_room.ring[s]) && !g_mesh_ready.count(g_room.ring[s])) return;
  std::vector<uint8_t> m = {kMeshGo};
  put32(m, g_room.games);
  for (Link& l : g_links) if (l.id != kNone && ring_slot(g_room, l.id) >= 0) send(l, m);
  if (ring_slot(g_room, g_self) >= 0) g_mesh.go = true;   // (Pro AIs have no link: nothing to send them)
  event("free-for-all of three: every fighter is ready, go (game %u)", g_room.games);
  g_mesh_ready.clear();
  g_mesh_ready_games = 0xFFFFFFFFu;
}
void mesh_go(uint32_t games) {
  if (games != g_room.games || !g_mesh.on) return;
  g_mesh.go = true;
  event("free-for-all of three: go");
}
void mesh_note_ready(uint8_t id, uint32_t games) {
  if (games != g_room.games || ring_slot(g_room, id) < 0) return;
  if (g_mesh_ready_games != games) { g_mesh_ready.clear(); g_mesh_ready_games = games; }
  g_mesh_ready.insert(id);
  mesh_check_go();
}

void mesh_reset() {
  drop_later(g_mesh.mm);
  g_mesh = Mesh{};
}
// The mesh's port is free again (the last pair's socket, closed off this thread, has let go of it).
bool port_free(uint16_t port) {
  const SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
  if (s == INVALID_SOCKET) return true;
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  const bool ok = bind(s, (sockaddr*)&a, sizeof a) == 0;
  closesocket(s);
  return ok;
}
void mesh_clear_peer() {
  if (!g_mesh_peer) return;
  Matchmaking::local_peer = Matchmaking::LocalPeer{};
  g_mesh_peer = false;
  event("free-for-all of three: the match's peering is cleared");
}

// One step of the mesh for `t` (a free-for-all of three on Slippi); the room's next match once every
// pair has met. Called between games from the online character select, about three times a second.
void mesh_tick(const Target& t, const std::string& key) {
  const uint64_t now = now_ms();
  const int slot = ring_slot(g_room, g_self);
  if (!g_mesh.on || g_mesh.key != key) {
    mesh_reset();
    mesh_clear_peer();
    g_mesh.on = true;
    g_mesh.key = key;
    uint32_t h = 2166136261u;
    for (char c : g_code) { h ^= (uint8_t)c; h *= 16777619u; }
    h ^= g_room.games * 7919u;
    g_mesh.port = (uint16_t)(52000 + h % 5000);
    for (int a = 0; a < kRingMax; ++a)
      for (int b = a + 1; b < kRingMax; ++b) {
        if (g_room.ring[a] == kNone || g_room.ring[b] == kNone) continue;
        const uint8_t other = g_room.ring[a] == g_self ? g_room.ring[b] : g_room.ring[b] == g_self ? g_room.ring[a] : kNone;
        if (other == kNone) continue;
        const Member* m = find(g_room, other);
        if (m && !is_bot(*m)) g_mesh.pairs.push_back({other, m->code});   // a Pro AI has no machine to pair with
      }
    event("free-for-all of three: pairing up by code on port %u (%zu pairs)", g_mesh.port, g_mesh.pairs.size());
  }
  if (now < g_mesh.wait_until) return;
  if (g_mesh.closing) {
    // The last pair's socket and search are being destroyed off this thread: the port is theirs until
    // they are gone (ENet's sockets share a port, and a lingering one takes the new one's packets).
    if (!g_mesh.closing->load()) {
      if (now > g_mesh.wait_until + 30000) { event("free-for-all of three: a pair's socket never closed, starting over"); mesh_reset(); }
      return;
    }
    g_mesh.closing.reset();
    ++g_mesh.step;
    g_mesh.wait_until = now + 200;
    return;
  }
  if (g_mesh.step < g_mesh.pairs.size()) {
    const auto& [id, code] = g_mesh.pairs[g_mesh.step];
    const Member* m = find(g_room, id);
    const std::string name = m ? m->name : code;
    if (!g_mesh.mm) {
      if (now < g_mesh.retry_at) return;
      if (!port_free(g_mesh.port)) {   // something else still holds the port (the last game's connection closing)
        if (now > g_mesh.wait_until + 60000) { event("free-for-all of three: port %u still busy, starting over", g_mesh.port); mesh_reset(); }
        return;
      }
      g_mesh.mm = online::arena_matchmaking();
      if (!g_mesh.mm) { g_mesh.retry_at = now + 3000; return; }
      Matchmaking::MatchSearchSettings search;
      search.mode = Matchmaking::DIRECT;
      search.connect_code = utf8_to_shiftjis(code);
      g_mesh.mm->SetLocalPort(g_mesh.port);
      g_mesh.mm->FindMatch(search);
      event("free-for-all of three: pairing with %s", code.c_str());
      g_status = "Pairing with " + name;
      return;
    }
    const auto state = g_mesh.mm->GetMatchmakeState();
    if (state == Matchmaking::CONNECTION_SUCCESS) {
      const std::vector<std::string> addrs = g_mesh.mm->RemoteAddresses();
      // The pair met: its connection is abandoned at once (no goodbye to wait for), and the connection
      // and the search are destroyed off this thread; the next step waits for that (closing).
      std::unique_ptr<NetplayClient> np = g_mesh.mm->GetNetplayClient();
      if (np) np->Abandon();
      auto flag = std::make_shared<std::atomic<bool>>(false);
      std::thread([np = std::move(np), mm = std::move(g_mesh.mm), flag]() mutable { np.reset(); mm.reset(); flag->store(true); }).detach();
      g_mesh.mm.reset();
      if (addrs.empty()) {
        event("free-for-all of three: the pair with %s named no address: again", code.c_str());
        g_mesh.retry_at = now + 2000;
        g_mesh.wait_until = now;
        // The pair is tried again: closing must pass first, then the step stays where it is.
        g_mesh.closing = flag;
        --g_mesh.step;   // closing advances it back to this pair
        return;
      }
      g_mesh.found[id] = addrs[0];
      event("free-for-all of three: paired with %s at %s", code.c_str(), addrs[0].c_str());
      g_mesh.closing = flag;
      g_mesh.wait_until = now;
      return;
    }
    if (state == Matchmaking::ERROR_ENCOUNTERED) {
      event("free-for-all of three: the search for %s failed: %s", code.c_str(), g_mesh.mm->GetErrorMessage().c_str());
      drop_later(g_mesh.mm);
      g_mesh.retry_at = now + 3000;
      g_status = "Could not reach " + name + ", trying again";
    }
    return;
  }
  // Every pair met: the match, peered from the addresses the pairs named, in ring order, once the last
  // pair's socket has let go of the port.
  if (!port_free(g_mesh.port)) {
    if (now > g_mesh.wait_until + 60000) { event("free-for-all of three: port %u still busy before the match, starting over", g_mesh.port); mesh_reset(); }
    return;
  }
  if (!g_mesh.ready_sent) {
    g_mesh.ready_sent = true;
    g_mesh.wait_until = now;
    if (g_hosting) mesh_note_ready(g_self, g_room.games);
    else { std::vector<uint8_t> m = {kMeshReady}; put32(m, g_room.games); send_to_host(m); }
    g_status = "Waiting for the others";
    event("free-for-all of three: ready (game %u)", g_room.games);
  }
  if (!g_mesh.go) {
    if (now > g_mesh.wait_until + 30000) { event("free-for-all of three: the others never got ready, starting over"); mesh_reset(); }
    return;
  }
  Matchmaking::LocalPeer lp;
  lp.enabled = true;
  lp.local_index = slot;
  lp.local_port = g_mesh.port;
  if (g_plan_on) {
    // A setup with Pro AIs: the machines by their setup ports (each owner's next port is its Pro AI's).
    lp.local_index = -1;
    for (size_t i = 0; i < g_plan_machine_ports.size(); ++i) {
      const int port = g_plan_machine_ports[i];
      const uint8_t id = g_plan_member[(size_t)port];
      lp.ports.push_back(port);
      if (id == g_self) { lp.local_index = (int)i; continue; }
      const Member* m = find(g_room, id);
      const auto it = g_mesh.found.find(id);
      if (!m || it == g_mesh.found.end()) { mesh_reset(); return; }
      lp.remotes.push_back(it->second);
      lp.names.push_back(m->name);
      lp.codes.push_back(m->code);
    }
    if (lp.local_index < 0) { mesh_reset(); return; }
    event("Pro AI match: index %d of %zu machines on port %u", lp.local_index, lp.ports.size(), lp.local_port);
  } else
  for (int s = 0; s < kRingMax; ++s) {
    if (g_room.ring[s] == kNone || g_room.ring[s] == g_self) continue;
    const Member* m = find(g_room, g_room.ring[s]);
    const auto it = g_mesh.found.find(g_room.ring[s]);
    if (!m || it == g_mesh.found.end()) { mesh_reset(); return; }
    lp.remotes.push_back(it->second);
    lp.names.push_back(m->name);
    lp.codes.push_back(m->code);
  }
  Matchmaking::local_peer = lp;
  g_mesh_peer = true;
  std::string error;
  const bool started = online::arena_start_search(t.mode, t.code, false, g_test.character, 0, 0, t.ffa, &error);
  if (started) {
    event("free-for-all of three: match on port %u with %s%s%s (index %d)", g_mesh.port, lp.remotes[0].c_str(),
          lp.remotes.size() > 1 ? " and " : "", lp.remotes.size() > 1 ? lp.remotes[1].c_str() : "", slot);
    g_status = "Connecting to the free-for-all";
    g_mesh.on = false;   // done; a failed match or the next game starts the pairing over
  } else {
    event("free-for-all of three: could not start the match: %s", error.c_str());
    mesh_clear_peer();
    g_mesh.retry_at = now + 3000;
    g_mesh.on = false;
  }
}

// Tests: MELEE_TEST_ARENA_AUTOLOCK=1 locks a real room's connected pair in at once (test rooms do it
// always), with the character picked on the select, so hidden games play their matches.
// Tests: MELEE_TEST_ARENA_PRESS_START=1 keeps a test room from locking its fighters in: each one locks in
// with Start on the select, as players do (the select presses it, shim/mu_slippi_css.c), so the select's own Start path is covered.
std::string g_test_lock_key;   // the search and game the test lock-in was made for (once per game)
bool test_press_start() {
  static const bool on = [] { const char* v = host::test_env::getenv("MELEE_TEST_ARENA_PRESS_START"); return v && *v == '1'; }();
  return on;
}

bool test_autolock() {
  static const bool on = [] { const char* v = host::test_env::getenv("MELEE_TEST_ARENA_AUTOLOCK"); return v && *v == '1'; }();
  return on;
}
// Tests: MELEE_TEST_ARENA_TEAM=<games>:<colour>[,<games>:<colour>...] locks this player in with that team colour (0 red,
// 1 blue, 2 green) once the room has finished that many games, as the Teams select's team button does; -1 keeps
// the select's own.
int test_team_colour() {
  static const std::string spec = [] { const char* v = host::test_env::getenv("MELEE_TEST_ARENA_TEAM"); return std::string(v ? v : ""); }();
  int colour = -1;
  for (size_t at = 0; at < spec.size();) {
    const size_t end = std::min(spec.find(',', at), spec.size());
    unsigned after = 0;
    int c = -1;
    if (std::sscanf(spec.substr(at, end - at).c_str(), "%u:%d", &after, &c) == 2 && g_room.games >= after) colour = c;
    at = end + 1;
  }
  return colour >= 0 && colour <= 2 ? colour : -1;
}

// One line for each state (owner 11-28: every state says what is happening and what to press).
std::string waiting_line() {
  if (teams(g_room) && !ring_ready(g_room) && fighters(g_room) % 2)
    return "Teams needs 4 or 6 players (" + std::to_string(fighters(g_room)) + " in). The host can pick Free-for-all";
  if (machines_in_ring(g_room) < kMinPeople) return "Waiting for a player on another PC";
  return "Waiting for another player";
}
std::string watching_line() {
  int at = line_place(g_room, g_self);
  const uint8_t couch = couch_of(g_room, g_self);
  const int couch_at = couch != kNone ? line_place(g_room, couch) : -1;
  if (couch_at >= 0 && (at < 0 || couch_at < at)) at = couch_at;
  if (g_room.in_game && fighters(g_room) > kRingMaxLegacy) return "A match of 5 or 6 is on (it can't be watched live yet)";
  if (at == 0) return "You're next: watch this match";
  if (at > 0) return "Watching: " + std::to_string(at) + " ahead of you in line";
  return "Watching";
}

// The lobby's select left for the main menu, the title screen or its demos while in a room (GitHub #143: a member
// backed out by presses meant for the viewer, and the room went on naming them for the next match): after 5 s
// there the room is left, so the others move on. Not while warming up, fighting, or between two selects.
void left_select_tick() {
  static uint64_t since = 0;
  if (!g_active || g_test.on || g_warming || now_ms() < g_open_on_arrival) { since = 0; return; }
  uint32_t major = 0, minor = 0, frame = 0;
  host::current_scene(&major, &minor, &frame);
  const bool away = (major == 0x00 || major == 0x01 || major == 0x18) && !online::in_online_menus() &&
                    !online::arena_match_status().in_match;
  if (!away) { since = 0; return; }
  if (!since) { since = now_ms(); return; }
  if (now_ms() - since < 5000) return;
  since = 0;
  event("the lobby's select was left (scene %02X): leaving the room", (unsigned)major);
  leave_room();
}

void steer_match() {
  // No room, no next match (GitHub #143: after the room closed the host searched for the missing member again and
  // again, into its Slippi rows too).
  if (!g_active) return;
  if (g_self == kNone || g_room.in_game || g_wait_room || now_ms() < g_next_match_ms) return;
  if (people(g_room) < 2 && !g_test.on) {
    // Alone in the room (bots count for nothing: a person and their own bots have no second machine to
    // play, and the select sat waiting on "not enough fighters" after the friend dropped, player report
    // 11-26): nothing to steer, and the player's own Direct searches are their own.
    if (g_plan_on) { clear_plan(); event("no other person in the room: waiting for friends (bots stay in)"); }
    g_status = g_lobby && !my_yg_code().empty() ? "Waiting for friends: they type your code " + my_yg_code() : std::string("Waiting for friends to join");
    return;
  }
  const online::ArenaMatchStatus st = online::arena_match_status();
  if (st.in_match) return;
  // The search's own state: a pair that has just connected is not an "active session" yet.
  const bool searching = st.state >= (int)Matchmaking::INITIALIZING && st.state <= (int)Matchmaking::CONNECTION_SUCCESS;
  const bool ours = st.mode == Matchmaking::DIRECT || st.mode == Matchmaking::TEAMS;
  if (g_mesh_peer && !st.active && !searching) mesh_clear_peer();   // the mesh's match is over
  Target t;
  const bool have_target = target(t);
  if (have_target && ring_needs_plan()) {   // Slippi (Direct pairings) and YouGame (the arena's room) alike
    // A ring with Pro AIs or couch players, Teams or five and six plays the room's frozen setup (the setup decides
    // the ports, and teams and stage outside Teams). Rebuilt for every game (a rematch on the same connection too:
    // a new seed and stage), and whenever the ring or a Pro AI's or couch player's character changes. Teams keeps
    // its Teams select: there the team colours make the teams.
    if (!teams(g_room)) t.mode = Matchmaking::DIRECT;
    t.ffa = false;
    std::string key = std::to_string(g_room.games) + "/" + std::to_string((int)g_room.kind);
    for (int s = 0; s < kRingMax; ++s) {
      key += "/" + std::to_string(g_room.ring[s]);
      if (const Member* m = find(g_room, g_room.ring[s]))
        if (is_bot(*m)) key += ":" + std::to_string(m->character) + "." + std::to_string(m->costume);
    }
    if (!g_plan_on || key != g_plan_key) {
      std::string why;
      auto plan = make_plan(&why);
      if (!plan) {
        clear_plan();
        static std::string logged;
        if (why != logged) { logged = why; event("Pro AI setup refused: %.300s", why.c_str()); }
        g_status = "Pro AI match: " + why;
        g_next_match_ms = now_ms() + 2000;
        return;
      }
      yougame::set_code_match_plan(plan);
      event("Pro AI setup %s: %d ports, %d machines, stage %d, teams %d", plan->match_id.c_str(), plan->ports, plan->machines,
            plan->stage, plan->rules.teams ? 1 : 0);
      g_plan_on = true;
      g_plan_key = key;
    }
  } else if (have_target) {
    clear_plan();   // no Pro AI in this ring: a plain match
  }
  if (!have_target) {
    clear_plan();   // out of the ring: no setup of this room's for the player's next match
    if (g_mesh.on) mesh_reset();
    // Out of the ring: the next pair this member plays is a new one, even against the same opponent
    // as before. Kept, a member who sat out and came back against their last opponent took it for a
    // rematch on their side only, and kept the winner and loser of a game long gone (or none at all,
    // after a Start pressed while watching): their Start then did nothing on the select.
    g_pair_code.clear();
    g_status = my_slot() >= 0 ? waiting_line() : watching_line();
    if (searching && ours && online::in_online_menus()) {
      event("out of the ring: leaving the match with %s", st.code.c_str());
      online::native_cleanup_match();
      g_next_match_ms = now_ms() + 1000;
    }
    return;
  }
  if (searching && (st.mode != t.mode || st.code != t.code)) {
    if (!online::in_online_menus()) return;
    event("next match %s: leaving %s", t.code.c_str(), st.code.c_str());
    online::native_cleanup_match();
    g_next_match_ms = now_ms() + 1000;
    return;
  }
  if (st.state == (int)Matchmaking::ERROR_ENCOUNTERED) {
    online::native_cleanup_match();
    g_next_match_ms = now_ms() + 2000;
    g_status = "Could not reach " + t.label + ", trying again";
    return;
  }
  // Tests: a test lock-in happens once per game. Its game clears the pick when it starts, so a second
  // lock-in a moment later (the menus still polled) sent a new pick and seed from inside the game, and
  // fighters still on the select built another stage from it (a desync from frame 1).
  const std::string lock_key = t.code + "/" + std::to_string(g_room.games);
  if (searching) {
    g_status = st.state != (int)Matchmaking::CONNECTION_SUCCESS ? "Connecting to " + t.label + "..."
               : st.local_ready ? "Locked in: waiting for the others to press START"
               : teams(g_room) ? "Pick a fighter and a team colour, then press START. Even teams play"
               : "Pick a fighter, then press START";
    bool may_lock = st.state == (int)Matchmaking::CONNECTION_SUCCESS && !st.local_ready && g_test_lock_key != lock_key;
    {
      // Tests: MELEE_TEST_ARENA_LOCK_DELAY_MS holds the test lock-in back that long after the connection,
      // so a room change can land while both are connected on the select (player report 11-26).
      static const int delay = [] { const char* v = host::test_env::getenv("MELEE_TEST_ARENA_LOCK_DELAY_MS"); return v ? std::atoi(v) : 0; }();
      static std::string connected_key;
      static uint64_t connected_at = 0;
      if (st.state != (int)Matchmaking::CONNECTION_SUCCESS) connected_key.clear();
      else if (connected_key != lock_key) { connected_key = lock_key; connected_at = now_ms(); }
      if (delay > 0 && may_lock && now_ms() - connected_at < (uint64_t)delay) may_lock = false;
    }
    if (g_test.on && !test_press_start() && may_lock && online::arena_lock_in(g_test.character, 0)) {
      g_test_lock_key = lock_key;
      event("locked in for %s", t.code.c_str());
    }
    uint8_t picked = 2, colour = 0;
    if (!g_test.on && test_autolock() && may_lock) {
      online::local_css_selection(&picked, &colour);
      const int team = test_team_colour();
      if (online::arena_lock_in(picked, colour, true, team)) {
        g_test_lock_key = lock_key;
        if (team >= 0) event("locked in for %s (test, team colour %d)", t.code.c_str(), team);
        else event("locked in for %s (test)", t.code.c_str());
      }
    }
    return;
  }
  if (!online::in_online_menus()) { g_status = "Go to Direct to play " + t.label; return; }
  if (g_test.on && viewer_running()) {
    // Test rooms lock in at once. A player picking a character gives their viewer window time to
    // show the end of the game it was playing, so a test member waits for it too (20 s at most).
    if (!g_test_wait_since) g_test_wait_since = now_ms();
    if (now_ms() - g_test_wait_since < 20000) { g_status = "Watching the end of the last game"; return; }
  }
  g_test_wait_since = 0;
  const bool with_bots = ring_has_bots() && !g_yg;
  if (g_test.on) {
    // Test rooms: the players find each other on loopback, in ring-slot order (slot 0 decides).
    auto& lp = Matchmaking::local_peer;
    lp.enabled = true;
    lp.local_index = ring_slot(g_room, g_self);
    lp.ports.clear();
    // A block of ports per game (both sides know the room's game count), so a new pair never reaches
    // the last pair's connection while it is still closing.
    const int block = g_test.base + 300 + 20 * (int)(g_room.games % 10);
    lp.local_port = (uint16_t)(block + g_test.index);
    lp.remotes.clear();
    if (g_plan_on) {
      // The machines by their setup ports (the Pro AIs ride on their owners' machines).
      lp.local_index = -1;
      for (size_t i = 0; i < g_plan_machine_ports.size(); ++i) {
        const int port = g_plan_machine_ports[i];
        const Member* m = find(g_room, g_plan_member[(size_t)port]);
        lp.ports.push_back(port);
        if (!m) continue;
        if (m->id == g_self) { lp.local_index = (int)i; continue; }
        int index = -1;
        std::sscanf(m->code.c_str(), "ARENA#%d", &index);
        lp.remotes.push_back("127.0.0.1:" + std::to_string(block + index));
      }
      host::log("arena: Pro AI test peering: index %d, %zu remotes, ports %zu", lp.local_index, lp.remotes.size(), lp.ports.size());
    } else
    for (int s = 0; s < ring_size(g_room); ++s) {
      const Member* m = find(g_room, g_room.ring[s]);
      if (!m || m->id == g_self) continue;
      int index = -1;
      std::sscanf(m->code.c_str(), "ARENA#%d", &index);
      lp.remotes.push_back("127.0.0.1:" + std::to_string(block + index));
    }
  }
  std::string pairing = t.code;
  for (uint8_t id : t.others) pairing += "/" + std::to_string(id);
  // A new pairing: other opponents than last time, or the same ones with a fighter who came into the
  // ring since this pairing was counted (tenure 0: no game finished there yet). The room is the same on
  // every member's PC, so both sides of a pair count it alike. A rematch of fighters who stayed keeps
  // its winner and loser.
  bool newcomer = false;
  for (int s = 0; s < ring_size(g_room); ++s) newcomer |= g_room.ring[s] != kNone && g_room.tenure[s] == 0;
  if (pairing != g_pair_code || (newcomer && g_room.games != g_pair_games)) {
    online::arena_note_new_pairing();
    g_pair_code = pairing;
    g_pair_games = g_room.games;
  }
  // A Slippi free-for-all of three: no Teams match of three on Slippi's server; the fighters pair up
  // and make the match themselves (Mesh above).
  if (((t.ffa && t.others.size() == 2) || with_bots || (test_mesh() && !t.others.empty())) && !g_yg && !g_test.on) {
    mesh_tick(t, pairing + "/" + std::to_string(g_room.games));
    g_next_match_ms = now_ms() + 300;
    return;
  }
  if (g_mesh.on) mesh_reset();
  std::string error;
  const bool locked = g_test.on && !test_press_start();
  if (t.code.empty()) {   // a seat with nobody's code behind it: never searched for (#143)
    g_next_match_ms = now_ms() + 2000;
    return;
  }
  bool started;
  if (g_yg) {
    // The arena's room carries the game: its fighters are found by their YouGame ids, in ring order.
    // A Pro AI is no seat in the room: it plays on its owner's machine (the setup, make_plan), so only people.
    // A couch player's seat is their owner's PC: one id per machine, in ring order.
    std::vector<std::string> ring_ids;
    for (int s = 0; s < ring_size(g_room); ++s) {
      if (g_room.ring[s] == kNone) continue;
      const Member* m = find(g_room, machine_of(g_room, g_room.ring[s]));
      if (m && !is_bot(*m) && std::find(ring_ids.begin(), ring_ids.end(), m->code) == ring_ids.end()) ring_ids.push_back(m->code);
    }
    started = online::arena_start_yg_search(t.mode, ring_ids, t.code, locked, g_test.character, 0, t.team, t.ffa, &error);
    if (started && locked) g_test_lock_key = lock_key;
  } else {
    started = online::arena_start_search(t.mode, t.code, locked, g_test.character, 0, t.team, t.ffa, &error);
    if (started && locked) g_test_lock_key = lock_key;   // locked in with the search: that is this game's lock-in
  }
  if (started) {
    event("searching for %s (%s)", t.code.c_str(), t.ffa ? "free-for-all" : t.mode == Matchmaking::TEAMS ? "doubles" : "singles");
    g_status = "Connecting to " + t.label;
  } else {
    event("could not search for %s: %s", t.code.c_str(), error.c_str());
    // A pair that ended without its game being cleaned up (the other side left at the very start of
    // a match) still counts as an online session, and no new search can start until it is closed: on
    // the select, outside a match, it is closed here (one PC with a slow member: it searched forever).
    if (st.active && !st.in_match && online::in_online_menus()) {
      event("an ended pair was still open: closing it");
      online::native_cleanup_match();
    }
  }
  g_next_match_ms = now_ms() + 1000;
}

// Test rooms only: the host plays the members' parts from MELEE_ARENA_TEST_PLAN, so hidden runs
// cover asking, answering and the doubles vote end to end. Steps, each once and in order, between
// games once the room has finished at least N games:
//   mode:<N>:winner|turns|ask      ask:<N>:<member>      answer:<N>:yes|winner|no (every fighter)
//   doubles:<N>[:<members>] | ffa:<N>[:<members>] | singles:<N>   (proposed by the host once that many members
//                                  are in, default the kind's own least; every voter says yes)
//   watch:<N>:<member>             (that member steps out of the line to just watch)
//   bot:<N>:<k or code>-<character> (test member k (ARENA#k) or that code adds their Pro AI playing that character)
//   cpu:<N>:<k or code>-<character>[-<level>] (the same member adds a 20XX CPU of that character, level 9 by default)
struct PlanStep { std::string what, arg; uint32_t after = 0; uint8_t member = kNone; bool done = false; };
std::vector<PlanStep> g_plan;
bool g_plan_read = false;

void run_test_plan() {
  static const bool named = std::getenv("MELEE_ARENA_TEST_PLAN") != nullptr;
  if (!g_hosting || !(g_test.on || named)) return;
  if (!g_plan_read) {
    g_plan_read = true;
    const char* env = std::getenv("MELEE_ARENA_TEST_PLAN");
    std::string all = env ? env : "";
    for (size_t at = 0; at < all.size();) {
      const size_t end = std::min(all.find(',', at), all.size());
      const std::string step = all.substr(at, end - at);
      at = end + 1;
      PlanStep p;
      char what[16] = {}, arg[16] = {};
      unsigned after = 0;
      if (std::sscanf(step.c_str(), "%15[a-z]:%u:%15s", what, &after, arg) >= 2) {
        p.what = what; p.after = after; p.arg = arg;
        if (p.what == "ask") p.member = (uint8_t)std::atoi(arg);
        g_plan.push_back(p);
      }
    }
    if (!g_plan.empty()) event("test plan: %zu steps", g_plan.size());
  }
  if (g_room.in_game) return;
  for (PlanStep& p : g_plan) {
    if (p.done) continue;
    if (g_room.games < p.after) return;   // in order: wait for this one
    // A switch waits for the people it needs; a watch step waits for that member.
    const int named = p.arg.empty() ? 0 : std::atoi(p.arg.c_str());
    if ((p.what == "doubles" && (int)g_room.members.size() < std::max(4, named)) ||
        (p.what == "ffa" && (int)g_room.members.size() < std::max(kFfaMin, named))) return;
    if (p.what == "watch" && !find(g_room, (uint8_t)std::atoi(p.arg.c_str()))) return;
    // Tests: MELEE_TEST_ARENA_SWITCH_CONNECTED=1 holds a switch until the next game's connection is up and
    // nobody has locked in yet (the room changes under a connected select, as a person's vote can).
    static const bool switch_connected = [] { const char* v = host::test_env::getenv("MELEE_TEST_ARENA_SWITCH_CONNECTED"); return v && *v == '1'; }();
    if (switch_connected && (p.what == "doubles" || p.what == "ffa" || p.what == "singles")) {
      const online::ArenaMatchStatus ms = online::arena_match_status();
      if (ms.state != (int)Matchmaking::CONNECTION_SUCCESS || ms.in_match || ms.local_ready) return;
    }
    uint8_t bot_owner = kNone;
    if (p.what == "bot" || p.what == "cpu") {
      // ARENA#k in a test room, or a real member's code (bot:0:HERO#162-2 in a real room's plan).
      const size_t dash_at = p.arg.find('-');
      const std::string who = dash_at == std::string::npos ? p.arg : p.arg.substr(0, dash_at);
      const std::string code = who.find('#') != std::string::npos ? who : "ARENA#" + std::to_string(std::atoi(who.c_str()));
      for (const Member& m : g_room.members) if (m.code == code) bot_owner = m.id;
      // host / guest: this game's player, or the first other person (a YouGame room's members carry player ids).
      if (who == "host") bot_owner = g_self;
      if (who == "guest")
        for (const Member& m : g_room.members)
          if (m.id != g_self && m.bot_of == kNone) { bot_owner = m.id; break; }
      if (bot_owner == kNone) return;   // that member is not in yet
    }
    bool ok = false;
    if (p.what == "mode") ok = set_mode(g_room, p.arg == "turns" ? Mode::TakeTurns : p.arg == "ask" ? Mode::Ask : Mode::WinnerStays);
    else if (p.what == "watch") ok = role(g_room, (uint8_t)std::atoi(p.arg.c_str())) == Role::InLine && toggle_line(g_room, (uint8_t)std::atoi(p.arg.c_str()));
    else if (p.what == "ask") ok = ask(g_room, p.member);
    else if (p.what == "bot") {
      const size_t dash = p.arg.find('-');
      const uint8_t ch = dash == std::string::npos ? 2 : (uint8_t)std::atoi(p.arg.c_str() + dash + 1);
      ok = add_bot(g_room, bot_owner, ch, 0) != kNone;
    }
    else if (p.what == "cpu") {
      // A 20XX CPU (owner 11-24): <who>-<character>[-<level>].
      const size_t dash = p.arg.find('-'), dash2 = dash == std::string::npos ? dash : p.arg.find('-', dash + 1);
      const uint8_t ch = dash == std::string::npos ? 2 : (uint8_t)std::atoi(p.arg.c_str() + dash + 1);
      const uint8_t level = dash2 == std::string::npos ? kBotLevelMax : (uint8_t)std::atoi(p.arg.c_str() + dash2 + 1);
      ok = room_wire() >= kWireLevels && add_bot(g_room, bot_owner, ch, kPro20xx, level) != kNone;
    }
    else if (p.what == "answer") {
      const Answer a = p.arg == "no" ? Answer::No : p.arg == "winner" ? Answer::YesAndPlayWinner : Answer::Yes;
      for (int s = 0; s < ring_size(g_room) && g_room.asker != kNone; ++s) ok = answer(g_room, g_room.ring[s], a) || ok;
    } else if (p.what == "doubles" || p.what == "ffa" || p.what == "singles") {
      const Ring kind = p.what == "doubles" ? Ring::Doubles : p.what == "ffa" ? Ring::Ffa : Ring::Singles;
      ok = propose_switch(g_room, g_self, kind);
      for (uint8_t v : switch_voters(g_room)) vote_switch(g_room, v, true);
    }
    p.done = true;
    event("test plan: %s %s after %u games: %s", p.what.c_str(), p.arg.c_str(), p.after, ok ? "done" : "refused");
  }
}

// Tests (hidden runs): MELEE_TEST_ARENA_GUEST_PROPOSE=<ffa|doubles|singles>:<games>: a member who is not the
// host proposes that switch through the link, as a person's R on the panel does, once the room has finished
// that many games (and, with MELEE_TEST_ARENA_SWITCH_CONNECTED=1, once its next game's connection is up),
// then votes yes; the host then votes yes as a person answering the prompt would (player report 11-26).
void guest_test_switch() {
  static const std::string spec = [] { const char* v = host::test_env::getenv("MELEE_TEST_ARENA_GUEST_PROPOSE"); return std::string(v ? v : ""); }();
  if (spec.empty() || !g_active || g_self == kNone || g_room.in_game) return;
  const size_t colon = spec.find(':');
  const std::string what = spec.substr(0, colon);
  const uint32_t after = colon == std::string::npos ? 0 : (uint32_t)std::atoi(spec.c_str() + colon + 1);
  if (g_hosting) {
    if (!g_room.switch_pending || !is_person(g_self)) return;
    const auto voters = switch_voters(g_room);
    if (std::find(voters.begin(), voters.end(), g_self) == voters.end() || (g_room.switch_votes & (1u << g_self))) return;
    do_act({Act::VoteSwitch, 1, {}});
    event("test: the host votes yes on the switch");
    return;
  }
  static bool done = false;
  if (done || g_room.games < after || g_room.switch_pending) return;
  static const bool switch_connected = [] { const char* v = host::test_env::getenv("MELEE_TEST_ARENA_SWITCH_CONNECTED"); return v && *v == '1'; }();
  if (switch_connected) {
    const online::ArenaMatchStatus ms = online::arena_match_status();
    if (ms.state != (int)Matchmaking::CONNECTION_SUCCESS || ms.in_match || ms.local_ready) return;
  }
  const Ring kind = what == "doubles" ? Ring::Doubles : what == "singles" ? Ring::Singles : Ring::Ffa;
  done = true;
  event("test: this member proposes %s after %u games", ring_name(kind), after);
  do_act({Act::ProposeSwitch, (uint8_t)((int)kind + 1), {}});
  do_act({Act::VoteSwitch, 1, {}});
}

// A plan match's winners from its Game End record (method, LRA-Start port, then each port's placement): the port
// that placed first and, in a team game, everyone on its team, as member codes (result 4). 2: no result.
int plan_winners(const uint8_t* p, uint32_t n, int ports, std::vector<std::string>& out) {
  out.clear();
  if (!p || n < 2 + (uint32_t)ports || p[0] < 1 || p[0] > 3) return 2;
  int first = -1;
  for (int port = 0; port < ports && first < 0; ++port) if (p[2 + port] == 0) first = port;
  if (first < 0) return 2;
  int teams_by_port[6] = {-1, -1, -1, -1, -1, -1};
  const bool have = online::match_port_teams(teams_by_port);
  for (int port = 0; port < ports && port < kRingMax; ++port) {
    const bool won = port == first || (have && teams_by_port[first] >= 0 && teams_by_port[port] == teams_by_port[first]);
    if (!won) continue;
    if (const Member* m = find(g_room, g_my_plan_member[(size_t)port])) out.push_back(m->code);
  }
  return out.empty() ? 2 : 4;
}

// The couch player (owner 11-28): any other controller plugged into this PC joins the lobby as this player's
// couch player with its first A or START on the select; then that controller's stick (or D-pad) left and right
// picks their fighter, X and Y their colour, A or START says ready, and B takes the ready back, or leaves before it.
// The room shows them as "<name> P2"; they fight from this PC as its second port, or its only one while this
// player sits out (make_plan).
std::string g_couch_line;   // the panel's line for them
void couch_tick() {
  constexpr uint16_t kPadA = 0x0100, kPadB = 0x0200, kPadX = 0x0400, kPadY = 0x0800, kPadStart = 0x1000,
                     kPadLeft = 0x0001, kPadRight = 0x0002;
  static uint16_t held[4] = {};
  static int8_t stick_was[4] = {};
  static uint64_t asked_at = 0, gone_since = 0;
  static int keep_pad = -1;   // the couch player's controller, kept across a move to another Lobby (they come along)
  const uint64_t now = now_ms();
  const uint8_t couch = g_active && g_self != kNone ? couch_of(g_room, g_self) : kNone;
  if (couch != g_couch_seen) {
    if (couch == kNone && g_couch_seen != kNone) { event("this PC's couch player is out of the lobby"); g_couch_pad = -1; }
    if (couch != kNone) { event("this PC's couch player is in the lobby (controller %d)", g_couch_pad + 1); keep_pad = g_couch_pad; }
    g_couch_seen = couch;
    g_couch_ready = false;
  }
  host::PadState pads[4];
  host::input_last_pads(pads);
  uint16_t pressed[4];
  for (int i = 0; i < 4; ++i) {
    const uint16_t now_held = pads[i].err == 0 ? pads[i].button : 0;
    pressed[i] = (uint16_t)(now_held & ~held[i]);
    held[i] = now_held;
  }
  const bool on_select = online::in_online_menus() && !online::arena_match_status().in_match;
  g_couch_line.clear();
  if (!g_active || g_self == kNone || !g_lobby || !on_select) return;
  if (couch == kNone) {
    if (g_couch_pad >= 0 && now - asked_at < 3000) { g_couch_line = "Player 2 is joining..."; return; }
    g_couch_pad = -1;
    if (keep_pad >= 0 && pads[keep_pad].err == 0 && g_room.wide && now - asked_at > 3000) {
      // This player moved to another Lobby (an invite, a team that met a team): their couch player comes along.
      g_couch_pad = keep_pad;
      asked_at = now;
      event("controller %d: Player 2 comes along to this lobby", keep_pad + 1);
      do_act({Act::AddCouch, 2, {}});
      return;
    }
    if (g_couch_request >= 0 && g_couch_request < 4 && pads[g_couch_request].err == 0 && g_room.wide) {
      g_couch_pad = g_couch_request;   // the Doubles fallback: Player 2 comes along from the Doubles home
      g_couch_request = -1;
      asked_at = now;
      event("controller %d: Player 2 comes along from Doubles", g_couch_pad + 1);
      do_act({Act::AddCouch, 2, {}});
      return;
    }
    const int css = g_css_port.load() >= 0 ? g_css_port.load() : 0;
    bool other = false;
    for (int i = 0; i < 4; ++i) {
      if (i == css || pads[i].err != 0) continue;
      other = true;
      if (!(pressed[i] & (kPadA | kPadStart))) continue;
      if (!g_room.wide) {
        g_notice = "Couch players need everyone on the latest Melee Unlocked";
        g_notice_until = now + 6000;
        return;
      }
      g_couch_pad = i;
      asked_at = now;
      event("controller %d pressed %s: Player 2 joins the lobby", i + 1, (pressed[i] & kPadStart) ? "START" : "A");
      do_act({Act::AddCouch, 2, {}});
      return;
    }
    if (other && g_room.wide) g_couch_line = "Another controller can join as Player 2: press A on it";
    return;
  }
  const Member* cm = find(g_room, couch);
  if (g_couch_pad < 0 || g_couch_pad > 3) { do_act({Act::RemoveCouch, 0, {}}); return; }   // nobody holds it here
  const int i = g_couch_pad;
  if (pads[i].err != 0) {
    if (!gone_since) gone_since = now;
    if (now - gone_since > 3000) { event("controller %d unplugged: Player 2 leaves", i + 1); keep_pad = -1; do_act({Act::RemoveCouch, 0, {}}); gone_since = 0; }
    return;
  }
  gone_since = 0;
  const uint16_t p = pressed[i];
  if (p & kPadB) {
    if (g_couch_ready) { g_couch_ready = false; event("Player 2 is not ready"); }
    else { event("controller %d pressed B: Player 2 leaves the lobby", i + 1); keep_pad = -1; do_act({Act::RemoveCouch, 0, {}}); return; }
  }
  if (p & (kPadA | kPadStart)) { if (!g_couch_ready) event("Player 2 is ready"); g_couch_ready = true; }
  const int8_t sx = pads[i].stick_x;
  const int dir = (p & kPadLeft) || (sx < -64 && stick_was[i] >= -64) ? -1 : (p & kPadRight) || (sx > 64 && stick_was[i] <= 64) ? 1 : 0;
  stick_was[i] = sx;
  if (!g_couch_ready && cm) {
    uint8_t ch = cm->character < 26 ? cm->character : 2, costume = cm->costume;
    if (dir) { ch = (uint8_t)((ch + 26 + dir) % 26); costume = 0; }
    if (p & kPadY) costume = (uint8_t)((costume + 1) % 6);
    if (p & kPadX) costume = (uint8_t)((costume + 5) % 6);
    if (ch != cm->character || costume != cm->costume) do_act({Act::CouchPick, ch, std::string(1, (char)costume)});
  }
  // This PC's only fighter is the couch player (this player sits out): their ready locks the PC in.
  const int slot = my_slot();
  if (g_couch_ready && slot >= 0 && g_room.ring[slot] == couch && ring_slot(g_room, g_self) < 0) {
    const online::ArenaMatchStatus st = online::arena_match_status();
    if (st.state == (int)Matchmaking::CONNECTION_SUCCESS && !st.local_ready && cm)
      if (online::arena_lock_in(cm->character < 26 ? cm->character : 2, cm->costume)) event("Player 2's ready locks this PC in");
  }
  const std::string who = cm ? cm->name : std::string("Player 2");
  g_couch_line = g_couch_ready ? who + " is ready (B: not ready)"
                               : who + ": left/right picks a fighter, A ready, B leaves";
}

void publish_view() {
  // The select locks in at once (no stage pick, no team toggle) in a free-for-all. A singles or doubles ring
  // with bots goes to the stage select as a Direct match does: the people's pick is the stage (slippi_online
  // code match, player report 11-26), and the room's setup still decides the teams.
  g_css_ffa.store(g_active && g_self != kNone && ffa(g_room));
  View v;
  v.active = g_active;
  v.hosting = g_hosting;
  v.linked = g_hosting || (!g_links.empty() && g_links[0].was_ready);
  v.self = g_self;
  v.room = g_room;
  v.ping_ms = g_ping;
  v.watching_live = viewer_running();
  v.status = g_warming ? std::string("Warming up in Training") : g_status;
  if (!g_active) {
    const online::ArenaMatchStatus st = online::arena_match_status();
    if (st.direct && st.state == (int)Matchmaking::CONNECTION_SUCCESS) v.direct_opponent = st.code;
  }
  v.warming = g_warming_mask;
  v.ready = g_hosting ? ready_mask_now() : g_ready_mask;
  v.lobby = g_active && g_lobby;
  if (lobby_mode()) v.my_code = my_yg_code();
  if (!g_invite.room.empty() && now_ms() < g_invite.until) v.invite_from = g_invite.from;
  v.looking_for = g_hosting && g_lobby ? g_want : 0;
  if (const Listing* l = public_for_me()) { v.public_line = listing_line(*l); v.public_code = l->code; }
  if (!g_toast.empty() && now_ms() < g_toast_until) v.toast = g_toast;
  if (!g_notice.empty() && now_ms() < g_notice_until) {
    v.notice = g_notice;
    if (g_active) v.status = g_notice;   // in a room the looks show it where the status line is
  }
  v.couch = g_couch_line;
  std::lock_guard<std::mutex> lk(g_mutex);
  g_view = std::move(v);
}

}  // namespace

// ---------------------------------------------------------------- public
void set_launcher_room(std::string code, bool hosting, std::string ready_file) {
  launcher_room = std::move(code);
  launcher_host = hosting;
  launcher_ready = std::move(ready_file);
  launcher_opened = false;
}
bool set_test(const std::string& spec) {
  int index = -1, count = 0, base = 0, character = 2;
  const int n = std::sscanf(spec.c_str(), "%d/%d/%d/%d", &index, &count, &base, &character);
  if (n < 3 || count < 2 || count > kMaxMembers || index < 0 || index >= count || base < 1024 || base > 60000 ||
      character < 0 || character > 25)
    return false;
  g_test = {true, index, count, base, (uint8_t)character};
  char code[16];
  std::snprintf(code, sizeof code, "ARENA#%d", index);
  g_code = code;
  g_name = "P" + std::to_string(index + 1);
  g_active = true;
  g_hosting = index == 0;
  g_ping.fill(-1);
  if (g_hosting) { g_room = Room{}; g_self = join(g_room, g_code, g_name); }
  open_links();
  return true;
}
bool test_mode() { return g_test.on; }
// Tests: MELEE_TEST_ARENA_AUTOLOCK_AFTER=<frames> holds that lock-in back until the select has been up
// that long, so a test can lock a player in while the other one is warming up.
bool autolock_due() {
  static const int after = [] { const char* v = host::test_env::getenv("MELEE_TEST_ARENA_AUTOLOCK_AFTER"); return v ? std::atoi(v) : 0; }();
  if (after <= 0) return true;
  // Asked only while a select is up: a gap in the asking is a new select (a game came between).
  static uint32_t since = 0, last = 0;
  const uint32_t now = host::retrace_count();
  if (!online::in_online_menus() || online::arena_match_status().in_match || now - last > 30) since = 0;
  last = now;
  if (!online::in_online_menus()) return false;
  if (!since) since = now ? now : 1;
  return now - since >= (uint32_t)after;
}
bool locks_in_itself() { return g_test.on || (test_autolock() && autolock_due()); }
void set_recording_codes(std::vector<uint8_t> codes) { g_codes = std::move(codes); }
void set_viewer_launcher(std::function<void*(const std::string&)> launch) { g_launch_viewer = std::move(launch); }
void set_friends_exit(std::function<void()> go) { g_friends_exit = std::move(go); }

// This member's pick on the character select goes to the room (twice a second, when it changed),
// so every panel can show each player's portrait.
void report_character() {
  static uint64_t next = 0;
  if (now_ms() < next || g_self == kNone) return;
  next = now_ms() + 500;
  const uint16_t pick = g_css_pick.load();
  uint8_t character = (uint8_t)(pick >> 8), costume = (uint8_t)(pick & 0xFF);
  if (character == kNone && !online::local_css_selection(&character, &costume)) return;
  const Member* me = find(g_room, g_self);
  if (!me || (me->character == character && me->costume == costume)) return;
  do_act({Act::SetCharacter, character, std::string(1, (char)costume)});
}

// The game's own Direct search met a room's link: the host of a room had added this player's code,
// and this player entered the host's code in plain Direct (or the room's next-match search crossed
// a link coming back up). The Direct pair is ended; out of a room this game then joins that room, as
// "Add a friend's code" would.
void stray_room_hello() {
  std::vector<uint8_t> m;
  for (int n = 0; n < 16 && online::arena_pop_from_match(m); ++n) {
    if (m.empty() || m[0] != kHello || g_test.on) continue;
    size_t at = 1;
    std::string code, name;
    if (!get_str(m, at, code) || !get_str(m, at, name)) continue;
    const bool they_host = at + 2 <= m.size() && m[at] != 0;
    const online::ArenaMatchStatus st = online::arena_match_status();
    if (st.in_match || !online::in_online_menus() || (yougame::session() && !g_test.on)) continue;
    online::native_cleanup_match();
    g_next_match_ms = now_ms() + 2000;
    if (g_active || !they_host) { event("the Direct search met a room link (%s): searching again", code.c_str()); return; }
    event("the Direct search met %s's room: joining it", code.c_str());
    g_notice = "Joining " + (name.empty() ? code : name) + "'s room";
    g_notice_until = now_ms() + 6000;
    act(Act::AddCode, 0, code);
    return;
  }
}

// Tests: MELEE_TEST_ARENA_LEAVE=<games> leaves the room as Rules > Leave the room does, once the room
// has finished that many games and this game is back on the online character select.
void test_leave() {
  static const int after = [] { const char* v = host::test_env::getenv("MELEE_TEST_ARENA_LEAVE"); return v && *v ? std::atoi(v) : -1; }();
  static bool done = false;
  if (after < 0 || done || !g_active || g_self == kNone) return;
  if ((int)g_room.games < after || g_room.in_game || !online::in_online_menus()) return;
  if (online::arena_match_status().in_match) return;
  done = true;
  event("test: leaving the room as the panel does");
  act(Act::LeaveRoom);
}

// Tests: MELEE_TEST_ARENA_ADD=<code>[,<code>...][@<seconds>] adds those friends, once, as the panel's
// "Add a friend's code" does, <seconds> (default 5) after the online menus first show.
// Tests (the Lobby): MELEE_TEST_ARENA_INVITE=<code>@<seconds> invites that code once, as the Join page's X does;
// MELEE_TEST_ARENA_ACCEPT=1 takes the first invite that arrives, as Z does; MELEE_TEST_ARENA_KICK=<games> has the host
// remove the newest person once the lobby has finished that many games, as Rules > Remove does;
// MELEE_TEST_ARENA_KIND=<0 singles|1 doubles|2 free-for-all>@<games> has the host pick that format once the lobby has
// finished that many games, as the Rules page's Match row does.
void test_lobby_hooks() {
  static const std::string invite = [] { const char* v = host::test_env::getenv("MELEE_TEST_ARENA_INVITE"); return std::string(v ? v : ""); }();
  static const bool accept = [] { const char* v = host::test_env::getenv("MELEE_TEST_ARENA_ACCEPT"); return v && *v == '1'; }();
  static const int kick_after = [] { const char* v = host::test_env::getenv("MELEE_TEST_ARENA_KICK"); return v && *v ? std::atoi(v) : -1; }();
  static const std::string kind = [] { const char* v = host::test_env::getenv("MELEE_TEST_ARENA_KIND"); return std::string(v ? v : ""); }();
  static bool invited = false, kicked = false;
  static size_t kind_at = 0;   // MELEE_TEST_ARENA_KIND=<kind>@<games>[,<kind>@<games>...]: each step once, in order
  if (kind_at < kind.size() && g_hosting && g_lobby && !g_room.in_game && online::in_online_menus() &&
      !online::arena_match_status().in_match) {
    const size_t end = std::min(kind.find(',', kind_at), kind.size());
    const std::string step = kind.substr(kind_at, end - kind_at);
    const size_t at = step.find('@');
    const int after = at == std::string::npos ? 1 : std::atoi(step.c_str() + at + 1);
    // Optional :N waits for N actual player seats before pressing the Match row.
    // This keeps a multi-PC test from consuming the press before later players arrive.
    const size_t minimum_at = step.find(':');
    const int minimum = minimum_at == std::string::npos ? 0 : std::atoi(step.c_str() + minimum_at + 1);
    if ((int)g_room.games >= after && players(g_room) >= minimum) {
      kind_at = end + 1;
      event("test: the host picks format %d as the Match row does", std::atoi(step.c_str()));
      act(Act::SetKind, (uint8_t)std::atoi(step.c_str()));
    }
  }
  // Tests (the Lobby select, owner 12-01): MELEE_TEST_LOBBY_SPECTATE=<s>[,<s>...] presses the card's HMN tab (play /
  // spectate) that many seconds after this player first reached a room's select, each once; MELEE_TEST_LOBBY_WITHOUT=<s>
  // has the host press Start for "Play without" then (once), as the select's own presses do (CMD_YOUGAME_MENU 0x6C).
  {
    static const std::string spec = [] { const char* v = host::test_env::getenv("MELEE_TEST_LOBBY_SPECTATE"); return std::string(v ? v : ""); }();
    static const int without = [] { const char* v = host::test_env::getenv("MELEE_TEST_LOBBY_WITHOUT"); return v && *v ? std::atoi(v) : -1; }();
    static uint64_t room_since = 0;
    static size_t spec_at = 0;
    static bool without_done = false;
    if (g_active && g_self != kNone && people(g_room) >= 2 && online::in_online_menus() && !room_since) room_since = now_ms();
    if (room_since && spec_at < spec.size()) {
      const size_t end = std::min(spec.find(',', spec_at), spec.size());
      if (now_ms() - room_since >= (uint64_t)(std::atof(spec.substr(spec_at, end - spec_at).c_str()) * 1000.0)) {
        spec_at = end + 1;
        event("test: the card's HMN tab pressed (play / spectate)");
        act(Act::Spectate);
      }
    }
    // ... once it applies: between games, the host locked in and a person in the ring not.
    const auto offered = [] {
      const uint16_t r = ready_mask_now();
      if (g_room.in_game || g_self >= 16 || !(r & (1u << g_self))) return false;
      for (int s = 0; s < ring_size(g_room); ++s)
        if (const Member* m = find(g_room, g_room.ring[s]); m && !is_bot(*m) && m->id < 16 && !(r & (1u << m->id))) return true;
      return false;
    };
    if (room_since && without >= 0 && !without_done && g_hosting && now_ms() - room_since >= (uint64_t)without * 1000 && offered()) {
      without_done = true;
      event("test: the host presses Start: Play without");
      act(Act::PlayWithout);
    }
  }
  static uint64_t menus_since = 0;
  if (!invite.empty() && !invited) {
    if (online::in_online_menus()) {
      if (!menus_since) menus_since = now_ms();   // counted from the first time on the online select (matches in between too)
      const size_t at = invite.find('@');
      const double after = at == std::string::npos ? 8.0 : std::atof(invite.c_str() + at + 1);
      if (g_active && now_ms() - menus_since >= (uint64_t)(after * 1000.0)) {
        invited = true;
        event("test: inviting %s as the Join page's X does", invite.substr(0, at).c_str());
        act(Act::InviteCode, 0, invite.substr(0, at));
      }
    }
  }
  // Tests (the Lobby): MELEE_TEST_ARENA_PIPWARM=<seconds> presses Picture in picture + warm up once this player has
  // watched a match of the room that long, as the side bar's row does.
  static const int pipwarm = [] { const char* v = host::test_env::getenv("MELEE_TEST_ARENA_PIPWARM"); return v && *v ? std::atoi(v) : -1; }();
  static uint64_t watch_since = 0;
  static bool pipwarm_done = false;
  if (pipwarm >= 0 && !pipwarm_done) {
    const bool watching = g_active && g_self != kNone && my_slot() < 0 && g_room.in_game && viewer_running();
    if (!watching) watch_since = 0;
    else if (!watch_since) watch_since = now_ms();
    else if (now_ms() - watch_since >= (uint64_t)pipwarm * 1000) {
      pipwarm_done = true;
      event("test: Picture in picture + warm up pressed, as the side bar's row does");
      pip_and_warm_up();
    }
  }
  if (accept && !g_invite.room.empty() && now_ms() < g_invite.until && online::in_online_menus()) {
    event("test: taking the invite as Z does");
    act(Act::JoinInvite);
  }
  if (kick_after >= 0 && !kicked && g_hosting && g_lobby && !g_room.in_game && (int)g_room.games >= kick_after &&
      online::in_online_menus() && !online::arena_match_status().in_match) {
    uint8_t newest = kNone;
    for (const Member& m : g_room.members) if (!is_bot(m) && m.id != g_self && (newest == kNone || m.id > newest)) newest = m.id;
    if (newest != kNone) {
      kicked = true;
      event("test: removing member %u as Rules > Remove does", newest);
      act(Act::Kick, newest);
    }
  }
}

void test_add_codes() {
  static std::vector<std::string> codes;
  static double after = 5.0;
  static bool parsed = false, done = false;
  static uint64_t menus_since = 0;
  if (done) return;
  if (!parsed) {
    parsed = true;
    const char* v = host::test_env::getenv("MELEE_TEST_ARENA_ADD");
    std::string s = v ? v : "";
    if (const size_t at = s.find('@'); at != std::string::npos) { after = std::atof(s.c_str() + at + 1); s.resize(at); }
    for (size_t i = 0; i < s.size();) {
      const size_t end = std::min(s.find(',', i), s.size());
      if (end > i) codes.push_back(s.substr(i, end - i));
      i = end + 1;
    }
    if (codes.empty()) { done = true; return; }
  }
  // The Friends room's select counts too: the side panel's JOIN card shows there (pc_settings friends_lobby).
  if (!online::in_online_menus() && !(css_friends_lobby() && online::friends_lobby_armed())) { menus_since = 0; return; }
  if (!menus_since) menus_since = now_ms();
  if (now_ms() - menus_since < (uint64_t)(after * 1000.0)) return;
  done = true;
  for (const std::string& c : codes) {
    event("test: adding %s as the panel does", c.c_str());
    act(Act::AddCode, 0, c);
  }
}

extern std::atomic<int> g_css_mode;
// Add Pro AI from a Direct game, step by step: this player's Pro AI comes in once they are in the room; the
// host proposes a free-for-all (and says yes) once the opponent has joined. Gives up after two minutes.
void direct_pro_ai_tick() {
  if (!g_direct_ai.pending) return;
  if (now_ms() - g_direct_ai.since > 120000) { g_direct_ai.pending = false; event("Add Pro AI: the friend never joined"); return; }
  if (!g_active || g_self == kNone) return;
  if (bot_of(g_room, g_self) == kNone) {
    if (!g_room.ffa_allowed) return;   // the room's builds are not all known yet
    do_act({Act::AddBot, g_direct_ai.character, std::string(1, (char)g_direct_ai.pro)});
    return;
  }
  if (people(g_room) < 2 || g_room.in_game) return;
  g_direct_ai.pending = false;
  if (g_room.kind == Ring::Singles && switch_offered(g_room, Ring::Ffa)) {
    event("Add Pro AI: proposing a free-for-all");
    do_act({Act::ProposeSwitch, (uint8_t)((int)Ring::Ffa + 1), {}});
    do_act({Act::VoteSwitch, 1, {}});
  }
}

void send_chat(const std::vector<uint8_t>& payload) {
  std::lock_guard<std::mutex> lk(g_chat_mutex);
  if (g_chat_out.size() < 16) g_chat_out.push_back(payload);
}

void tick() {
  // The launcher snapshot covers the native Friends room too. Keep it outside lobby_mode(), which is
  // deliberately limited to the older no-app Arena bridge and returns early for launcher Friends.
  lobby_now_tick();
  if (!rooms_enabled()) return;   // tests only: rooms off
  chat_tick();
  if (!launcher_room.empty() && !launcher_opened && yougame::identity().ok &&
      online::in_online_menus() && g_css_mode.load() == (int)Matchmaking::DIRECT && yg_identity()) {
    // yg_identity: this player's YouGame id stands for them in the room, as on every other YouGame route.
    // Without it the host opened the room with no id and turned away each member's hello (live test 11-26).
    yougame::set_launcher_session(true);
    launcher_opened = true;
    yg_open(launcher_room, launcher_host);
  }
  if (launcher_opened && launcher_host && !launcher_ready.empty() &&
      yougame::arena_room::state() == 2 &&
      yougame::arena_room::me() == yougame::arena_room::host()) {
    std::ofstream ready(std::filesystem::u8path(launcher_ready));
    if (ready) { ready << launcher_room; ready.close(); launcher_ready.clear(); }
  }
  // Came from the Friends lobby's ARENA card: on the online select (Direct's mode), open the room and invite.
  if (g_open_on_arrival) {
    if (now_ms() > g_open_on_arrival || g_active) {
      if (!g_active) event("the online select did not open in time; no room");
      g_open_on_arrival = 0;
    } else if (online::in_online_menus() && g_css_mode.load() == (int)Matchmaking::DIRECT && !css_friends_lobby()) {
      g_open_on_arrival = 0;
      g_keep_room = true;   // this visit asked for the room: Friends must not close it
      // The invite is the YouGame app's friend picker: with the app there the room opens on it; under the
      // launcher alone (no picker) only the room opens, and Z on its card invites as it does from Direct.
      const bool picker = yougame::active() || yougame::channel_connected();
      event(picker ? "on the online select: the room opens with its invite" : "on the online select: the room opens");
      yg_act(Pending{picker ? Act::AddCode : Act::OpenRoom, 0, {}});
    }
  }
  test_add_codes();
  test_lobby_hooks();
  direct_pro_ai_tick();
  if (yougame::session() && yg_by_code()) yg_by_code_tick();
  lobby_tick();
  test_leave();
  couch_tick();
  stray_room_hello();
  {
    std::deque<Pending> todo;
    { std::lock_guard<std::mutex> lk(g_mutex); todo.swap(g_pending); }
    if (g_code.empty() && !todo.empty()) online::local_identity(&g_code, &g_name);   // a real room: the Slippi account
    for (const Pending& p : todo) {
      // The player's next action clears the last line (a failed invite, a room that did not open). Not the room's
      // own character report, nor a code it adds for the player (a Direct search that met a room says "Joining").
      if (p.a != Act::SetCharacter && !(p.a == Act::AddCode && !p.text.empty())) g_notice_until = 0;
      do_act(p);
    }
  }
  {
    static int every = 0;
    if (++every >= 10) {
      every = 0;
      const online::ArenaMatchStatus st = online::arena_match_status();
      g_search_busy.store(st.state >= (int)Matchmaking::INITIALIZING && st.state <= (int)Matchmaking::CONNECTION_SUCCESS);
    }
  }
  {
    const uint64_t now = now_ms();
    for (auto& c : g_closing) if (now >= c.first) drop_later(c.second.np);
    g_closing.erase(std::remove_if(g_closing.begin(), g_closing.end(), [](const auto& c) { return !c.second.np; }), g_closing.end());
  }
  if (g_close_room) {
    g_close_room = false;
    room_over_here("left: the room was full", false);
  }
  if (g_yg_close_at && now_ms() >= g_yg_close_at) {
    g_yg_close_at = 0;
    yougame::arena_room::close();
  }
  if (!g_active) {
    // The room tab's notice (a full room) still reaches the panel while this game is in no room.
    static bool had_notice = false;
    const bool notice = (!g_notice.empty() && now_ms() < g_notice_until) || (!g_toast.empty() && now_ms() < g_toast_until) ||
                        (!g_invite.room.empty() && now_ms() < g_invite.until);
    if (notice || had_notice) publish_view();
    had_notice = notice;
    return;
  }
  if (g_yg) service_yg_links();
  else service_links();
  if (!g_active) { publish_view(); return; }
  if (g_member_closed || g_closed_reason) {
    const bool host_said = g_member_closed;
    const char* why = g_closed_reason;
    g_member_closed = false; g_closed_reason = nullptr;
    room_over_here(host_said ? "the host closed the room" : why, true);
    g_notice = host_said ? "The host closed the room" : "The room's host left";
    g_notice_until = now_ms() + 8000;
    publish_view();
    return;
  }
  send_pings();
  report_character();
  if (g_hosting && set_ffa_allowed(g_room, !legacy_member())) event("free-for-all %s", g_room.ffa_allowed ? "available: every build plays it" : "off: a member's build is older");
  // Couch players, Teams and rings of five and six: the Lobby under YouGame, every build on wire 5 (owner 11-28).
  if (g_hosting && set_wide(g_room, g_yg && g_lobby && room_wire() >= kWireWide && g_room.ffa_allowed))
    event("couch players, Teams and 5-6 players %s", g_room.wide ? "available: every build reads them" : "off: a member's build is older");
  pending_end_tick();
  run_test_plan();
  guest_test_switch();
  broadcast_room();
  left_select_tick();
  steer_match();
  pip_tick();
  view_tick();
  publish_view();
}

namespace {
// The first fighter's score for the room's warm-up strip: each fighter's stocks and percent as of the
// newest frame that cannot change any more (a rollback never shows), about twice a second.
void send_score(const ScoreFrame& f) {
  std::vector<uint8_t> m = {kScore};
  put32(m, g_my_tag);
  put32(m, (uint32_t)f.frame);
  for (int i = 0; i < 4; ++i) {
    const bool here = ((f.present >> i) & 1) && g_score_char[i] != 0xFF;
    const float pct = std::clamp(f.percent[i] * 10.0f, 0.0f, 65535.0f);
    const uint16_t tenths = (uint16_t)pct;
    m.push_back(here ? 1 : 0);
    m.push_back(g_score_char[i]);
    m.push_back(g_score_costume[i]);
    m.push_back(f.stocks[i]);
    m.push_back((uint8_t)(tenths >> 8));
    m.push_back((uint8_t)tenths);
  }
  // Then each port's name (length, bytes): older builds read the first part only.
  for (int i = 0; i < 4; ++i) {
    m.push_back((uint8_t)g_score_name[i].size());
    m.insert(m.end(), g_score_name[i].begin(), g_score_name[i].end());
  }
  if (g_hosting) {
    for (Link& l : g_links) if (l.id != kNone && !in_ring_of(g_send_ring, l.id)) send(l, m);
  } else {
    send_to_host(m);
  }
}

void score_event(const uint8_t* data, uint32_t size) {
  const uint8_t command = data[0];
  const uint8_t* p = data + 1;
  const uint32_t n = size - 1;
  if (command == 0x36) {   // Game Start: who plays, in which colours (empty slots have player type 3)
    for (int i = 0; i < 4; ++i) {
      const size_t at = 4 + 0x60 + 0x24 * (size_t)i;
      g_score_char[i] = at + 3 < n && p[at + 1] != 3 ? p[at] : 0xFF;
      g_score_costume[i] = at + 3 < n ? p[at + 3] : 0;
      // The name the game shows: display name (Game Start 0x1A5), else the connect code's tag (0x221).
      std::string name = n >= 0x1A4 + 0x1F * 4 ? sjis_ascii(p + 0x1A4 + 0x1F * i, 0x1F) : std::string();
      if (name.empty() && n >= 0x220 + 0x0A * 4) {
        name = sjis_ascii(p + 0x220 + 0x0A * i, 0x0A);
        const size_t hash = name.find('#');
        if (hash != std::string::npos) name.resize(hash);
      }
      g_score_name[i] = name.substr(0, 15);
    }
    for (ScoreFrame& f : g_score_ring) f = ScoreFrame{};
    g_score_sent_frame = INT32_MIN;
  } else if (command == 0x38 && n >= 0x21) {   // post-frame: percent (float) at +0x15, stocks at +0x20
    const int32_t frame = (int32_t)get32(p);
    const uint8_t port = p[4];
    if (port > 3 || p[5]) return;   // a follower (Nana) is not a fighter of the score
    ScoreFrame& f = g_score_ring[(uint32_t)frame & 31u];
    if (f.frame != frame) { f = ScoreFrame{}; f.frame = frame; }
    uint32_t bits = get32(p + 0x15);
    float pct;
    std::memcpy(&pct, &bits, 4);
    f.present |= (uint8_t)(1u << port);
    f.stocks[port] = p[0x20];
    f.percent[port] = pct;
  } else if (command == 0x3C && n >= 8) {   // frame end: frames up to the second word are final
    const int32_t final_frame = (int32_t)get32(p + 4);
    const ScoreFrame& f = g_score_ring[(uint32_t)final_frame & 31u];
    bool changed = false;   // a stock lost or the whole percent moved: out now, not at the next half second
    for (int i = 0; i < 4; ++i)
      changed |= f.stocks[i] != g_score_sent.stocks[i] || (int)f.percent[i] != (int)g_score_sent.percent[i];
    if (f.frame == final_frame && (g_score_sent_frame == INT32_MIN || changed || final_frame >= g_score_sent_frame + 30)) {
      g_score_sent_frame = final_frame;
      g_score_sent = f;
      send_score(f);
    }
  } else if (command == 0x39) {   // Game End: the newest frame as it ended
    const ScoreFrame* newest = nullptr;
    for (const ScoreFrame& f : g_score_ring) if (f.frame != INT32_MIN && (!newest || f.frame > newest->frame)) newest = &f;
    if (newest) send_score(*newest);
  }
}
}  // namespace

void recording_event(const uint8_t* data, uint32_t size) {
  if (host::options.spectate && data && size) viewer_score_event(data, size);   // the room's match window
  if (!g_active || !data || !size) return;
  const uint8_t command = data[0];
  if (command == 0x35) { g_table.assign(data, data + size); return; }
  if (command == 0x36) {
    // Game Start: an online match (the Game Start's scene, or its online match id) in the ring.
    const uint8_t* start = data + 1;
    const uint32_t n = size - 1;
    g_my_online = n >= 0x2F8 && (start[0x1A3] == 0x08 || start[0x2BD] != 0) && my_slot() >= 0;
    g_my_tag = feed::game_tag(start, n);
    g_my_plan = g_plan_on;
    g_my_plan_member = g_plan_member;
    if (g_my_online) close_viewer();   // playing now: the last game's viewer window has had its turn
    g_my_kind = g_room.kind;
    feed::port_teams(start, n, g_port_team);
    if (g_my_kind == Ring::Singles) { const Member* opp = opponent(); g_my_opp = opp ? opp->code : std::string(); }
    else if (g_my_kind == Ring::Ffa) { g_my_opp.clear(); }   // a loser cannot name the winner: the report's result byte says
    else {
      // Doubles: a player of the other team stands for it in the report.
      const int slot = my_slot();
      const Member* other = slot >= 0 ? find(g_room, g_room.ring[slot < 2 ? 2 : 0]) : nullptr;
      g_my_opp = other ? other->code : std::string();
    }
    // The first fighter sends the game out when anybody is watching.
    bool watchers = false;   // a person whose PC plays no part in this game
    for (const Member& mm : g_room.members) watchers = watchers || (!is_bot(mm) && !machine_in_ring(mm.id));
    g_sending = g_my_online && first_person() == g_self && watchers;
    if (g_sending) {
      g_sender = feed::Sender{};
      std::copy(std::begin(g_room.ring), std::end(g_room.ring), g_send_ring.begin());
      g_sender.set_out([](const uint8_t* d, uint32_t len) {
        std::vector<uint8_t> m = {kFeed};
        m.insert(m.end(), d, d + len);
        if (g_hosting) {
          for (Link& l : g_links) if (l.id != kNone && !in_ring_of(g_send_ring, l.id)) send(l, m, true);
        } else {
          send_to_host(m, true);
        }
      });
      if (!g_table.empty()) g_sender.event(g_table.data(), (uint32_t)g_table.size());
      event("sending game %08X to the room", g_my_tag);
    }
  }
  if (g_sending) {
    g_sender.event(data, size);
    score_event(data, size);
  }
  // Every fighter reports its game's start and end to the host; the first report of each counts.
  if ((command == 0x36 || command == 0x39) && g_my_online) {
    std::vector<uint8_t> m = {kReport, (uint8_t)(command == 0x36 ? kStarted : kEnded)};
    put32(m, g_my_tag);
    std::string winner;
    int result = 2;   // the report's own result: 1 won, 0 lost, 2 no result
    // Game End: the method (1 time, 2 game, 3 game in newer recordings; 7 is a no contest), the
    // LRA-Start port, then each port's placement. Whoever placed first wins (in doubles, their team).
    std::vector<std::string> winners;   // a wide room's plan match: every port that placed first (result 4)
    if (command == 0x39 && g_my_plan && g_room.wide) {
      result = plan_winners(data + 1, size - 1, 4, winners);
    } else if (command == 0x39 && g_my_plan) {
      // Pro AI seats: whoever placed first, by the setup's ports (a Pro AI too).
      const int port = feed::winning_port(data + 1, size - 1);
      const Member* w = port >= 0 && port < kRingMax ? find(g_room, g_my_plan_member[(size_t)port]) : nullptr;
      if (w) { winner = w->code; result = 3; } else result = 2;
    } else if (command == 0x39) {
      result = feed::my_result(data + 1, size - 1, online::local_player_index(), g_port_team, g_my_kind == Ring::Doubles);
      if (result >= 0) winner = result ? g_code : g_my_opp;
      if (result < 0) result = 2;
    }
    put_str(m, winner);
    m.push_back((uint8_t)result);   // builds before free-for-all stop at the code
    if (result == 4) {
      m.push_back((uint8_t)winners.size());
      for (const std::string& w : winners) put_str(m, w);
    }
    if (g_hosting) apply_report(m[1], g_my_tag, winner, result, g_self, &winners);
    else send_to_host(m);
    if (command == 0x39) {
      event("my game %08X ended (winner %s)", g_my_tag, winner.empty() ? "none" : winner.c_str());
      if (!g_hosting && g_room.in_game) g_wait_room = true;   // until the room has this game's end
      g_my_online = false;
    }
  }
  if (command == 0x39 && g_sending) {
    const auto& st = g_sender.stats();
    event("feed sent: %u frames, %llu bytes, %u replaced after rollbacks, %u late", st.frames, (unsigned long long)st.bytes,
          st.superseded, st.late);
    g_sending = false;
  }
}

// Triples (5 or 6 online) is not recorded, so its start and end reach the room from the match itself
// (slippi_online at the game's start, the Game End record alone at its end): the same reports a recorded game's
// Game Start and Game End send.
void triples_started(uint32_t tag) {
  if (!g_active || g_self == kNone || my_slot() < 0 || g_my_online) return;
  g_my_online = true;
  g_my_tag = tag ? tag : 1;
  g_my_plan = g_plan_on;
  g_my_plan_member = g_plan_member;
  g_my_kind = g_room.kind;
  g_sending = false;   // no recording, no feed: a match of 5 or 6 can't be watched live yet
  close_viewer();
  event("my game %08X started (%d fighters, not recorded)", g_my_tag, fighters(g_room));
  std::vector<uint8_t> m = {kReport, (uint8_t)kStarted};
  put32(m, g_my_tag);
  put_str(m, {});
  m.push_back(2);
  if (g_hosting) apply_report(kStarted, g_my_tag, {}, 2, g_self);
  else send_to_host(m);
}
void triples_ended(const uint8_t* record, uint32_t size) {
  if (!g_my_online || !record) return;
  std::vector<std::string> winners;
  int result = g_my_plan ? plan_winners(record, size, 6, winners) : 2;
  if (result == 4 && !g_room.wide) result = 2;   // never in a room that can't read it (a 6-port ring is wide)
  std::vector<uint8_t> m = {kReport, (uint8_t)kEnded};
  put32(m, g_my_tag);
  put_str(m, winners.empty() ? std::string() : winners[0]);
  m.push_back((uint8_t)result);
  if (result == 4) {
    m.push_back((uint8_t)winners.size());
    for (const std::string& w : winners) put_str(m, w);
  }
  event("my game %08X ended (%zu winners%s)", g_my_tag, winners.size(), winners.empty() ? "" : (": " + winners[0]).c_str());
  if (g_hosting) apply_report(kEnded, g_my_tag, winners.empty() ? std::string() : winners[0], result, g_self, &winners);
  else send_to_host(m);
  if (!g_hosting && g_room.in_game) g_wait_room = true;
  g_my_online = false;
}
int couch_controller() { return g_couch_pad; }
void set_css_port(int port) { g_css_port.store(port >= 0 && port < 4 ? port : -1); }

void shutdown() {
  clear_plan();
  close_viewer();
  g_receiver.close();
  for (Link& l : g_links) l.np.reset();
  g_links.clear();
  g_closing.clear();
  g_active = false;
}

bool note_direct_code(const std::string& input) {
  const std::string code = lobby_code::typed_text(input);
  if (!kLobbyOn || code.empty() || !rooms_enabled() || g_test.on) return false;
  {
    std::lock_guard<std::mutex> lk(g_mutex);
    // Inside a lobby with people the room plays its own matches; this player's Direct search is not a move.
    if (g_view.active && g_view.lobby && people(g_view.room) > 1) return true;
  }
  // Names are resolved by do_act. A code names the target's room, including when other guests
  // are already there; code ordering cannot decide a multi-guest room's destination.
  act(lobby_code::is_connect_code(code) ? Act::GoCode : Act::AddCode, 0, code);
  return true;
}
// ---- the online menu's Lobbies page
std::mutex g_browse_mutex;
std::vector<Listing> g_browse;
std::string g_join_on_open;
std::vector<BoardLobby> browse_public() {
  namespace ar = yougame::arena_room;
  const uint64_t now = now_ms();
  std::lock_guard<std::mutex> lk(g_browse_mutex);
  g_browse_asked = now;
  std::vector<BoardLobby> out;
  if (!kPublicLobbies || g_active || !yougame::session()) return out;   // in a Lobby, its own board work runs
  const std::string board = arena_by_code_room(kBoardCode);
  const int st = ar::side_state(2);
  if (ar::side_code(2) != board || st == 0 || st == -1) {
    static uint64_t retry = 0;
    if (now >= retry) { retry = now + 5000; ar::side_open(2, board); event("the Lobbies page opens the board of public lobbies"); }
    return out;
  }
  std::string from;
  std::vector<uint8_t> m;
  for (int n = 0; n < 64 && ar::side_pop(2, &from, &m); ++n) {
    if (m.size() < 3 || m[0] != kListing) continue;
    Listing l;
    l.want = m[1]; l.players = m[2];
    size_t at = 3;
    if (!get_str(m, at, l.code) || !get_str(m, at, l.name) || !get_str(m, at, l.room)) continue;
    l.code = upper(l.code);
    if (l.code == my_yg_code() || !team_size(l.want)) continue;
    l.seen = now;
    bool known = false;
    for (Listing& k : g_browse) if (k.code == l.code) { k = l; known = true; }
    if (!known) g_browse.push_back(l);
  }
  g_browse.erase(std::remove_if(g_browse.begin(), g_browse.end(), [now](const Listing& l) { return now - l.seen > 10000; }), g_browse.end());
  for (const Listing& l : g_browse) out.push_back({l.code, l.name, l.want, l.players, (uint8_t)team_size(l.want)});
  return out;
}
void browse_stop() {
  std::lock_guard<std::mutex> lk(g_browse_mutex);
  g_browse_asked = 0;
  if (!g_active && yougame::arena_room::side_state(2) != 0) yougame::arena_room::side_close(2);
  g_browse.clear();
}
void public_when_open(int want) { if (want >= 1 && want <= 3) g_public_on_open = want; }
void join_when_open(const std::string& code) { std::lock_guard<std::mutex> lk(g_browse_mutex); g_join_on_open = upper(code); }
void join_on_open_tick() {
  std::string code;
  { std::lock_guard<std::mutex> lk(g_browse_mutex); code = g_join_on_open; }
  if (code.empty()) return;
  const bool on_select = online::in_online_menus() && !online::arena_match_status().in_match;
  if (!g_active || !g_hosting || !g_lobby || !on_select) return;
  { std::lock_guard<std::mutex> lk(g_browse_mutex); g_join_on_open.clear(); }
  event("the Lobbies page's pick: going to %s's lobby", code.c_str());
  act(Act::GoCode, 0, code);
}

// The launcher's Challenge (owner 12-01: "make sure the challenge makes a real room and invites the person I'm
// challenging"): the game opens on YouGame Friends with this player's lobby, and once it is open the challenged
// player is invited to it, as the Join page's X does.
std::string g_invite_on_open;
void invite_when_open(const std::string& code) { std::lock_guard<std::mutex> lk(g_browse_mutex); g_invite_on_open = upper(code); }
void invite_on_open_tick() {
  std::string code;
  { std::lock_guard<std::mutex> lk(g_browse_mutex); code = g_invite_on_open; }
  if (code.empty()) return;
  const bool on_select = online::in_online_menus() && !online::arena_match_status().in_match;
  if (!g_active || !g_hosting || !g_lobby || !on_select) return;
  { std::lock_guard<std::mutex> lk(g_browse_mutex); g_invite_on_open.clear(); }
  event("the launcher's Challenge: inviting %s to this lobby", code.c_str());
  act(Act::InviteCode, 0, code);
}

// This game's lobby for the launcher (owner 12-01: "the same lobby in the launcher with them invited, the same info
// both places"): User/lobby-now.json, written when it changes, read by both launcher looks.
void lobby_now_tick() {
  static uint64_t next = 0;
  static std::string last;
  if (now_ms() < next) return;
  next = now_ms() + 1000;
  auto esc = [](const std::string& v) {
    std::string o;
    static constexpr char hex[] = "0123456789abcdef";
    for (unsigned char c : v) {
      if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
      else if (c < 0x20) { o += "\\u00"; o += hex[c >> 4]; o += hex[c & 0x0F]; }
      else o += (char)c;
    }
    return o;
  };
  // A native Friends lobby publishes the same YouGame room code the game joins. The old Slippi Arena board
  // continues to use its own menu and is not the YouGame room shown by the launcher.
  const auto friends_view = slippi::online::friends_room_view();
  const std::string friends_room = friends_view.active ? friends_view.code : std::string();
  const bool native_friends = friends_view.active && !friends_room.empty();
  constexpr bool kLauncherArenaLobby = false;
  std::string out = "{\"active\":" + std::string(native_friends || (kLauncherArenaLobby && g_active && g_lobby) ? "true" : "false");
  if (native_friends) {
    const std::string lobby_name = friends_view.host_name.empty() ? "Friends room" : friends_view.host_name + "'s Friends room";
    out += ",\"name\":\"" + esc(lobby_name) + "\"";
    out += ",\"code\":\"" + esc(friends_room) + "\",\"short\":\"" + esc(lobby_code::short_code(friends_room)) + "\"";
    out += ",\"hosting\":" + std::string(friends_view.hosting ? "true" : "false");
    out += ",\"public\":" + std::string(friends_view.public_room ? "true" : "false");
    out += ",\"members\":[";
    for (size_t i = 0; i < friends_view.members.size(); ++i) {
      const auto& member = friends_view.members[i];
      out += (i ? "," : "") + std::string("{\"seat\":") + std::to_string(member.seat) +
             ",\"kind\":\"" + esc(member.kind) + "\",\"name\":\"" + esc(member.name) +
             "\",\"local_index\":" + std::to_string(member.local_index) +
             ",\"team\":" + std::to_string(member.team) +
             ",\"ready\":" + (member.ready ? "true" : "false") +
             ",\"picked\":" + (member.picked ? "true" : "false") + "}";
    }
    out += "]";
    out += ",\"host\":\"" + esc(friends_view.host_name) + "\"";
    out += ",\"inviting\":\"\",\"status\":\"" + esc(friends_view.status) + "\"";
    out += ",\"size\":" + std::to_string(friends_view.capacity);
    out += ",\"mode\":\"" + esc(friends_view.mode) + "\"";
    out += ",\"native_mode\":\"" + esc(friends_view.native_mode) + "\"";
    out += ",\"rules\":\"" + esc(friends_view.rules) + "\"";
    out += ",\"in_match\":" + std::string(friends_view.in_match ? "true" : "false");
  } else if (kLauncherArenaLobby && g_active && g_lobby) {
    const Member* host_member = g_room.members.empty() ? nullptr : &g_room.members.front();
    // The code friends type: this player's own YouGame code (members are in the room by their connection code).
    const std::string host_code = !my_yg_code().empty() ? my_yg_code() : host_member ? host_member->code : std::string();
    out += ",\"name\":\"" + esc((host_member && !host_member->name.empty() ? host_member->name : std::string("Your")) + "'s Lobby") + "\"";
    out += ",\"code\":\"" + esc(host_code) + "\",\"short\":\"" + esc(lobby_code::short_code(host_code)) + "\"";
    out += ",\"hosting\":" + std::string(g_hosting ? "true" : "false") + ",\"members\":[";
    bool first = true;
    for (const Member& m : g_room.members) {
      if (is_bot(m)) continue;
      out += (first ? "" : ",") + std::string("\"") + esc(m.name.empty() ? m.code : m.name) + "\"";
      first = false;
    }
    out += "],\"inviting\":\"" + esc(now_ms() < g_msgr.until ? g_msgr.target : std::string()) + "\"";
    out += ",\"status\":\"" + esc(g_status) + "\"";
  }
  out += "}\n";
  static uint64_t written = 0;
  // Rewritten every 3 s while a lobby is open: the launcher takes a file older than 10 s for a game that is gone.
  if (out == last && !((native_friends || (g_active && g_lobby)) && now_ms() - written > 3000)) return;
  last = out;
  written = now_ms();
  std::error_code ec;
  std::filesystem::create_directories("User", ec);
  if (FILE* f = std::fopen("User/lobby-now.json.tmp", "wb")) {
    std::fwrite(out.data(), 1, out.size(), f);
    std::fclose(f);
    MoveFileExA("User/lobby-now.json.tmp", "User/lobby-now.json", MOVEFILE_REPLACE_EXISTING);
  }
}

void public_2v2_fallback(bool pair) {
  g_fallback_since = 0;
  g_couch_request = -1;
  g_fallback = pair ? 1 : 2;
}

void act(Act a, uint8_t arg, const std::string& text) {
  std::lock_guard<std::mutex> lk(g_mutex);
  g_pending.push_back({a, arg, text});
}

bool search_busy() { return g_search_busy.load(); }
bool css_ffa() { return g_css_ffa.load(); }

// ---- warm-up room ----
bool turn_called() {
  if (!g_active || g_self == kNone || g_room.in_game) return false;
  if (my_slot() < 0) return false;
  return ring_ready(g_room);
}

bool warmup_ok(std::string* why) {
  const auto no = [&](const char* reason) { if (why) *why = reason; return false; };
  if (!g_active || g_self == kNone) return no("");
  if (g_warming) return no("Warming up");
  if (!g_hosting && (g_links.empty() || !g_links[0].was_ready)) return no("Joining the room");
  if (turn_called()) return no("Your match is next");
  if (my_slot() >= 0 && g_room.in_game) return no("");
  return true;
}

void pip_adjust(bool on) { g_pip_adjust_req.store(on ? 1 : 2); }
bool pip_active() { return g_pip_up.load(); }
void toggle_watch_layout() { g_watch_toggle.store(1); }
void pip_and_warm_up() { g_pip_warm.store(true); }
int watch_layout() { return g_pip_up.load() ? g_pip.applied : g_watch_open.load() ? 3 : 0; }
void note_side_card_bottom(float share) {
  g_card_bottom.store(share);
  g_card_bottom_ms.store(now_ms());
}

void set_warming(bool on) {
  if (on == g_warming) return;
  g_warming = on;
  if (g_active && g_self != kNone && g_self < 16) {
    if (g_hosting) {
      const uint16_t bit = (uint16_t)(1u << g_self);
      g_warming_mask = on ? (uint16_t)(g_warming_mask | bit) : (uint16_t)(g_warming_mask & ~bit);
    } else {
      send_to_host({kWarmup, (uint8_t)(on ? 1 : 0)});
    }
  }
  // The match window stays as it is (pip_tick lays it out for where the player is now).
  event(on ? "warming up (Training, then anywhere offline)" : "back from the warm-up");
}

WarmupInfo warmup_info() {
  WarmupInfo w;
  if (!g_active || g_self == kNone) return w;
  const int slot = my_slot();
  if (slot >= 0) {
    w.place = turn_called() ? "Your match is next" : g_room.in_game ? "Fighting" : "Waiting for an opponent";
  } else {
    const int at = line_place(g_room, g_self);
    w.place = at == 0 ? std::string("Next up") : at > 0 ? std::to_string(at) + " ahead of you" : std::string("Watching");
  }
  if (g_room.in_game) {
    const auto label = [](uint8_t id) {
      const Member* m = find(g_room, id);
      if (!m) return std::string("?");
      std::string s = m->name.empty() ? m->code : m->name;
      if (m->name.empty()) { const size_t hash = s.find('#'); if (hash != std::string::npos) s.resize(hash); }
      return s;
    };
    if (doubles(g_room))
      w.versus = label(g_room.ring[0]) + " & " + label(g_room.ring[1]) + " vs " + label(g_room.ring[2]) + " & " + label(g_room.ring[3]);
    else if (ffa(g_room)) {
      w.versus.clear();
      for (int s = 0; s < kRingMax; ++s)
        if (g_room.ring[s] != kNone) w.versus += (w.versus.empty() ? "" : " vs ") + label(g_room.ring[s]);
    } else
      w.versus = label(g_room.ring[0]) + " vs " + label(g_room.ring[1]);
    w.score = g_score;
    w.score.live = g_score.live && g_score_tag == g_receiver_tag && g_receiver_tag != 0;
    // The match window open: the panel shows what it shows, frame for frame (it simulates the game).
    uint64_t packed = 0;
    if (viewer_running() && host::window_viewer_score(&packed)) {
      for (int i = 0; i < 4; ++i) {
        const unsigned v = (unsigned)((packed >> (14 * i)) & 0x3FFF), st = v >> 10;
        auto& fighter = w.score.fighter[i];
        if (st == 15) { fighter.present = false; continue; }
        fighter.present = true;
        fighter.stocks = (uint8_t)st;
        fighter.percent = (float)(v & 1023);
      }
      w.score.live = true;
      static uint64_t logged = ~0ull;
      if (((packed ^ logged) & 0x3C003C003C003C00ull) != 0) {   // the panel's stocks changed: as the window shows them
        event("panel stocks from the match window: %u %u %u %u", (unsigned)(packed >> 10 & 15), (unsigned)(packed >> 24 & 15),
              (unsigned)(packed >> 38 & 15), (unsigned)(packed >> 52 & 15));
        logged = packed;
      }
    }
  }
  return w;
}

std::atomic<uint32_t> g_css_hand{0xFFFFFFFFu};
void set_css_hand(int16_t x10, int16_t y10) { g_css_hand.store((uint32_t)(uint16_t)x10 << 16 | (uint16_t)y10); }
bool css_hand(float* x, float* y) {
  const uint32_t v = g_css_hand.load();
  if (v == 0xFFFFFFFFu) return false;
  *x = (int16_t)(v >> 16) / 10.0f;
  *y = (int16_t)(v & 0xFFFF) / 10.0f;
  return true;
}

std::atomic<int> g_css_mode{-1};
void set_css_mode(int mode) {
  // Logged on a change only: which select the panel follows (the Friends lobby's is kCssFriendsLobby).
  if (g_css_mode.exchange(mode) != mode) host::log("arena: the select's mode is %d%s", mode, mode == kCssFriendsLobby ? " (the Friends lobby)" : "");
}
int css_mode() { return g_css_mode.load(); }
bool css_friends_lobby() { return g_css_mode.load() == kCssFriendsLobby; }
bool css_ranked_or_unranked() {
  const int mode = g_css_mode.load();
  return mode == Matchmaking::RANKED || mode == Matchmaking::UNRANKED;
}

void set_css_pick(uint8_t character, uint8_t costume) {
  g_css_pick.store((uint16_t)(character << 8 | costume));
}

bool css_pick(uint8_t* character, uint8_t* costume) {
  const uint16_t v = g_css_pick.load();
  if ((v >> 8) >= 26) return false;
  *character = (uint8_t)(v >> 8);
  *costume = (uint8_t)v;
  return true;
}

bool in_room() {
  std::lock_guard<std::mutex> lk(g_mutex);
  return g_view.active;
}
bool room_just_ended() {
  const uint64_t at = g_room_over_ms.load();
  return at != 0 && GetTickCount64() - at < 5000;
}

namespace {
const char* const kFixtureStates[] = {"alone", "n2", "n3", "n5", "n8", "refused", "asking", "prompt", "watching", "doubles", "linklost", "ffa", "ffavote"};
constexpr int kFixtureStateCount = 13;
constexpr int kFixtureLooks = 5;
std::string fixture_spec() {
  static const std::string spec = [] { const char* s = host::test_env::getenv("MELEE_TEST_ARENA_FIXTURE"); return std::string(s ? s : ""); }();
  return spec;
}
// "cycle[:long]": every second (60 retraces) the next state, and after all states the next look.
int fixture_index() {
  const std::string spec = fixture_spec();
  if (spec.rfind("cycle", 0) != 0) return -1;
  static uint32_t start = 0;
  const uint32_t now = host::retrace_count();
  if (!start) start = now;
  return (int)(((now - start) / 60) % (kFixtureStateCount * kFixtureLooks));
}
View build_fixture(const std::string& state, bool wide, const std::string& spec) {
  {
    View v;
    if (state == "refused") {   // in no room: a full room said no
      v.notice = "That room is full (" + std::to_string(kRoomLimit) + " players at most)";
      host::log("arena: test fixture %s (%s)", state.c_str(), spec.c_str());
      return v;
    }
    int n = 3;
    if (state.size() > 1 && state[0] == 'n') n = std::atoi(state.c_str() + 1);
    else if (state == "alone") n = 1;
    else if (state == "doubles" || state == "ffa" || state == "ffavote") n = 5;
    else if (state == "watching" || state == "asking" || state == "prompt" || state == "linklost") n = 4;
    n = std::clamp(n, 1, kMaxMembers);
    static const char* const kNames[] = {"HERO", "WISE", "PEACE", "MOONKEH", "PARTY", "JJASHYA", "KAI", "ROSE",
                                         "AXE", "LUNA", "MILO", "ZED", "NOVA", "IVY", "OTTO", "PIX"};
    static const uint8_t kChars[] = {19, 3, 2, 20, 9, 15, 0, 12, 13, 16, 6, 21, 25, 14, 18, 10};
    Room r;
    for (int i = 0; i < n; ++i) {
      char code[16];
      std::snprintf(code, sizeof code, "TEST#%03d", i + 1);
      const uint8_t id = join(r, code, wide ? "WWWWWWWW" : kNames[i]);
      if (id == kNone) break;
      Member* m = nullptr;
      for (Member& e : r.members) if (e.id == id) m = &e;
      if (!m) continue;
      m->character = kChars[i % 16];
      m->costume = (uint8_t)(i % 4);
      m->wins = (uint16_t)(wide ? 100 + 7 * i : (i * 3) % 7);
      m->losses = (uint16_t)(wide ? 900 - 9 * i : (i * 2) % 5);
      v.ping_ms[id] = i == 0 ? 0 : wide ? 999 : 18 + 11 * i;
    }
    r.games = wide ? 123 : 4;
    if (n >= 2) { r.streak_id = r.ring[0]; r.streak = wide ? 101 : 3; }
    v.active = true; v.hosting = true; v.linked = true;
    v.self = r.members.empty() ? kNone : r.members[0].id;
    v.status = "Ready to fight " + (r.members.size() > 1 ? r.members[1].code : std::string("a friend"));
    if (state == "alone") v.status = "Add a friend's code to start";
    if (state == "watching" && n >= 4) { v.self = r.members[3].id; toggle_line(r, v.self); v.watching_live = true; v.hosting = false; v.status = "Watching"; }
    if (state == "asking" && n >= 3) { v.self = r.members[2].id; ask(r, v.self); v.hosting = false; v.status = "Asked to play next"; }
    if (state == "prompt" && n >= 3) { ask(r, r.members[2].id); }
    if (state == "doubles") { propose_switch(r, r.members[0].id); vote_switch(r, r.members[0].id, true); }
    if (state == "ffa" || state == "ffavote") {
      set_ffa_allowed(r, true);
      propose_switch(r, r.members[0].id, Ring::Ffa);
      for (uint8_t id : switch_voters(r)) vote_switch(r, id, true);
      r.games = 4; r.streak_id = r.ring[2]; r.streak = 2;
      if (state == "ffavote") { propose_switch(r, r.members[0].id, Ring::Doubles); vote_switch(r, r.members[0].id, true); }
    }
    if (state == "linklost" && n >= 2) { v.self = r.members[2].id; v.hosting = false; v.linked = false; v.status = "Lost the link to the room. Reconnecting"; }
    // The Lobby select's list (owner 12-01): ":spectate" this player spectates (the HMN tab pressed), ":ready=<hex>" who
    // is locked in (a bit per member id).
    if (spec.find(":spectate") != std::string::npos) watch(r, v.self);
    if (const size_t at = spec.find(":ready="); at != std::string::npos) v.ready = (uint16_t)std::strtoul(spec.c_str() + at + 7, nullptr, 16);
    v.room = r;
    // ":lobby" shows it as the Lobby (YouGame by code): this player's code, an invite (":invite"), a line (":toast").
    if (spec.find(":lobby") != std::string::npos) { v.lobby = true; v.my_code = "HERO#461"; }
    if (spec.find(":invite") != std::string::npos) v.invite_from = "WISE";
    if (spec.find(":toast") != std::string::npos) v.toast = "PEACE joined the lobby";
    host::log("arena: test fixture %s (%s), %d members, valid %d", state.c_str(), spec.c_str(), (int)r.members.size(), valid(r) ? 1 : 0);
    return v;
  }
}
bool fixture(View& out) {
  const std::string spec = fixture_spec();
  if (spec.empty()) return false;
  const bool wide = spec.find(":long") != std::string::npos;
  static std::map<std::string, View> made;
  const int index = fixture_index();
  const std::string state = index >= 0 ? kFixtureStates[index % kFixtureStateCount] : spec.substr(0, spec.find(':'));
  auto it = made.find(state);
  if (it == made.end()) it = made.emplace(state, build_fixture(state, wide, spec)).first;
  out = it->second;
  return true;
}
}  // namespace

bool test_fixture_active() { return !fixture_spec().empty(); }
bool rooms_enabled() {
  static const bool test_off = [] { const char* v = host::test_env::getenv("MELEE_TEST_ARENA_ROOMS"); return v && *v == '0'; }();
  return !test_off || g_test.on || test_fixture_active();
}
int test_fixture_index() { return fixture_index(); }
const char* test_fixture_state(int index) { return index >= 0 ? kFixtureStates[index % kFixtureStateCount] : ""; }
int test_fixture_look() {
  const int index = fixture_index();
  if (index < 0) return -1;
  static int last = -1;
  if (index != last) {
    last = index;
    host::log("arena: test fixture now %s, look %d", kFixtureStates[index % kFixtureStateCount], index / kFixtureStateCount);
  }
  return index / kFixtureStateCount;
}

View view() {
  View f;
  if (fixture(f)) return f;
  std::lock_guard<std::mutex> lk(g_mutex);
  return g_view;
}

std::vector<std::string> recent_events() {
  std::lock_guard<std::mutex> lk(g_mutex);
  return {g_events.begin(), g_events.end()};
}

namespace {
// Together (the SHFFL plugin, host/mu_plugin.h) over the arena room: everyone in it, through its host. Game thread.
int media_link_up(uint8_t* self) {
  if (!g_active || g_self == kNone) return 0;
  if (self) *self = g_self;
  return 1;
}
void media_link_send(const uint8_t* data, size_t size) {
  if (!g_active || g_self == kNone || !data || !size) return;
  if (g_hosting) {
    std::vector<uint8_t> m = {kMedia, g_self};
    m.insert(m.end(), data, data + size);
    for (Link& l : g_links) if (l.id != kNone) send(l, m);
  } else {
    std::vector<uint8_t> m = {kMedia};
    m.insert(m.end(), data, data + size);
    send_to_host(m);
  }
}
int media_link_name(uint8_t id, char* out, size_t cap) {
  for (const Member& mm : g_room.members)
    if (mm.id == id) { std::snprintf(out, cap, "%s", mm.name.c_str()); return 1; }
  return 0;
}
const bool g_media_link_registered = (mu_plugin::set_link(2, &media_link_up, &media_link_send, &media_link_name), true);
}  // namespace

}  // namespace slippi::arena

// Arena rooms for Slippi Direct: friends beyond the two players watch the match live, in a viewer
// window of their own, and rotate in by the room's rules (arena_rules.h).
//
// Every member keeps one room link to the room's host (the member who made the room). A link is a
// Slippi netplay connection of its own, on its own socket, made the way a Direct match connects; it
// carries only room messages (NP_MSG_MU_ARENA). The two fighters still play over their own Direct
// connection exactly as in a plain Direct game: nobody watching is ever on it.
//
// Between games the room starts the Direct search between the two friends it put in the ring, from
// the online character select; the players pick their characters and press Start as usual. During a
// game the first fighter (ring slot 0) sends the live feed (arena_feed.h) to the host, which passes it to
// everyone watching; each watcher's game writes it as a recording still being written and opens a
// viewer window on it.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "arena_rules.h"
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace slippi::arena {

// ---- setup (before the game starts) ----
// Test rooms with no Slippi servers: --arena-test <index>/<count>/<base port>[/<character>]. Member 0
// hosts; each member i links to it on loopback (host side base+100+i, member side base+200+i) and
// plays its matches on base+300+20*(games%10)+i. Every member is locked in with <character> (default Fox) as soon
// as it is connected, since nobody presses Start in a test.
bool set_test(const std::string& spec);
void set_launcher_room(std::string code, bool hosting, std::string ready_file);
bool test_mode();
bool locks_in_itself();   // tests: the room locks pairs in with a random stage (test room or MELEE_TEST_ARENA_AUTOLOCK)
// The online recording's code list (a watcher's live recording needs it; the feed does not carry it).
void set_recording_codes(std::vector<uint8_t> codes);
// Opens a viewer window on a live recording; returns its process handle, or null. Set by the host.
void set_viewer_launcher(std::function<void*(const std::string& path)> launch);
// Leaves the YouGame Friends lobby's select for the online select in Direct's mode (the arena's home under
// YouGame), as an accepted arena invite does. Set by the host (native_practice).
void set_friends_exit(std::function<void()> go);

// ---- simulation thread ----
void tick();                                                   // once a frame, any scene
// Chat (chat.h): one of this game's chat_wire lines for everyone in the room (the host passes it on).
void send_chat(const std::vector<uint8_t>& payload);
void recording_event(const uint8_t* data, uint32_t size);     // the local recording, command byte first
// A match of five or six online is not recorded: its start (the match's own tag, the rng offset) and its Game End
// record alone (method, LRA-Start port, six placements) come from the match (slippi_online, source_host).
void triples_started(uint32_t tag);
void triples_ended(const uint8_t* record, uint32_t size);
// The controller (the game's port, 0-3) this PC's couch player holds, -1 none: the match reads their pad there
// (CMD_PROAI_SEAT). The online select's own controller, from the select (cmd CMD_ARENA_HAND): never a couch one.
int couch_controller();
void set_css_port(int port);
void shutdown();

// ---- the panel (UI thread) ----
enum class Act : uint8_t {
  ToggleLine = 1, Ask = 2, Answer = 3, GiveUp = 4, SetMode = 5, ProposeSwitch = 6, VoteSwitch = 7, Leave = 8,
  SetCharacter = 9,              // arg the character, text[0] the costume (sent by the room itself)
  AddBot = 10,                   // this player's Pro AI: arg its character, text[0] the pro (again: changes them)
  RemoveBot = 11,                // this player's Pro AI leaves the room
  DirectProAi = 12,              // from a Direct game: a room with the opponent and this player's Pro AI
                                 // (arg its character, text[0] the pro); it proposes a free-for-all
  Kick = 13,                     // the Lobby's host: remove member `arg`
  SetKind = 14,                  // the Lobby's host: the next games are Ring `arg` (no vote)
  // Couch players (owner 11-28), sent by the room itself from the extra controller's presses (couch_tick):
  AddCouch = 15,                 // this PC's extra controller joins as its couch player, `arg` their first fighter
  RemoveCouch = 16,              // this PC's couch player leaves the lobby
  CouchPick = 17,                // this PC's couch player picks fighter `arg`, text[0] the colour
  OpenRoom = 20, AddCode = 21,   // the host's own (AddCode carries a connect code)
  LeaveRoom = 22,                // this player leaves the room (a host's room closes with it)
  JoinYouGame = 23,              // under YouGame: join the arena whose room code is text (an invite)
  FromFriends = 24,              // under YouGame, on the Friends lobby's select: to the online select, then a room
  // The Lobby (YouGame with no app, by connect code; owner 11-27):
  GoCode = 25,                   // go to the lobby of the player whose YouGame code is text (wherever they are)
  InviteCode = 26,               // invite the player whose code is text to this lobby (they see it in their game)
  JoinInvite = 27,               // go to the lobby of the invite waiting (View::invite_from)
  SetPublic = 28,                // the Lobby's host: Looking for `arg` (0 off, 1 2v2, 2 3v3, 3 free-for-all) on the board
  SeekPublic = 30,               // this player looks at the public Lobbies (the Join page opened): two minutes
  Spectate = 31,                 // the select's HMN tab: this player switches between playing and spectating (watch())
  PlayWithout = 32,              // the host: fighters not locked in go out to spectate, the next in line plays
};
void act(Act a, uint8_t arg = 0, const std::string& text = {});
// A typed code under standalone YouGame Friends belongs to the room. Returns true when the
// room handles the attempt, so Direct matchmaking does not start a competing connection.
bool note_direct_code(const std::string& code);

struct View {
  bool active = false;      // in a room
  bool hosting = false;
  bool linked = false;      // a member: the link to the host is up
  uint8_t self = kNone;
  Room room;
  std::array<int, kMaxMembers> ping_ms{};   // each member's ping to the host, -1 unknown, 0 the host
  bool watching_live = false;               // a viewer window is open on this game
  std::string status;                       // one plain line: what this member's game is doing
  std::string notice;                       // a short-lived line beside the room tab (a full room), else empty
  uint16_t warming = 0;                     // who is warming up in Training (the warm-up room), a bit per member id
  uint16_t ready = 0;                       // who is locked in on the select (the host's word), a bit per member id
  std::string direct_opponent;              // out of a room: the Direct opponent this player is connected to (Add Pro AI)
  // The Lobby (YouGame with no app): this room is one; this player's own code (theirs to give out: any member's
  // code brings a friend here); a friend's invite waiting (their name, else empty); a short line over the match too.
  bool lobby = false;
  std::string my_code;
  std::string invite_from;
  std::string toast;
  std::string couch;        // this PC's extra controller: what it can do now ("press A on it", "left/right picks"), or empty
  uint8_t looking_for = 0;  // the Lobby's host: what it is public for (Act::SetPublic), 0 private
  std::string public_line, public_code;   // the first public Lobby with room for this player (Y joins it), or empty
};
View view();
// Tests only (MELEE_TEST_ARENA_FIXTURE=<state>[:long]): view() answers a made-up room so the panel can
// be seen in every state on any character select, offline included. States: alone, n2, n3, n5, n8,
// n12, n16, asking (this member asked to play), prompt (this fighter is asked), watching, doubles
// (a vote to switch), linklost. ":long" gives 8-wide names, 3-digit records and pings.
bool test_fixture_active();
// MELEE_TEST_ARENA_FIXTURE=cycle: the look to show now (each state in turn under each look), else -1.
int test_fixture_look();
int test_fixture_index();                 // -1 unless cycling
const char* test_fixture_state(int index);
// True while this game is in a room (any thread).
bool in_room();
// True for a few seconds after this game left a room or its room closed (any thread): the Direct pair
// that ends with it is not a finished online session (no "back to Training").
bool room_just_ended();
// True while a Slippi search or a connected pair is up (any thread): then Z belongs to the game
// ("Z to cancel") unless this game is in a room.
bool search_busy();
// The room's next game is a free-for-all (any thread): the Teams character select hides its team
// toggle and Start locks in a random stage (the shim's arena reply, cmd 0xDD bit 2).
bool css_ffa();
// The online character select's pick (the game shim, cmd 0xEE): Slippi's external character id, or
// kNone while no character is picked, and the costume. Shown as this member's portrait in the room.
void set_css_pick(uint8_t character, uint8_t costume);
// That pick (Source Port: the select reports it), false when none is known.
bool css_pick(uint8_t* character, uint8_t* costume);
// The online character select's hand (the game shim, cmd 0xEF), in tenths of the screen's units
// (x -350 at the left edge, 260 or 290 at the right), and when it last moved.
void set_css_hand(int16_t x10, int16_t y10);
bool css_hand(float* x, float* y);   // false before the first report
// The online select's mode with the hand (Matchmaking::OnlinePlayMode; -1 a game library that doesn't say).
void set_css_mode(int mode);
int css_mode();   // that mode, -1 not known (chat: Ranked's select has its rank block under the name)
// Ranked or Unranked: no rooms there (they are a Direct feature; under YouGame, a YouGame Friends one), so no
// ARENA tab or box (pc_settings.cpp).
bool css_ranked_or_unranked();
// The YouGame Friends lobby's 4-door select reports its hand with this mode (shim/mu_slippi_css.c).
constexpr int kCssFriendsLobby = 0x40;
bool css_friends_lobby();
// Rooms for players (the tab, the panels, the room logic, the settings rows). MELEE_TEST_ARENA_ROOMS=0
// (tests only) turns them off, for runs that compare a game with and without them.
bool rooms_enabled();

// ---- warm-up room (slippi_warmup.h), simulation thread ----
// A member who is not about to fight may go to Training while the room goes on: the room's link is
// its own connection and stays up. `why` says why not ("Your match is next").
bool warmup_ok(std::string* why = nullptr);
// The member went to warm up (true: Training, then anywhere offline) or is back on the character
// select (false). The room's match window stays; where and how big follows the player (pip_tick).
void set_warming(bool on);
// The warm-up room's small window moved and sized with the controller (Practice menu, Move and resize):
// on picks it (where it is now becomes RenderOptions::live_warmup_pip_cx/cy/cw, and it shows it is
// picked), off puts it down. The arena's own thread applies it; any thread may call.
void pip_adjust(bool on);
bool pip_active();   // the two windows are laid out now (a small window is up)
// The room's match while the player is not fighting: as the settings say (room_watch on the select,
// warmup_watch while away); on the select PICTURE IN PICTURE on it makes it small for that wait. The
// side bar's button toggles it (any thread); watch_layout says how it shows now: 0 no match window,
// 1 small, 2 big with this game small, 3 in its own window (this game as it is).
void toggle_watch_layout();
// Picture in picture + warm up (owner 11-28): the match small and this game to Training against Fight a pro's Fox AI
// (native_practice::submit_warmup_pro). Any thread.
void pip_and_warm_up();
int watch_layout();
// The Arena panel's right side bar card on the select: its bottom, a share of the window's height
// (said each frame it is drawn). The small window sits under it there.
void note_side_card_bottom(float share);
// The room put this member in the ring and the ring is full: their game is next.
bool turn_called();
// The game the room is playing, for the warm-up room's strip. Score: the fighters' stocks and
// percent, sent by the first fighter about twice a second (arena_feed kScore).
struct LiveScore {
  bool live = false;          // a score arrived for the game running now
  uint32_t frame = 0;         // the game's frame (60 a second)
  struct Fighter {
    bool present = false; uint8_t character = 0xFF, costume = 0, stocks = 0; float percent = 0;
    std::string name;         // the player's name as the game shows it (older senders: empty)
  } fighter[4];
};
struct WarmupInfo {
  std::string place;    // "Next up", "2 ahead of you", "Watching", "Your match is next"
  std::string versus;   // "HERO vs WISE" while a game runs, else ""
  LiveScore score;
};
WarmupInfo warmup_info();

// ---- tests ----
// The member's last few log-worthy events, for hidden runs (also in the log as "arena: ...").
std::vector<std::string> recent_events();

// The couch pair's Doubles fallback (yougame::take_doubles_fallback): once this player's own Lobby is open on the
// select, pair: Player 2's controller joins it and it lists itself Looking for 2v2; alone: the first public 2v2 with
// room is joined, else after 15 s this Lobby lists itself.
void public_2v2_fallback(bool pair);
// The online menu's Lobbies page (owner 11-29: lobbies first, on the menu's own plates). While it is shown the board
// of public Lobbies is open (side room 2, nobody's Lobby needed); browse_public() returns what listed itself in the
// last 10 s, browse_stop() closes it. join_when_open(code): once this player's own Lobby is open on the YouGame
// Friends select, it goes to that Lobby (as Y on the Join page does).
struct BoardLobby { std::string code, name; uint8_t want = 0, players = 0, size = 0; };
std::vector<BoardLobby> browse_public();
void browse_stop();
void join_when_open(const std::string& code);
// The launcher's Challenge: invite that player once this player's lobby is open on the select (--invite-code).
void invite_when_open(const std::string& code);
void public_when_open(int want);   // 1 2v2, 2 3v3, 3 free-for-all: this host's Lobby goes on the board once open
void join_on_open_tick();   // from the Lobby's own tick
}  // namespace slippi::arena

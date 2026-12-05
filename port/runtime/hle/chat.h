// Chat: players type to everyone they are online with, at the online character select, in the match,
// on the results and while watching, from the PC keyboard (Y or Enter: everyone, U: the team) or from
// a controller (Z + D-pad Up opens that controller's keyboard, chat_pad.h).
//
// The lines ride on links the game already has: the match connection (NP_MSG_MU_CHAT, only to a
// peer whose build says it takes chat) and the arena room (its host passes each line to every
// member, watchers included). Chat never touches the game: no game memory, no replay, no checksum.
// A controller that types reaches the game as a controller left alone (a neutral input, which is
// what the game records and sends, so every machine plays the same frames).
//
// Threads: the online layer describes the session and moves the bytes (game thread), the window
// procedure hands in keys, the controller poll hands in pads, the overlay reads a snapshot to draw.
// One lock inside keeps them apart.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "chat_pad.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace chat {

// ---- settings (saved with the game's settings) ----
enum Mode : int { kEveryone = 0, kFriendsAndLobby = 1, kOff = 2 };
struct Muted { std::string key, name; };
struct Settings {
  int mode = kEveryone;      // who this player sees and can write to
  int timestamps = 1;        // 0 off, 1 h:mm, 2 h:mm:ss
  bool hide_words = true;    // listed words show as asterisks
  int feed_size = 1;         // 0 small, 1 normal, 2 large
  int feed_position = 0;     // in a match: 0 automatic (bottom right in a 1v1, else the side bar or top right),
                             // 1 bottom right, 2 side bar, 3 top right, 4 bottom drawer, 5 where it was dragged
  float feed_x = 0.93f, feed_y = 0.88f;   // position 5: the chat's bottom right corner, a fraction of the picture
  int css_place = 0;         // on the online select: 0 under your name (the side bar when several play on
                             // this PC), 1 side bar, 2 bottom drawer
  bool css_show = true;      // chat on the online select (owner 11-28: on by default, players can hide it there)
  int pad_layout = 0;        // the controller keyboard that opens first: 0 wheel, 1 grid
  int pad_open = 0;          // what opens a controller's keyboard: 0 Z + D-pad Up, 1 L + Z + D-pad Up, 2 off
                             // (1.0.51, a player: taunt spam with Z opened it mid-fight)
  int feed_bg = 1;           // in a match, behind the lines: 0 none, 1 a soft dark panel (owner 11-29: easier to read)
  int bubbles = 2;           // in a match, over the sender's fighter for 3 s: 0 off, 1 emoji and fighter
                             // icons only, 2 short lines (24 characters at most) and emoji
  // The online HUD (owner 12-04, required): Hide all, or each piece on its own; everything shown by default.
  bool hud_hide_all = false;
  bool hud_chat = true, hud_players = true, hud_party = true, hud_cards = true, hud_panel = true;
  // Friends' faces on the lobby panel (owner 12-04): the select icon with its name plate (PEACH, MARTH), or the head alone (C2)
  bool face_plates = true;
  int panel_skin = 0;        // the lobby page's style: 0 Melee's (dark, gold; the owner's NF3), 1 the launcher's purple (NF4),
                             // 2 YouGame's (one screen: Join bar, lobbies, chat; OJ1F)
  int translate = 0;         // Perfect Pivot (Mods/Plugins/PerfectPivot): other players' lines in 0 their own words,
                             // 1 English, 2 Spanish (translated offline on this PC)
  std::vector<Muted> muted;
};
// Perfect Pivot's folder holds its DLL: then the translate setting is offered.
bool translator_available();
Settings settings();
// One piece of the online HUD is shown (Settings > Online > Online HUD): its own switch on and Hide all off.
enum HudPiece { kHudChat, kHudPlayers, kHudParty, kHudCards, kHudPanel };
bool hud_shows(HudPiece piece);
void set_settings(const Settings& s);
// One "key value" line of the settings file; false when the key is not chat's.
bool settings_read(const std::string& key, const std::string& value);
std::string settings_lines();   // every chat line for the settings file, each ending in "\n"
void mark_settings_changed();  // the overlay changed a setting (the chat dragged to a new place): save it
bool take_settings_changed();   // chat changed a setting itself (the remembered keyboard, a mute): save

// ---- the session (online layer, game thread) ----
struct Player {
  uint8_t port = 0xFF;       // the game's port, 0-5
  std::string name;          // as the connection names them
  std::string key;           // who they are for mute: "id:<uid>" or "code:<connect code>", else the name
  uint8_t team = 0xFF;       // the team colour in a teams match, 0xFF none
  bool local = false;        // a player on this PC (the local partner)
  bool takes_chat = false;   // their game reads chat (a remote player)
  uint8_t character = 0xFF;  // the fighter they have picked now (Slippi's number), 0xFF none yet
  bool blocked = false;      // on this player's Blocklist: their lines show as "Blocked player", never their text
};
struct Session {
  uint32_t serial = 0;       // changes with each new connection
  bool match = false;        // a match connection is up
  bool friendly = false;     // Direct, Teams, the Friends room, the Lobby: people this player chose
  bool teams = false;
  uint8_t local_port = 0xFF;
  uint8_t local_team = 0xFF;
  uint8_t local_character = 0xFF;   // the fighter this player has picked now
  std::string local_name;
  int main_socket = 0;       // the controller socket the main local player uses
  std::vector<Player> players;   // everyone else in the match, the local partner included
};
void set_session(const Session& s);
void end_session();
// The arena room: in one or not, and this member's name there.
void set_room(bool in_room, const std::string& self_name);
// A YouGame Friends lobby or Doubles home with no match link up: its room carries the lines (Via::Room).
void set_lobby_room(bool in_room, const std::string& self_name);

enum class Via : uint8_t { Match = 1, Room = 2 };
// A message from a link. Match: `machine_port` is the port of the connection it came on (-1 not known);
// the sender's name comes from the session. Room: the host has stamped the member, `name`/`key` are
// the room's, `team` is unused.
void receive_match(int machine_port, const uint8_t* data, size_t size);
void receive_room(const std::string& name, const std::string& key, const uint8_t* data, size_t size);
// Messages to send, each with the link it goes on.
std::vector<std::pair<Via, std::vector<uint8_t>>> take_outgoing();

// ---- typing ----
bool available();                // someone to chat with and chat not turned off
void set_scene(bool in_match);   // the online layer, once a frame: an online match is on
// The PC keyboard (window procedure). True when the key is chat's (it does not reach the game).
// `bound_live`: the key is bound to a keyboard-fed fighter; in a live match it then opens nothing.
bool key_down(int vk, bool shift, bool ctrl, bool alt, bool bound_live);
bool char_in(uint32_t code_point);
void paste(const std::string& utf8);
bool keyboard_open();
// A line typed for something else than chat (the lobby page's Join bar): opened with the PC keyboard's line, read by
// the caller. capture_event: 0 none, 1 Enter, 2 Escape, 3 Down (the line is closed then; its text in *text).
void capture_open(const std::string& initial);
void capture_close();
bool capture_active();
std::string capture_text();
int capture_event(std::string* text);
// The controllers, as the game is about to read them (once a frame): a controller's chord opens its
// keyboard, a typing controller is stepped and then reaches the game neutral, and while the PC
// keyboard types, the ports it feeds read neutral too. `keyboard_ports`: a bit per port fed by keys.
struct PadView { uint16_t button; int8_t stick_x, stick_y, sub_x, sub_y; uint8_t trig_l, trig_r, analog_a, analog_b; int8_t err; };
void filter_pads(PadView pads[4], unsigned keyboard_ports, uint32_t frame);
// Only the neutral part (the early-input sampler's reads between frames).
void neutralize_pads(PadView pads[4], unsigned keyboard_ports);
unsigned typing_ports();         // a bit per controller socket whose keyboard is open

// ---- the overlay's view ----
struct Line {
  std::string time;          // as the setting shows it, empty when off
  std::string name;
  int colour = -1;           // the name's colour 0-3 (red, blue, yellow, green), -1 grey: the team's in a teams match
  int fighter = -1;          // the sender's fighter when they sent it (its stock icon before the name), -1 none
  std::string text;          // hidden words already masked
  bool team = false;
  int team_colour = -1;      // the team's colour 0-3 for a team line
  bool system = false;       // the game's own note (a limit, a mute)
  bool self = false;
  int port = -1;             // the sender's port in the match (-1: the room, a note)
  float age = 0;             // seconds since it arrived
};
struct Typer {
  bool open = false;
  bool pad = false;          // a controller's keyboard (else the PC keyboard)
  int socket = -1;
  std::string name;
  int colour = -1;
  bool team = false;
  std::string text;
  pad::Keyboard keys;        // a controller's keyboard state
  bool picker = false;       // the PC keyboard's emoji / fighter picker (Ctrl+E)
  bool picker_fighters = false;
  int picker_index = 0;
  bool mute_list = false;    // the mute list (Ctrl+M, or the controller's D-pad Left)
  int mute_row = 0;
};
struct View {
  bool available = false;
  bool teams = false;
  int local_players = 1;     // players on this PC (doors on the select)
  int match_players = 0;     // everyone in the match connection, this PC's players included
  std::vector<Line> lines;   // oldest first, at most the last 40
  std::vector<Typer> typers; // the PC keyboard first (when open), then each controller typing
  std::vector<std::string> mute_names;   // the mute list's rows: everyone heard recently
  std::vector<bool> mute_on;
  Settings settings;
};
View view();

// ---- tests ----
// MELEE_TEST_CHAT (hidden runs only): steps split by ";" or "|", "<seconds after chat could first be
// used>:<what>[:<text>]", what = say (keyboard, everyone), team (keyboard, team), keys (types the text
// through the keyboard path, then Enter), mute (mutes the sender named, or "#<port>" the player at that
// port), burst (five lines at once: the limit). A controller's keyboard is driven by the input script
// itself (Z + DU, then the keys). MELEE_TEST_CHAT_OFF=1: this game does not offer chat (as a build
// without it). Every line shown is logged ("chat: ...").
void test_tick();
bool offered();                  // this game says it takes chat (MELEE_TEST_CHAT_OFF clears it)

}  // namespace chat

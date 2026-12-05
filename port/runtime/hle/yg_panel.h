// The lobby beta's YouGame page in the game (owner's pick NF4, 12-04): the panel beside the YouGame rows (friends with
// where they are, the rooms on two tabs (All | Friends' rooms), the chat with a join card), the players-online line at
// the top left and the party chip at the top right. Each is one image made here, in the game's own font (the DOL's
// text font, menu_label_art) with the disc's stock icons, in the launcher's purple; the menu draws them as quads
// (sourceport/game/shim/mu_yg_panel.inc). The data is the launcher's lobby (muLobbyView), so the game and the launcher
// show the same. Display only.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace yg_panel {
struct Friend { std::string name, where, code, room; int main = -1; bool in_match = false; };   // code: their YouGame code; room: the room they are in
struct Room { std::string name, code, host, line, card_line; int players = 0, size = 2; std::vector<int> members; bool by_friend = false, in_game = false; };
struct ChatLine { std::string tag, name, text; int channel = 0; };   // channel: 0 All, 1 Team, 2 Party, 3 a name
struct Member { std::string name; int main = -1; };
struct Player { std::string name, where, rank, code, room; int main = -1; bool in_match = false, is_friend = false; };   // NC3's rows
struct Model {
  bool known = false;
  int online = 0;
  std::vector<Friend> friends;
  std::vector<Room> rooms;          // every public room; the panel shows the tab's
  std::vector<ChatLine> chat;       // oldest first
  std::vector<Member> party;        // your room's members (the party until YouGame's parties are live)
  int party_size = 0;
  int tab = 0;                      // 0 All, 1 Friends' rooms
  int focus = -1;                   // the room under the cursor in the tab's list, -1 on the menu's rows
  bool show_cards = true, show_chat = true;   // Settings > Online > Online HUD
  int layout = 0;                   // 0 friends, rooms, chat (NF); 1 the YouGame style: Join bar, Lobbies, Chat (OJ1F)
  std::string join_text;            // the Join bar's typed line (area 5: the cursor is on the bar)
  int skin = 0;                     // the look: 0 Melee's (NF1 / NF3: dark plate, gold), 1 the launcher's purple (NF4 / NF6)
  bool plates = true;               // friends' faces: the select icon with its name plate, else the head alone (C2)
  std::vector<Player> players;      // every player online, friends first (NC3)
  int pick = 0;                     // the player under the cursor in that list
  int area = 0;                     // where the cursor is: 0 the menu's rows, 1 the friends, 2 the rooms, 3 the players list,
                                    // 4 the players-online line (A opens the list)
  float spin = 0;                   // the carousel: the friend in front (any real number; it wraps around the friends)
};
// A GX RGBA8 image (4x4 texel tiles, 64 bytes: 16 AR pairs then 16 GB pairs).
struct Image { int w = 0, h = 0; std::vector<uint8_t> gx; };
// The rooms the tab shows, in order (indices into model.rooms).
std::vector<int> tab_rooms(const Model& model);
// Empty images when the disc has no font.
Image panel(const Model& model);       // NF's panel: 492 x 700; with layout 1 OJ1F's, 492 x 596 (400 x 484 in the mockup)
Image top_line(const Model& model);    // "128 playing . 3 friends online": 448 x 40 at (49, 30)
Image party_chip(const Model& model);  // "Party" with the members and the open places: 372 x 56 at (1012, 26)
// The friends carousel (owner's pick C2, the Ring, endless): with more than three friends the panel's friends row is
// this picture, 492 x 116 over the panel's texels 39..155, made again each frame while it turns. Empty with three or fewer.
// NC3: every player online, friends first (424 x 464, at (104, 234) of a 1440 x 1080 capture), while area is 3.
Image players_list(const Model& model);
bool carousel_on(const Model& model);
Image carousel(const Model& model);
// The friend in front of the carousel (wrapped), or -1.
int carousel_front(const Model& model);
// The model from muLobbyView's JSON (the launcher's), keeping tab and focus.
void read_view(const std::string& json, Model* model);
}  // namespace yg_panel

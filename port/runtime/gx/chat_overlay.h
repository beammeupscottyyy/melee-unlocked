// Chat on screen (hle/chat.h), drawn in the game's own font and plates: on the online select under the
// player's name (or in the bar beside the picture when several play on this PC), in a match in the
// bottom-right corner of a 1v1 (the bar beside the picture, or the top right, when the HUD fills the
// bottom), with the input line, the controller keyboards, the emoji and fighter picker and the mute list.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <string>

namespace chat_overlay {

struct Frame {
  float display_w = 0, display_h = 0;
  float game_x0 = 0, game_y0 = 0, game_x1 = 0, game_y1 = 0;   // the picture's 4:3 area on screen
  bool css = false;          // the online character select is on screen
  bool css_user_block = true;   // it shows the "User <name>" block (Slippi's selects; YouGame's have none)
  bool ranked = false;       // Ranked's select (its rank block sits under the name)
  bool six_doors = false;
  int menu_door = -1, menu_row = 0; bool menu_host = false;   // KP2's door menu, while open    // that select has six doors (a six-seat room): the doors' overlays place by six
  bool many_doors = false;   // Melee's 4-door select (the Friends lobby): no place under a name
  std::string user_name;     // a YouGame select: the signed-in name, drawn as Slippi's "User" block
  bool in_match = false;     // a match is on screen
  bool wide = false;         // True 16:9: the picture is widened; the select's pieces keep their place from its middle
  double time = 0;           // seconds, for the caret's blink
  // Each port's P1-P4 tag over its fighter, in Melee's 640x480 screen units (the speech bubbles).
  struct Tag { bool on = false; float x = 0, y = 0; } tags[4];
};
void frame(const Frame& f);
// The Friends lobby's select: a voice icon on the door of each player with voice on (VM1 badge or VM2 mic chip).
void door_voice_icons(const Frame& f);
void door_menu(const Frame& f);   // KP2: Message / Promote / Kick on another person's door

}  // namespace chat_overlay

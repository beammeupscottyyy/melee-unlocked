// The lobby beta's YouGame page, host side (owner's pick NF4, 12-04): the state behind the panel images (yg_panel.h).
// The menu polls it every frame while YouGame's page shows (CMD_YOUGAME_MENU 0x70..0x74, mu_yg_panel.inc); it asks
// the launcher for its lobby every 3 s on a worker, adds the game's own chat, and remakes the images on a change.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "yg_panel.h"
#include <cstdint>

namespace yg_page {
bool on();                          // the lobby beta (host::lobby_beta) with a launcher to ask
uint32_t poll();                    // once a frame while the page shows: the images' serial (0: none yet)
const yg_panel::Image& image(int which);   // 0 the panel, 1 the players-online line, 2 the party chip (empty: none)
void tab(int to);                   // 0 All, 1 Friends' rooms; -1 the other one
// The cursor in the room list: -1 back on the menu's rows; `step` moves it (clamped). Returns the focus now.
int focus_set(int focus);
int focus_step(int step);
int focus();
int rooms_shown();                  // rooms in the tab
// The cursor's area (0 the menu's rows, 1 the friends, 2 the rooms) and the moves inside the panel (yg_panel C2 carousel):
// enter (X) goes to the friends when there are any, else the rooms; up and down between them; left and right turn the
// carousel (endless). Returns the area now.
int area();
int panel_enter();
int panel_up();
int panel_down();
void panel_turn(int step);
uint32_t carousel_serial();         // changes whenever the carousel picture does (each frame while it turns)
// A on the friend in front: their game first (joining the room they are in, whose host puts you in at the next match;
// a match in progress is watched once YouGame lets rooms be watched), else their own room by their code.
bool join_friend();
bool players_open();                // A on the players-online line: the list (NC3)
bool players_close();               // B in it: back to the line
bool join_player();                 // A in it: that player's game
bool join_focus();                  // A on a room: the typed-code route into it (slippi::online::join_friends_typed)
void closed();                      // the page went away: the worker stops asking
int layout();                       // 0 friends, rooms, chat; 1 the YouGame style (Join bar, lobbies, chat)
bool join_typed();                  // the Join bar's line: joins that name, code or link
bool join_typed_pending();          // Enter was pressed on the Join bar
// The mouse on the page (Beta, owner 12-04): the pointer at a place of a 1440 x 1080 capture (have: the hand shows),
// whether it moved since the last frame, and its clicks and wheel notches (+ Up). Hover moves the cursor, a click
// joins or turns the carousel or switches the tab, the wheel turns or scrolls. What the page did not take is left
// for the menu's own rows (as its A, B, Up and Down); sound: 1 move, 2 forward, 3 back; joined: the area joined from.
struct MouseResult { int sound = 0, joined = -1, left = 0, right = 0, wheel = 0; };
MouseResult mouse(float cx, float cy, bool have, bool moved, int left, int right, int wheel);
}  // namespace yg_page

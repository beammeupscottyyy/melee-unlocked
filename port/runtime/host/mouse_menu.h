// The mouse in Melee's menus, under the Beta lobby switch (owner 12-04: "full mouse control"). Outside a match only:
// the pointer is Melee's own character select hand (from the player's disc, as the launcher's), the left button is A,
// the right button is B and the wheel is Up / Down. The YouGame page takes the pointer itself (hover, click to join,
// wheel to turn the friends carousel); every other menu gets the presses on the first controller, one step upstream of
// the game, as a controller's own press. Any controller input hides the hand until the mouse moves again.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <vector>

namespace host { struct PadState; }

namespace host::mouse_menu {

bool on();                                   // the Beta switch is on (MELEE_LOBBY_BETA=1)
// The window's messages, client pixels. Window thread.
void on_move(int x, int y);
void on_button(int which);                   // 0 left (A), 1 right (B)
void on_wheel(int notches);                  // + away from the player (Up)
void on_client_size(int w, int h);
// The game's picture inside the window (client pixels), from the overlay each frame; without it the picture is taken
// as centred and as tall as the window.
void set_game_rect(float x0, float y0, float x1, float y1);
// Where the pointer is, in a 1440 x 1080 capture of the game's 4:3 picture (centred on x 720, scaled by the height,
// so the menus' places hold in widescreen too). False while the hand is hidden.
bool pointer(float* cx, float* cy);
// The pointer moved since the last call (the YouGame page hovers only then, so a controller keeps its cursor).
bool moved();
bool hand_shown();                           // the window shows the hand now (outside a match, after the mouse moved)
// What the mouse did since the last take: the YouGame page's share while it shows.
struct Events { int left = 0, right = 0, wheel = 0; };
Events take();
void page_polled();                          // the YouGame page drew this frame: it takes the events itself
// Once a game poll, after the controllers were read: hides the hand on controller input, and presses what the mouse
// asked on the first controller (outside a match and the YouGame page).
void apply(PadState out[4]);
// The hand for WM_SETCURSOR (pose 0 pointing, 1 grab while held, 2 open over something to click); null when the disc
// has no hand (the arrow shows).
void* cursor(int pose);
// The hand's picture (straight alpha ARGB, top row first) for a pointer `height` pixels tall, and its fingertip.
struct HandImage { int w = 0, h = 0, hot_x = 0, hot_y = 0; std::vector<uint32_t> argb; };
bool hand_image(int pose, int height, HandImage* out);
int hand_height();                           // the pointer's height for the window now

}  // namespace host::mouse_menu

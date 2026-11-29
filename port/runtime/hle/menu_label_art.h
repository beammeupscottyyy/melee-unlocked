// Online menu row labels made at run time (the Lobbies page, owner 11-29: lobby names on the menu's own plates).
// The same image the baked rows use (sourceport/game/shim/mu_menu_label_art.h: GX IA4, 176x30 in a 176x32 buffer,
// 8x4 texel tiles, alpha in the high nibble), lettered with the game's own font from the DOL (the table the
// pause menus read, practice_menu.cpp font_load): white letters with a dark rim, which the plate's material tints
// as it does the baked words. Display only.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace menu_label_art {
constexpr int kWidth = 176, kHeight = 30, kBytes = 176 * 32;
// The label for `text` (ASCII; others drawn as spaces), shrunk to fit the width. Empty when the disc has no font.
// left_margin: 0 centres the word; above 0 it starts that many texels in (room for the host's icon on the plate).
std::vector<uint8_t> make(const std::string& text, int left_margin = 0);
// A heading word for the online menu's title quad: GX I4 168x28 (rows padded to 32, 8x8 tiles, high nibble first),
// the game's font slanted and heavier like the menu's own headings. Empty when the disc has no font.
std::vector<uint8_t> make_heading(const std::string& text);
}

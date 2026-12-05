// The lobby beta's YouGame page images (yg_panel.h). Layout measured from the owner's pick NF4 (mockup display pixels
// times 1.613, the panel's 305 display pixels to its 492 texels): Friends (three faces with where they are), Rooms with
// the L / R tabs and up to three room cards (compact rows past three), Chat with the newest lines and a join card.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "yg_panel.h"
#include "menu_label_art.h"
#include "../host/cosmetic_mods.h"
#include "../host/host.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>

namespace yg_panel {
namespace {
struct RGBA { float r, g, b, a; };
RGBA rgb(int hex, float a = 1.0f) { return {((hex >> 16) & 255) / 255.0f, ((hex >> 8) & 255) / 255.0f, (hex & 255) / 255.0f, a}; }
// NF4, measured on the owner's mockup pixel by pixel (12-04): panel #362960 to #221b3d with a #776ad4 edge; room cards
// flat #3a2c66 with a 2 px #8f80ff border; the join card #4e3c8c with the same border and a #5a4ea4 line inside its top;
// pills #8a7bff; dividers #6154b1; gold headers; green counts and rooms, orange matches.
// These are the purple look (skin 1). The default look (skin 0, owner 12-04: "this one looks better") is NF1 / NF3,
// Melee's own: a dark plate (14, 12, 24 at 228) with a white edge, gold headers, the warm highlight (255, 196, 80),
// room cards (34, 26, 16) edged (150, 110, 50), the join card (70, 46, 10) with an orange Join (255, 144, 0), from
// the mockups' generator (friends-mockups/nb4final.py STY[1]). use_skin() sets the set a picture is drawn with.
RGBA kTop = rgb(0x362960), kBottom = rgb(0x221B3D), kEdge = rgb(0x776AD4), kPill = rgb(0x8A7BFF), kGold = rgb(0xFFC83C),
     kWhite = rgb(0xFFFFFF), kSoft = rgb(0xD2CBF0), kDim = rgb(0x9A94B8), kRow = rgb(0x3A2C66), kRowEdge = rgb(0x8F80FF),
     kRowInner = rgb(0x4C3D89), kCard = rgb(0x4E3C8C), kCardLine = rgb(0x5A4EA4), kDivider = rgb(0x6154B1), kPillText = rgb(0x9D8FFF),
     kMenus = rgb(0xD8D4E8), kHot = rgb(0x4E3C8C),
     kGreen = rgb(0x7FE08C), kAmber = rgb(0xFFA94D), kPink = rgb(0xFF7C9C), kBlue = rgb(0x7CB8FF), kRoomName = rgb(0x7FE08C),
     kPillOn = rgb(0xFFFFFF), kCardEdge = rgb(0x8F80FF), kJoin = rgb(0x8A7BFF), kJoinText = rgb(0xFFFFFF), kHotText = rgb(0xFFFFFF),
     kHotInfo = rgb(0xFFFFFF);
void use_skin(int skin) {
  if (skin == 1) {
    kTop = rgb(0x362960); kBottom = rgb(0x221B3D); kEdge = rgb(0x776AD4); kPill = rgb(0x8A7BFF); kGold = rgb(0xFFC83C);
    kSoft = rgb(0xD2CBF0); kDim = rgb(0x9A94B8); kRow = rgb(0x3A2C66); kRowEdge = rgb(0x8F80FF); kRowInner = rgb(0x4C3D89);
    kCard = rgb(0x4E3C8C); kCardLine = rgb(0x5A4EA4); kDivider = rgb(0x6154B1); kPillText = rgb(0x9D8FFF); kMenus = rgb(0xD8D4E8);
    kHot = rgb(0x4E3C8C); kGreen = rgb(0x7FE08C); kAmber = rgb(0xFFA94D); kPink = rgb(0xFF7C9C);
    kPillOn = rgb(0xFFFFFF); kCardEdge = rgb(0x8F80FF); kJoin = rgb(0x8A7BFF); kJoinText = rgb(0xFFFFFF); kHotText = rgb(0xFFFFFF);
    kHotInfo = rgb(0xFFFFFF);
    return;
  }
  kTop = kBottom = rgb(0x0E0C18, 228 / 255.0f); kEdge = rgb(0xECECF0); kPill = rgb(0xFFC450); kGold = rgb(0xF6CE5C);
  kSoft = rgb(0xC8BEFF); kDim = rgb(0xAAAAB9); kRow = rgb(0x221A10); kRowEdge = rgb(0x966E32); kRowInner = rgb(0x221A10);
  kCard = rgb(0x462E0A); kCardLine = rgb(0x462E0A); kDivider = rgb(0x5A566E); kPillText = rgb(0xFFC450); kMenus = rgb(0xC8C8D2);
  kHot = rgb(0x221A10); kGreen = rgb(0x96E696); kAmber = rgb(0xFFBE5A); kPink = rgb(0xFF6E6E);
  kPillOn = rgb(0x140C06); kCardEdge = rgb(0xFFC450); kJoin = rgb(0xFF9000); kJoinText = rgb(0x140C06); kHotText = rgb(0x140C06);
  kHotInfo = rgb(0x3C1E00);
}

struct Canvas {
  int w, h; std::vector<RGBA> px;
  Canvas(int w_, int h_) : w(w_), h(h_), px((size_t)w_ * h_, RGBA{0, 0, 0, 0}) {}
  void blend(int x, int y, RGBA c, float cover) {
    if (x < 0 || y < 0 || x >= w || y >= h || cover <= 0) return;
    const float a = std::min(1.0f, c.a * cover);
    RGBA& d = px[(size_t)y * w + x];
    const float out = a + d.a * (1 - a);
    if (out <= 0) return;
    d.r = (c.r * a + d.r * d.a * (1 - a)) / out; d.g = (c.g * a + d.g * d.a * (1 - a)) / out; d.b = (c.b * a + d.b * d.a * (1 - a)) / out;
    d.a = out;
  }
};
// Coverage of a rounded box at a pixel (1 inside, a soft edge of one pixel).
float rbox(float x, float y, float bx, float by, float bw, float bh, float r) {
  const float cx = std::clamp(x, bx + r, bx + bw - r), cy = std::clamp(y, by + r, by + bh - r);
  const float d = std::hypot(x - cx, y - cy) - r;
  return std::clamp(0.5f - d, 0.0f, 1.0f);
}
void fill_box(Canvas& c, float bx, float by, float bw, float bh, float r, RGBA top, RGBA bottom) {
  for (int y = std::max(0, (int)by); y < std::min(c.h, (int)std::ceil(by + bh)); ++y) {
    const float t = bh > 1 ? std::clamp((y + 0.5f - by) / bh, 0.0f, 1.0f) : 0.0f;
    const RGBA col{top.r + (bottom.r - top.r) * t, top.g + (bottom.g - top.g) * t, top.b + (bottom.b - top.b) * t, top.a + (bottom.a - top.a) * t};
    for (int x = std::max(0, (int)bx); x < std::min(c.w, (int)std::ceil(bx + bw)); ++x) c.blend(x, y, col, rbox(x + 0.5f, y + 0.5f, bx, by, bw, bh, r));
  }
}
void fill_box(Canvas& c, float bx, float by, float bw, float bh, float r, RGBA col) { fill_box(c, bx, by, bw, bh, r, col, col); }
void line_box(Canvas& c, float bx, float by, float bw, float bh, float r, float t, RGBA col) {
  for (int y = std::max(0, (int)by - 1); y < std::min(c.h, (int)std::ceil(by + bh) + 1); ++y)
    for (int x = std::max(0, (int)bx - 1); x < std::min(c.w, (int)std::ceil(bx + bw) + 1); ++x) {
      const float outer = rbox(x + 0.5f, y + 0.5f, bx, by, bw, bh, r), inner = rbox(x + 0.5f, y + 0.5f, bx + t, by + t, bw - 2 * t, bh - 2 * t, std::max(0.0f, r - t));
      c.blend(x, y, col, outer - inner);
    }
}
void hline(Canvas& c, float x, float y, float w, RGBA col) { for (int i = (int)x; i < (int)(x + w); ++i) c.blend(i, (int)y, col, 1.0f); }
void disc(Canvas& c, float cx, float cy, float d, RGBA col) { fill_box(c, cx - d / 2, cy - d / 2, d, d, d / 2, col); }

// ---- text in the game's font: `cell` pixels a 32-texel cell, from its top-left, a soft dark shadow under it
std::string ascii(const std::string& s) { std::string o; for (unsigned char ch : s) o += ch >= 32 && ch < 127 ? (char)ch : ' '; return o; }
float text_w(const std::string& s0, float cell) { float w = 0; for (char ch : ascii(s0)) w += menu_label_art::advance_of(ch); return w * cell / 32.0f; }
std::string fit(const std::string& s0, float cell, float maxw) {
  std::string s = ascii(s0);
  if (maxw <= 0 || text_w(s, cell) <= maxw) return s;
  while (!s.empty() && text_w(s + "..", cell) > maxw) s.pop_back();
  return s + "..";
}
float text(Canvas& c, const std::string& s0, float x, float y, float cell, RGBA col, float maxw = 0, bool right = false) {
  const std::string s = fit(s0, cell, maxw);
  const float k = cell / 32.0f, w = text_w(s, cell);
  if (right) x -= w;
  for (int pass = 0; pass < 2; ++pass) {   // the shadow, then the letters
    const float ox = pass == 0 ? std::max(1.0f, cell / 22.0f) : 0, oy = ox;
    const RGBA ink = pass == 0 ? RGBA{0.05f, 0.03f, 0.12f, 0.55f * col.a} : col;
    float pen = x;
    for (char ch : s) {
      if (ch != ' ') {
        const float gx0 = pen - menu_label_art::left_of(ch) * k + ox, gy0 = y + oy;
        for (int py = std::max(0, (int)gy0); py < std::min(c.h, (int)(gy0 + cell) + 1); ++py)
          for (int qx = std::max(0, (int)gx0); qx < std::min(c.w, (int)(gx0 + cell) + 1); ++qx) {
            float a = 0;
            for (int sy = 0; sy < 2; ++sy) for (int sx = 0; sx < 2; ++sx)
              a += menu_label_art::coverage(ch, (qx + 0.25f + 0.5f * sx - gx0) / k, (py + 0.25f + 0.5f * sy - gy0) / k);
            c.blend(qx, py, ink, std::min(1.0f, a / 4.0f * 1.15f));
          }
      }
      pen += menu_label_art::advance_of(ch) * k;
    }
  }
  return w;
}

// ---- stock icons from the disc (24 x 24), scaled into a square
std::mutex g_icon_mutex;
std::map<int, std::vector<uint8_t>> g_icons;   // empty: none on this disc
const std::vector<uint8_t>& icon_of(int main) {
  std::lock_guard<std::mutex> lock(g_icon_mutex);
  auto it = g_icons.find(main);
  if (it != g_icons.end()) return it->second;
  std::vector<uint8_t> rgba; int w = 0, h = 0;
  if (main < 0 || main > 25 || !host::cosmetics::standard_stock_icon(main, 0, &rgba, &w, &h) || w != 24 || h != 24 || rgba.size() < 24u * 24u * 4u) rgba.clear();
  return g_icons[main] = rgba;
}
void stock(Canvas& c, int main, float x, float y, float side, const std::string& name) {
  const std::vector<uint8_t>& p = main >= 0 ? icon_of(main) : std::vector<uint8_t>();
  if (p.empty()) {   // no icon: the name's first letter on a disc, as the launcher draws it
    disc(c, x + side / 2, y + side / 2, side, kPill);
    const std::string l = name.empty() ? std::string("?") : std::string(1, (char)std::toupper((unsigned char)name[0]));
    const float cell = side * 0.72f;
    text(c, l, x + (side - text_w(l, cell)) / 2, y + side * 0.16f, cell, kWhite);
    return;
  }
  for (int py = std::max(0, (int)y); py < std::min(c.h, (int)(y + side)); ++py)
    for (int qx = std::max(0, (int)x); qx < std::min(c.w, (int)(x + side)); ++qx) {
      const float u = (qx + 0.5f - x) / side * 24 - 0.5f, v = (py + 0.5f - y) / side * 24 - 0.5f;
      const int u0 = std::clamp((int)std::floor(u), 0, 23), v0 = std::clamp((int)std::floor(v), 0, 23), u1 = std::min(23, u0 + 1), v1 = std::min(23, v0 + 1);
      const float fu = std::clamp(u - u0, 0.0f, 1.0f), fv = std::clamp(v - v0, 0.0f, 1.0f);
      float ch[4];
      for (int k = 0; k < 4; ++k) {
        auto at = [&](int a, int b) { return p[((size_t)b * 24 + a) * 4 + k] / 255.0f; };
        ch[k] = at(u0, v0) * (1 - fu) * (1 - fv) + at(u1, v0) * fu * (1 - fv) + at(u0, v1) * (1 - fu) * fv + at(u1, v1) * fu * fv;
      }
      c.blend(qx, py, RGBA{ch[0], ch[1], ch[2], 1.0f}, ch[3]);
    }
}

// ---- the character select's own icons (the head with its name strip, 64 x 56), from the player's disc
// MnSlChr.usd holds them as CI8 images with RGB5A3 palettes; the first 25 of that size, in file order, are the grid's
// icons (Mario .. Dr. Mario; Sheik shares Zelda's). A disc that differs (fewer than 25) keeps the stock icons.
std::mutex g_css_mutex;
bool g_css_tried = false;
std::vector<std::vector<uint8_t>> g_css;   // 25 RGBA images, 64 x 56, rows from the top
uint32_t be32v(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
uint16_t be16v(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
void css_load() {
  g_css_tried = true;
  uint32_t off = 0, size = 0;
  if (!host::disc_find_file("MnSlChr.usd", &off, &size) || size < 0x40 || size > 16u << 20) return;
  std::vector<uint8_t> file(size);
  if (!host::disc_read(off, file.data(), size)) return;
  const uint8_t* body = file.data() + 0x20;
  const uint32_t dsz = std::min<uint32_t>(be32v(file.data() + 4), size - 0x20);
  std::vector<std::pair<uint32_t, uint32_t>> descs;   // (image desc offset, pixels offset)
  for (uint32_t o = 0; o + 12 <= dsz; o += 4) {
    const uint32_t px = be32v(body + o);
    if (px % 32 == 0 && px > 0 && px + 64 * 56 <= dsz && be16v(body + o + 4) == 64 && be16v(body + o + 6) == 56 && be32v(body + o + 8) == 9)
      descs.push_back({o, px});
  }
  if (descs.size() < 25) return;
  std::map<uint32_t, uint32_t> tlut;   // image desc -> its palette desc (a texture object holds both, side by side)
  std::map<uint32_t, bool> want;
  for (const auto& d : descs) want[d.first] = true;
  for (uint32_t t = 0; t + 8 <= dsz; t += 4) {
    const uint32_t v = be32v(body + t);
    if (want.count(v) && !tlut.count(v)) { const uint32_t q = be32v(body + t + 4); if (q > 0 && q + 14 <= dsz) tlut[v] = q; }
  }
  auto c5 = [](uint32_t v, int bits) { return (uint8_t)(v * 255 / ((1u << bits) - 1)); };
  std::vector<std::vector<uint8_t>> out;
  for (const auto& d : descs) {
    if (out.size() == 25) break;
    const auto it = tlut.find(d.first);
    if (it == tlut.end()) continue;
    const uint32_t pal = be32v(body + it->second), fmt = be32v(body + it->second + 4);
    const uint16_t count = be16v(body + it->second + 12);
    if (fmt != 2 || count == 0 || pal + 2u * count > dsz) continue;   // RGB5A3
    std::vector<uint8_t> rgba(64 * 56 * 4, 0);
    size_t at = d.second;
    for (int ty = 0; ty < 56; ty += 4)
      for (int tx = 0; tx < 64; tx += 8)
        for (int y = 0; y < 4; ++y)
          for (int x = 0; x < 8; ++x) {
            const uint8_t idx = body[at++];
            if (idx >= count) continue;
            const uint16_t v = be16v(body + pal + 2 * idx);
            uint8_t* o = &rgba[((size_t)(ty + y) * 64 + tx + x) * 4];
            if (v & 0x8000) { o[0] = c5((v >> 10) & 31, 5); o[1] = c5((v >> 5) & 31, 5); o[2] = c5(v & 31, 5); o[3] = 255; }
            else { o[0] = (uint8_t)(((v >> 8) & 15) * 17); o[1] = (uint8_t)(((v >> 4) & 15) * 17); o[2] = (uint8_t)((v & 15) * 17); o[3] = c5((v >> 12) & 7, 3); }
          }
    out.push_back(std::move(rgba));
  }
  if (out.size() == 25) g_css = std::move(out);
}
// The grid's order (Mario, Luigi, Bowser, Peach, Yoshi, DK, Falcon, Fox, Ness, ICs, Kirby, Samus, Zelda, Link, Pikachu,
// Jigglypuff, Mewtwo, G&W, Marth, Roy, Pichu, Young Link, Falco, Ganondorf, Dr. Mario) for each character number.
const int kCssOf[26] = {6, 5, 7, 17, 10, 2, 13, 1, 0, 18, 16, 8, 3, 14, 9, 15, 11, 4, 12, 12, 22, 21, 24, 19, 20, 23};
// The select icon of `main` in a box (64:56) at x, y, w wide; false when this disc has none (draw the stock icon then).
bool css_icon(Canvas& c, int main, float x, float y, float w) {
  const std::vector<uint8_t>* p = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_css_mutex);
    if (!g_css_tried) css_load();
    if (main >= 0 && main < 26 && !g_css.empty()) p = &g_css[kCssOf[main]];
  }
  if (!p) return false;
  const float h = w * 56.0f / 64.0f;
  for (int py = std::max(0, (int)y); py < std::min(c.h, (int)std::ceil(y + h)); ++py)
    for (int qx = std::max(0, (int)x); qx < std::min(c.w, (int)std::ceil(x + w)); ++qx) {
      const float u = (qx + 0.5f - x) / w * 64 - 0.5f, v = (py + 0.5f - y) / h * 56 - 0.5f;
      const int u0 = std::clamp((int)std::floor(u), 0, 63), v0 = std::clamp((int)std::floor(v), 0, 55), u1 = std::min(63, u0 + 1), v1 = std::min(55, v0 + 1);
      const float fu = std::clamp(u - u0, 0.0f, 1.0f), fv = std::clamp(v - v0, 0.0f, 1.0f);
      float ch[4];
      for (int k = 0; k < 4; ++k) {
        auto at = [&](int a, int b) { return (*p)[((size_t)b * 64 + a) * 4 + k] / 255.0f; };
        ch[k] = at(u0, v0) * (1 - fu) * (1 - fv) + at(u1, v0) * fu * (1 - fv) + at(u0, v1) * (1 - fu) * fv + at(u1, v1) * fu * fv;
      }
      c.blend(qx, py, RGBA{ch[0], ch[1], ch[2], 1.0f}, ch[3]);
    }
  return true;
}
// A face: the select icon when the disc has the grid, else the stock icon (square, centred in the box).
void face(Canvas& c, int main, float x, float y, float w, const std::string& name) {
  if (css_icon(c, main, x, y, w)) return;
  const float h = w * 56.0f / 64.0f, s = std::min(w, h);
  stock(c, main, x + (w - s) / 2, y + (h - s) / 2, s, name);
}
// A friend's face in a w x h box: the select icon with its name plate (Settings, on by default), else the head alone
// at 78% of the box's short side, as the owner's C2 mockup draws it (carousel1204.py card()).
void friend_face(Canvas& c, int main, float x, float y, float w, float h, const std::string& name, bool plates) {
  if (plates) { face(c, main, x, y + (h - w * 56.0f / 64.0f) / 2, w, name); return; }
  const float s = std::min(w, h) * 0.78f;
  stock(c, main, x + (w - s) / 2, y + (h - s) / 2, s, name);
}


Image to_gx(const Canvas& c) {
  Image out; out.w = c.w; out.h = c.h; out.gx.assign((size_t)c.w * c.h * 4, 0);
  const int tiles_x = c.w / 4;
  for (int y = 0; y < c.h; ++y)
    for (int x = 0; x < c.w; ++x) {
      const RGBA& p = c.px[(size_t)y * c.w + x];
      auto b = [](float v) { return (uint8_t)std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f); };
      uint8_t* t = &out.gx[((size_t)(y / 4) * tiles_x + x / 4) * 64];
      const int at = (y % 4) * 4 + x % 4;
      t[at * 2] = b(p.a); t[at * 2 + 1] = b(p.r); t[32 + at * 2] = b(p.g); t[32 + at * 2 + 1] = b(p.b);
    }
  return out;
}
RGBA channel_colour(int channel) { return channel == 2 ? kGreen : channel == 1 ? kBlue : channel == 3 ? kAmber : kSoft; }
}  // namespace

std::vector<int> tab_rooms(const Model& m) {
  std::vector<int> out;
  for (int i = 0; i < (int)m.rooms.size(); ++i) if (m.tab == 0 || m.rooms[i].by_friend) out.push_back(i);
  return out;
}


namespace {
// A rule word's colour, as the launcher's rooms and the owner's OM5R / OJ mockups colour them: the mode purple, seats and
// formats cyan, 20XX orange, items green, tap jump blue, stocks pink.
RGBA rule_colour(const std::string& w0) {
  std::string w; for (char ch : w0) w += (char)std::tolower((unsigned char)ch);
  auto has = [&](const char* t) { return w.find(t) != std::string::npos; };
  if (has("20xx")) return rgb(0xFFB35C);
  if (has("item")) return rgb(0x8FE39C);
  if (has("tap")) return rgb(0x8FB4FF);
  if (has("stock")) return rgb(0xFF9EC4);
  if (has("seat") || has("bo3") || has("bo5") || has("best of") || has("triples") || has("winner") || has("turns")) return rgb(0x7FE0E8);
  return rgb(0xC9A8FF);
}
// OJ1F / OJ2F (owner 12-04, "YouGame style: one screen, lobby list + chat"), from its generator's numbers
// (friends-mockups/onemenu1204.py oj1fit: a 400 x 484 panel; here 1.23 times that): the Join bar on top, the lobbies
// (four, each with its rules in colour), the chat under them.
Image panel_oj(const Model& m) {
  use_skin(0);
  const float k = 492.0f / 400.0f, f = 1.15f;   // places, and the font's cell for the mockup's sizes
  Canvas c(492, 596);
  fill_box(c, 0, 0, 492, 596, 12 * k, rgb(0x0E0C18, 240 / 255.0f));
  line_box(c, 0, 0, 492, 596, 12 * k, 3 * k * 0.8f, rgb(0xECECF0));
  const RGBA warm = rgb(0xFFC450), gold = rgb(0xF8D81C);
  {   // the Join bar
    const bool on = m.area == 5;
    const float x0 = 6 * k, y0 = 6 * k, w = 492 - 12 * k, h = 40 * k;
    fill_box(c, x0, y0, w, h, 8 * k, on ? rgb(0x3C280C) : rgb(0x1E1814));
    line_box(c, x0, y0, w, h, 8 * k, 2 * k, warm);
    text(c, "Join", x0 + 12 * k, y0 + 8 * k, 22 * f, warm);
    const float tx = x0 + 72 * k;
    if (!m.join_text.empty() || on) {
      const std::string shown = fit(m.join_text, 18 * f, w - 72 * k - 30 * k);
      const float tw = text(c, shown, tx, y0 + 10 * k, 18 * f, kWhite);
      if (on) fill_box(c, tx + tw + 3 * k, y0 + 30 * k, 14 * k, 2 * k, 0, kWhite);   // the caret
    } else text(c, "name, code or invite link", tx, y0 + 11 * k, 16 * f, rgb(0xB4AA96), w - 72 * k - 12 * k);
  }
  const float L = 14 * k, R = 492 - 14 * k;
  float y = 50 * k;
  text(c, "Lobbies", L, y + 10 * k, 24 * f, gold);
  {
    const std::string n = m.known ? std::to_string(m.rooms.size()) + " open" : std::string("...");
    text(c, n, R, y + 16 * k, 14 * f, rgb(0xBEBEC8), 0, true);
  }
  y += 46 * k;
  const std::vector<int> list = tab_rooms(m);
  const float rh = 48 * k;
  const int shown = std::min<int>((int)list.size(), 4);
  const int first = m.focus >= shown ? m.focus - shown + 1 : 0;
  if (list.empty()) text(c, m.known ? "No lobbies open right now." : "Connecting to YouGame...", L + 4, y + 14 * k, 16 * f, kDim);
  for (int i = 0; i < shown && first + i < (int)list.size(); ++i) {
    const Room& r = m.rooms[list[first + i]];
    const bool hot = m.area == 2 && first + i == m.focus;
    const float ry = y + i * rh;
    fill_box(c, 8 * k, ry, 492 - 16 * k, rh - 6 * k, 6 * k, rgb(0x1A1622));
    line_box(c, 8 * k, ry, 492 - 16 * k, rh - 6 * k, 6 * k, 2 * k, hot ? warm : rgb(0x46425A));
    const std::string count = std::to_string(r.players) + "/" + std::to_string(r.size);
    const float cw = text_w(count, 17 * f);
    text(c, r.name, 18 * k, ry + 3 * k, 18 * f, kWhite, 492 - 36 * k - cw - 10 * k);
    text(c, count, 492 - 18 * k, ry + 4 * k, 17 * f, r.players >= r.size || r.in_game ? rgb(0xFFBE5A) : rgb(0x96E696), 0, true);
    // its rules, each word in its colour, a grey dot between
    float xx = 18 * k;
    std::string rest = r.line;
    for (int n = 0; !rest.empty() && xx < 492 - 60 * k; ++n) {
      const size_t at = rest.find(" . ");
      const std::string word = rest.substr(0, at);
      rest = at == std::string::npos ? std::string() : rest.substr(at + 3);
      if (word.empty()) continue;
      if (n) { text(c, ".", xx, ry + 24 * k, 13 * f, rgb(0x9696A0)); xx += 12 * k; }
      xx += text(c, word, xx, ry + 24 * k, 13 * f, rule_colour(word), 492 - 18 * k - xx) + 6 * k;
    }
  }
  const float chat_top = 298 * k;
  hline(c, 8 * k, chat_top, 492 - 16 * k, rgb(0x787887));
  text(c, "Chat", 12 * k, chat_top + 12 * k, 20 * f, gold);
  float ly = chat_top + 40 * k;
  const int max_lines = 5;
  const int from = !m.show_chat ? (int)m.chat.size() : std::max(0, (int)m.chat.size() - max_lines);
  for (int i = from; i < (int)m.chat.size(); ++i) {
    const ChatLine& l = m.chat[i];
    float x = 12 * k;
    x += text(c, "[" + l.tag + "] ", x, ly, 15 * f, l.channel == 2 ? rgb(0x78E678) : kWhite);
    if (!l.name.empty()) x += text(c, l.name + ": ", x, ly, 15 * f, rgb(0xFF6E6E));
    text(c, l.text, x, ly, 15 * f, kWhite, 492 - 12 * k - x);
    ly += 22 * k;
  }
  if (m.show_chat && m.chat.empty()) text(c, "Say hi: Y or Enter opens the chat.", 12 * k, ly, 15 * f, kDim);
  hline(c, 10 * k, 596 - 30 * k, 492 - 20 * k, rgb(0x787887));
  text(c, "Y / Enter: chat", 12 * k, 596 - 26 * k, 14 * f, rgb(0xAAAAB9));
  return to_gx(c);
}
}  // namespace

Image panel(const Model& m) {
  if (!menu_label_art::font_ready()) return {};
  if (m.layout == 1) return panel_oj(m);
  use_skin(m.skin);
  Canvas c(492, 700);
  // NF4's panel is 450 x 637 pixels; this picture 492 x 700: every place measured there, scaled here.
  auto X = [](float v) { return v * 492.0f / 450.0f; };
  auto Y = [](float v) { return v * 700.0f / 637.0f; };
  fill_box(c, 0, 0, 492, 700, 10, kTop, kBottom);
  line_box(c, 0, 0, 492, 700, 10, 2.5f, kEdge);
  const float L = X(15), R = X(434);
  // ---- Friends: three faces in frames the colour of where they are, the name, then where
  text(c, "Friends", L, Y(13), 24.5f, kGold);
  text(c, std::to_string(m.friends.size()) + " online", R, Y(17), 17, kGreen, 0, true);
  if (!m.known) text(c, "Connecting to YouGame...", L + 4, Y(62), 19, kDim);
  else if (m.friends.empty()) text(c, "No friends online right now.", L + 4, Y(62), 19, kDim);
  const float cols[3] = {X(85), X(225), X(364)};
  for (int i = 0; i < (int)m.friends.size() && i < 3 && !carousel_on(m); ++i) {
    const Friend& f = m.friends[i];
    const bool menus = f.where == "Menus" || f.where.empty();
    const RGBA where_col = f.in_match ? kAmber : menus ? kMenus : kGreen;
    const float w = X(60), h = Y(52), x = cols[i] - w / 2, y = Y(44);
    fill_box(c, x - 2, y - 2, w + 4, h + 4, 5, rgb(0x1A1433));
    friend_face(c, f.main, x, y, w, h, f.name, m.plates);
    const bool picked = m.area == 1 && i == carousel_front(m);   // the cursor on this face: the menu's gold
    line_box(c, x - 3, y - 3, w + 6, h + 6, 6, picked ? 3.5f : 2.5f, picked ? kGold : where_col);
    const std::string n = fit(f.name, 17.5f, X(130)), wh = fit(f.where.empty() ? std::string("Menus") : f.where, 14.5f, X(135));
    text(c, n, cols[i] - text_w(n, 17.5f) / 2, Y(99), 17.5f, kWhite);
    text(c, wh, cols[i] - text_w(wh, 14.5f) / 2, Y(119), 14.5f, where_col);
  }
  hline(c, L, Y(141), R - L, kDivider);
  // ---- Rooms: L [All] [Friends'] R, then the tab's rooms as cards
  text(c, "Rooms", L, Y(154), 24.5f, kGold);
  const std::vector<int> list = tab_rooms(m);
  int open = 0; for (int i : list) open += !m.rooms[i].in_game && m.rooms[i].players < m.rooms[i].size;
  const std::string open_text = std::to_string(open) + " open";
  {   // owner 12-04: L [All] [Friends'] R as one group, centred between "Rooms" and "N open", equal gaps, the letters
      // centred in their pills and on the pills' middle line
    const char* tabs[2] = {"All", "Friends"};   // owner 12-04: no apostrophe
    const float pad = X(11), gap = X(8), ph = Y(27), py = Y(152), mid = py + ph / 2;
    const float tw[2] = {text_w(tabs[0], 17) + 2 * pad, text_w(tabs[1], 17) + 2 * pad};
    const float lw = text_w("L", 16), rw = text_w("R", 16);
    const float group = lw + gap + tw[0] + gap + tw[1] + gap + rw;
    const float left = L + text_w("Rooms", 24.5f) + X(10), right = R - text_w(open_text, 17) - X(10);
    float x = (left + right) / 2 - group / 2;
    const float letter_y = mid - 16 * 0.78f / 2 - 1, pill_letter_y = mid - 17 * 0.78f / 2 - 1;
    text(c, "L", x, letter_y, 16, kDim); x += lw + gap;
    for (int t = 0; t < 2; ++t) {
      if (m.tab == t) fill_box(c, x, py, tw[t], ph, ph / 2, kPill);
      else line_box(c, x, py, tw[t], ph, ph / 2, 2.2f, kPill);
      text(c, tabs[t], x + pad, pill_letter_y, 17, m.tab == t ? kPillOn : kPillText);
      x += tw[t] + gap;
    }
    text(c, "R", x, letter_y, 16, kDim);
    text(c, open_text, R, pill_letter_y, 17, kGreen, 0, true);
  }
  const bool compact = list.size() > 3;   // NR5: past three, one line a room
  const float row_h = compact ? Y(32) : Y(49), step = compact ? Y(36) : Y(55);
  const int shown = std::min<int>((int)list.size(), compact ? 5 : 3);
  float y = Y(186);
  if (list.empty()) text(c, m.tab == 1 ? "No rooms from friends right now." : m.known ? "No rooms open right now." : "Connecting to YouGame...", L + 4, y + Y(14), 18, kDim);
  const int first = m.focus >= shown ? m.focus - shown + 1 : 0;
  for (int k = 0; k < shown && first + k < (int)list.size(); ++k) {
    const Room& r = m.rooms[list[first + k]];
    const bool hot = first + k == m.focus;
    if (compact) {
      // NR5 (NF3 / NF6): no boxes; the row under the cursor is filled with the highlight, its words dark on the
      // Melee look; one icon, the name, the rule's first part in a middle column, the count on the right.
      const std::string head = r.line.substr(0, r.line.find(" ."));
      if (hot) fill_box(c, L, y, R - L, row_h - Y(2), 8, kPill);
      const float iw2 = X(27), ih2 = iw2 * 56.0f / 64.0f;
      face(c, r.members.empty() ? -1 : r.members[0], L + X(7), y + (row_h - Y(2) - ih2) / 2, iw2, r.host);
      const std::string count2 = std::to_string(r.players) + "/" + std::to_string(r.size);
      text(c, r.name, L + X(43), y + (row_h - Y(2) - 18) / 2, 18, hot ? kHotText : kWhite, X(170));
      text(c, head, L + X(214), y + (row_h - Y(2) - 15) / 2, 15, hot ? kHotInfo : kSoft, X(130));
      text(c, count2, R - X(9), y + (row_h - Y(2) - 18) / 2, 18, hot ? kHotText : r.in_game ? kAmber : kGreen, 0, true);
      y += step;
      continue;
    }
    fill_box(c, L, y, R - L, row_h, 8, hot ? kHot : kRow);
    line_box(c, L + 2, y + 2, R - L - 4, row_h - 4, 6.5f, 1.2f, kRowInner);   // the inner shade under the border
    line_box(c, L, y, R - L, row_h, 8, 2.2f, hot ? kGold : kRowEdge);
    const float iw = compact ? X(27) : X(34), ih = iw * 56.0f / 64.0f;
    float ix = L + X(9);
    for (int n = 0; n < (int)r.members.size() && n < 2; ++n, ix += iw + X(4)) face(c, r.members[n], ix, y + (row_h - ih) / 2, iw, r.host);
    if (r.members.empty()) { face(c, -1, ix, y + (row_h - ih) / 2, iw, r.host); ix += iw + X(4); }
    const float nx = ix + X(3);   // the name right after the icons, as NF4's
    const std::string count = std::to_string(r.players) + "/" + std::to_string(r.size);
    text(c, count, X(422), y + (row_h - 21) / 2, 21, r.in_game ? kAmber : kGreen, 0, true);
    if (compact) text(c, r.name, nx, y + (row_h - 18) / 2, 18, kWhite, X(370) - nx);
    else {
      text(c, r.name, nx, y + Y(5), 19.5f, kWhite, X(370) - nx);
      text(c, r.line, nx, y + Y(26), 16, kSoft, X(370) - nx);
    }
    y += step;
  }
  if ((int)list.size() > shown) text(c, "+" + std::to_string(list.size() - shown) + " more", R - 4, y - Y(4), 15, kDim, 0, true);
  hline(c, L, Y(352), R - L, kDivider);
  // ---- Chat: a line, the join card (the newest room a friend opened, else the newest open room), the rest
  text(c, "Chat", L, Y(364), 24.5f, kGold);
  const int card_room = !m.show_cards ? -1 : [&] {
    for (int i = (int)m.rooms.size() - 1; i >= 0; --i) if (m.rooms[i].by_friend && !m.rooms[i].in_game && m.rooms[i].players < m.rooms[i].size) return i;
    for (int i = (int)m.rooms.size() - 1; i >= 0; --i) if (!m.rooms[i].in_game && m.rooms[i].players < m.rooms[i].size) return i;
    return -1;
  }();
  float ly = Y(395);
  const int max_lines = card_room >= 0 ? 4 : 7;
  const int from = !m.show_chat ? (int)m.chat.size() : std::max(0, (int)m.chat.size() - max_lines);
  auto chat_line = [&](const ChatLine& l) {
    float x = L;
    x += text(c, "[" + l.tag + "] ", x, ly, 16, l.channel == 0 ? kWhite : channel_colour(l.channel));
    if (!l.name.empty()) x += text(c, l.name + ": ", x, ly, 16, kPink);   // NF4: every name pink, the tag in its channel's colour
    text(c, l.text, x, ly, 16, kWhite, R - x);
    ly += Y(25);
  };
  int k = from;
  if (k < (int)m.chat.size()) chat_line(m.chat[k++]);
  if (card_room >= 0) {
    const Room& r = m.rooms[card_room];
    const float cy = std::max(ly + Y(1), Y(421)), ch = Y(58);
    fill_box(c, L, cy, R - L, ch, 8, kCard);
    hline(c, L + 6, cy + 3, R - L - 12, kCardLine);   // the lighter line inside its top
    line_box(c, L, cy, R - L, ch, 8, 2.2f, kCardEdge);
    float x = L + X(10);
    x += text(c, r.host.empty() ? r.name : r.host, x, cy + Y(5), 17, kAmber, X(150));
    x += text(c, " is hosting ", x, cy + Y(5), 17, kWhite);
    text(c, r.name, x, cy + Y(5), 17, kWhite, R - X(10) - x);
    text(c, r.card_line, L + X(10), cy + Y(31), 14.5f, kSoft, X(260));
    float dx = X(329);
    for (int s = 0; s < std::min(r.size, 6); ++s, dx += X(10)) disc(c, dx, cy + Y(40), Y(8), s < r.players ? kGreen : rgb(0x2A2150));
    fill_box(c, X(361), cy + Y(27), X(64), Y(25), Y(7), kJoin);
    const float jw = text_w("A Join", 15.5f);
    text(c, "A Join", X(361) + (X(64) - jw) / 2, cy + Y(31), 15.5f, kJoinText);
    ly = cy + ch + Y(6);
  }
  for (; k < (int)m.chat.size(); ++k) chat_line(m.chat[k]);
  if (m.show_chat && m.chat.empty() && card_room < 0) text(c, "Say hi: Y or Enter opens the chat.", L, ly, 16, kDim);
  hline(c, L, Y(600), R - L, kDivider);
  text(c, m.focus >= 0 ? "A: join. B: back to the menu." : "Y / Enter: chat", L, Y(607), 15.5f, kSoft);
  return to_gx(c);
}


bool carousel_on(const Model& m) { return m.friends.size() > 3; }
int carousel_front(const Model& m) {
  const int n = (int)m.friends.size();
  if (n == 0) return -1;
  const int f = (int)std::lround(m.spin);
  return ((f % n) + n) % n;
}

namespace {
// A 3x3 projective map from the unit square's corners to four points (and its inverse by solving), for the cards.
struct Homography { double h[9]; };
bool solve8(double a[8][9]) {
  for (int c = 0; c < 8; ++c) {
    int p = c;
    for (int r = c + 1; r < 8; ++r) if (std::fabs(a[r][c]) > std::fabs(a[p][c])) p = r;
    if (std::fabs(a[p][c]) < 1e-12) return false;
    for (int k = 0; k < 9; ++k) std::swap(a[c][k], a[p][k]);
    for (int r = 0; r < 8; ++r) {
      if (r == c) continue;
      const double f = a[r][c] / a[c][c];
      for (int k = c; k < 9; ++k) a[r][k] -= f * a[c][k];
    }
  }
  return true;
}
// Maps output (x, y) to source (u, v) with u, v in 0..1: from the projected corners (top-left, top-right, bottom-right, bottom-left).
bool inverse_map(const float px[4][2], Homography* out) {
  const double src[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
  double a[8][9];
  for (int i = 0; i < 4; ++i) {
    const double x = px[i][0], y = px[i][1], u = src[i][0], v = src[i][1];
    double r1[9] = {x, y, 1, 0, 0, 0, -u * x, -u * y, u}, r2[9] = {0, 0, 0, x, y, 1, -v * x, -v * y, v};
    for (int k = 0; k < 9; ++k) { a[2 * i][k] = r1[k]; a[2 * i + 1][k] = r2[k]; }
  }
  if (!solve8(a)) return false;
  for (int k = 0; k < 8; ++k) out->h[k] = a[k][8] / a[k][k];
  out->h[8] = 1;
  return true;
}
}  // namespace

Image carousel(const Model& m) {
  if (!menu_label_art::font_ready() || !carousel_on(m)) return {};
  use_skin(m.skin);
  const int n = (int)m.friends.size();
  Canvas c(492, 116);
  // C2, the Ring: cards on a circle of radius 192 facing out, 33 degrees apart, a camera 460 away; the far ones dim and
  // turn away; a soft reflection under each. Endless: every friend is at its nearest place to the front.
  // Measured on the owner's C2 (carousel1204.py at the panel's 492 / 450 scale): the ring's centre 37 under the
  // picture's top, radius 192, camera 460; a card 66 square (60 there), the name 23 and where 16.4 tall (21 and 15).
  const float cx = 246, cy = 37, f = 460, radius = 192, step = 33.0f * 3.14159265f / 180.0f;
  const int CW = m.plates ? 70 : 66, CH = m.plates ? 64 : 66;   // a card: the select icon (64:56) in its frame, or C2's square
  struct Card { float off; int i; };
  std::vector<Card> cards;
  for (int i = 0; i < n; ++i) {
    float d = std::fmod((float)i - m.spin, (float)n);
    if (d < -n / 2.0f) d += n;
    if (d >= n / 2.0f) d -= n;
    if (std::fabs(d) <= 2.6f) cards.push_back({d, i});
  }
  std::sort(cards.begin(), cards.end(), [](const Card& a, const Card& b) { return std::fabs(a.off) > std::fabs(b.off); });   // far first
  for (const Card& k : cards) {
    const Friend& fr = m.friends[k.i];
    const bool menus = fr.where == "Menus" || fr.where.empty();
    const RGBA frame = fr.in_match ? kAmber : menus ? kMenus : kGreen;
    // the card face, flat: frame and icon
    Canvas card(CW, CH);
    const bool picked = m.area == 1 && std::fabs(k.off) < 0.5f;
    if (m.plates) {
      fill_box(card, 0, 0, 70, 64, 6, rgb(0x1A1433));
      face(card, fr.main, 4, 4 + (56 - 62.0f * 56 / 64) / 2, 62, fr.name);
      line_box(card, 0.5f, 0.5f, 69, 63, 6, 2.5f, picked ? kGold : frame);
    } else {   // C2: the dark tile, a gold rim, the head at 78%
      fill_box(card, 0, 0, 66, 66, 7, rgb(0x1A1433));
      stock(card, fr.main, 66 * 0.11f, 66 * 0.11f, 66 * 0.78f, fr.name);
      line_box(card, 0.5f, 0.5f, 65, 65, 7, picked ? 3.5f : 2.2f, kGold);
    }
    const float th = k.off * step, bright = std::max(0.25f, 0.45f + 0.55f * std::cos(th));
    float pts[4][2];
    const float hx = CW / 2.0f, hy = CH / 2.0f;
    const float corners[4][2] = {{-hx, -hy}, {hx, -hy}, {hx, hy}, {-hx, hy}};
    for (int q = 0; q < 4; ++q) {
      const float lx = corners[q][0], ly = corners[q][1];
      const float x = radius * std::sin(th) + lx * std::cos(th), z = radius * (std::cos(th) - 1) + lx * std::sin(-th) * -1.0f * -1.0f;
      const float zz = radius * (std::cos(th) - 1) - lx * std::sin(th);
      (void)z;
      const float kk = f / (f - zz);
      pts[q][0] = cx + x * kk; pts[q][1] = cy + ly * kk;
    }
    Homography hm;
    if (!inverse_map(pts, &hm)) continue;
    float minx = 1e9f, maxx = -1e9f, miny = 1e9f, maxy = -1e9f;
    for (auto& p : pts) { minx = std::min(minx, p[0]); maxx = std::max(maxx, p[0]); miny = std::min(miny, p[1]); maxy = std::max(maxy, p[1]); }
    auto sample = [&](float u, float v, RGBA* o) {
      if (u < 0 || v < 0 || u >= 1 || v >= 1) return false;
      const int sx = std::min(CW - 1, (int)(u * CW)), sy = std::min(CH - 1, (int)(v * CH));
      *o = card.px[(size_t)sy * CW + sx];
      return o->a > 0;
    };
    // the reflection first (under the card), then the card
    for (int pass = 0; pass < 2; ++pass) {
      const float y0 = pass == 0 ? maxy : miny, y1 = pass == 0 ? std::min((float)c.h, maxy + (maxy - miny) * 0.45f) : maxy;
      for (int py = std::max(0, (int)y0); py < std::min(c.h, (int)std::ceil(y1)); ++py)
        for (int qx = std::max(0, (int)minx); qx < std::min(c.w, (int)std::ceil(maxx)); ++qx) {
          const double x = qx + 0.5, y = pass == 0 ? 2 * maxy - (py + 0.5) : py + 0.5;
          const double w = hm.h[6] * x + hm.h[7] * y + hm.h[8];
          const double u = (hm.h[0] * x + hm.h[1] * y + hm.h[2]) / w, v = (hm.h[3] * x + hm.h[4] * y + hm.h[5]) / w;
          RGBA s;
          if (!sample((float)u, (float)v, &s)) continue;
          s.r *= bright; s.g *= bright; s.b *= bright;
          if (pass == 0) { const float fade = 1 - (py - maxy) / std::max(1.0f, (maxy - miny) * 0.45f); s.a *= 0.22f * std::max(0.0f, fade); }
          c.blend(qx, py, RGBA{s.r, s.g, s.b, 1}, s.a);
        }
    }
  }
  // the friend in front: their name and where they are, sliding a little with the turn
  const int front = carousel_front(m);
  if (front >= 0) {
    const Friend& fr = m.friends[front];
    const float frac = m.spin - std::lround(m.spin), fade = std::max(0.0f, 1 - std::fabs(frac) * 2.2f);
    const bool menus = fr.where == "Menus" || fr.where.empty();
    const RGBA wc = fr.in_match ? kAmber : menus ? kMenus : kGreen;
    const std::string nm = fit(fr.name, 23, 260), wh = fit(fr.where.empty() ? std::string("Menus") : fr.where, 16.4f, 300);
    // centred under the front card, always (owner 12-04: the room line must sit centred); it fades through a turn
    text(c, nm, cx - text_w(nm, 23) / 2, 74, 23, RGBA{1, 1, 1, fade});
    text(c, wh, cx - text_w(wh, 16.4f) / 2, 98, 16.4f, RGBA{wc.r, wc.g, wc.b, fade});
  }
  // the arrows at the row's ends: L or R, the stick or the wheel turn it
  for (int side = 0; side < 2; ++side) {
    const float ax = side ? 470 : 14, ay = cy;
    for (int py = (int)ay - 8; py <= (int)ay + 8; ++py)
      for (int qx = (int)ax - 1; qx <= (int)ax + 10; ++qx) {
        const float t = side ? 1 - (qx - ax) / 10.0f : (qx - ax) / 10.0f;   // 0 at the point: left points left, right points right
        if (std::fabs(py - ay) <= t * 8) c.blend(qx, py, kPill, 1.0f);
      }
  }
  return to_gx(c);
}

Image players_list(const Model& m) {
  use_skin(m.skin);
  if (!menu_label_art::font_ready() || m.area != 3) return {};
  Canvas c(424, 464);
  fill_box(c, 0, 0, 424, 464, 10, kTop, kBottom);
  line_box(c, 0, 0, 424, 464, 10, 2.5f, kEdge);
  const float L = 14, R = 410;
  text(c, "Players online . " + std::to_string(m.online), L, 12, 22, kGold);
  const int rows = 7, n = (int)m.players.size();
  const float row_h = 52, top = 46;
  const int first = std::max(0, std::min(m.pick - rows / 2, n - rows));
  if (n == 0) text(c, m.known ? "Nobody else is online right now." : "Connecting to YouGame...", L, top + 16, 17, kDim);
  for (int k = 0; k < rows && first + k < n; ++k) {
    const Player& p = m.players[first + k];
    const float y = top + k * row_h;
    if (first + k == m.pick) fill_box(c, 6, y + 2, 412, row_h - 4, 6, rgb(0x5A4CB0));
    face(c, p.main, L, y + 8, 40, p.name);
    text(c, p.name, L + 50, y + 6, 18, kWhite, R - 90 - (L + 50));
    const bool menus = p.where == "Online" || p.where == "Menus";
    const RGBA wc = p.in_match ? kAmber : menus ? kMenus : kGreen;
    float x = L + 50;
    x += text(c, p.where, x, y + 28, 14, wc, 200);
    text(c, " . " + p.rank, x, y + 28, 14, wc, R - 10 - x);
    if (p.is_friend) text(c, "Friend", R - 6, y + 10, 13, kSoft, 0, true);
  }
  if (n > rows) {   // a thin bar: where the list is
    const float h = 7 * row_h * rows / (float)n, ty = top + (7 * row_h - h) * first / (float)std::max(1, n - rows);
    fill_box(c, 416, top, 3, 7 * row_h, 1.5f, rgb(0x2A2150));
    fill_box(c, 416, ty, 3, h, 1.5f, kPill);
  }
  text(c, "A: join their game.   B: close", L, 438, 14.5f, kSoft);
  return to_gx(c);
}

Image top_line(const Model& m) {
  use_skin(m.skin);
  if (!menu_label_art::font_ready()) return {};
  Canvas c(448, 40);
  if (!m.known) {   // owner 12-04: the line always shows in its place (top left), even before YouGame answers
    disc(c, 10, 20, 11, kSoft);
    text(c, "Connecting to YouGame...", 24, 9, 22, kSoft, 420);
    return to_gx(c);
  }
  disc(c, 10, 20, 11, kGreen);
  int friends = (int)m.friends.size();
  float x = 24;
  if (m.area == 4) line_box(c, 1, 1, 446, 38, 8, 2.5f, kGold);   // the cursor: A opens the list (NC3)
  x += text(c, std::to_string(m.online) + " playing", x, 9, 22, m.area == 4 ? kGold : kWhite);
  if (friends > 0) { x += text(c, " . ", x, 9, 22, kSoft); text(c, std::to_string(friends) + (friends == 1 ? " friend online" : " friends online"), x, 9, 22, kWhite, 448 - x); }
  return to_gx(c);
}

Image party_chip(const Model& m) {
  use_skin(m.skin);
  if (!menu_label_art::font_ready()) return {};   // owner 12-04: always at the top right, open places when alone
  Canvas c(372, 56);
  const int members = (int)m.party.size(), open = std::max(0, std::min(2, (m.party_size > 0 ? m.party_size : 4) - members));
  const float side = 38, step = side + 8, w = 22 + text_w("Party", 25) + 14 + std::min(members, 4) * step + std::max(open, 1) * step + 6;
  const float x0 = 372 - w;
  fill_box(c, x0, 2, w, 52, 8, rgb(0x1A1433, 0.85f));
  line_box(c, x0, 2, w, 52, 8, 2.5f, kGold);
  float x = x0 + 14 + text(c, "Party", x0 + 14, 15, 25, kGold) + 12;
  for (int i = 0; i < members && i < 4; ++i, x += step) {
    fill_box(c, x, 9, side, side, 4, rgb(0x241D40));
    stock(c, m.party[i].main, x + 2, 11, side - 4, m.party[i].name);
    line_box(c, x, 9, side, side, 4, 1.5f, kSoft);
  }
  for (int i = 0; i < std::max(open, 1); ++i, x += step) {   // the open places: "+", the menu's gold
    line_box(c, x, 9, side, side, 6, 2, kGold);
    text(c, "+", x + (side - text_w("+", 28)) / 2, 14, 28, kGold);
  }
  return to_gx(c);
}

void read_view(const std::string& text_json, Model* m) {
  const nlohmann::json j = nlohmann::json::parse(text_json, nullptr, false);
  if (!j.is_object() || !m) return;
  m->known = j.value("known", false);
  m->online = j.value("online", 0);
  m->friends.clear(); m->rooms.clear(); m->party.clear();
  for (const auto& f : j.value("friends", nlohmann::json::array()))
    if (f.is_object()) m->friends.push_back({f.value("name", std::string()), f.value("where", std::string()), f.value("code", std::string()),
                                             f.value("room", std::string()), f.value("main", -1), f.value("in_match", false)});
  for (const auto& r : j.value("rooms", nlohmann::json::array())) {
    if (!r.is_object()) continue;
    Room room;
    room.name = r.value("name", std::string()); room.code = r.value("code", std::string()); room.host = r.value("host", std::string());
    room.players = r.value("players", 0); room.size = r.value("size", 2); room.in_game = r.value("in_game", false); room.by_friend = r.value("friend", false);
    if (r.count("members") && r["members"].is_array()) for (const auto& x : r["members"]) if (x.is_number_integer()) room.members.push_back(x.get<int>());
    // NF4: settings joined by " . "; a room's own line leaves out 1v1 (the usual), its join card names it
    const std::string mode = r.value("mode", std::string());
    std::string rules = r.value("rules", std::string());
    if (rules == "Standard") rules.clear();
    for (size_t at; (at = rules.find(", ")) != std::string::npos;) rules.replace(at, 2, " . ");
    room.card_line = rules.empty() ? mode : mode + " . " + rules;
    room.line = mode == "1v1" && !rules.empty() ? rules : room.card_line;
    m->rooms.push_back(room);
  }
  // A party member's main: from the friends the launcher lists (you and strangers show their letter).
  for (const auto& p : j.value("party", nlohmann::json::array())) {
    if (!p.is_object()) continue;
    Member mem{p.value("name", std::string()), -1};
    for (const auto& f : m->friends) if (f.name == mem.name) mem.main = f.main;
    m->party.push_back(mem);
  }
  m->players.clear();
  for (const auto& p : j.value("players", nlohmann::json::array()))
    if (p.is_object())
      m->players.push_back({p.value("name", std::string()), p.value("where", std::string()), p.value("rank", std::string()),
                            p.value("code", std::string()), p.value("room", std::string()), p.value("main", -1), p.value("in_match", false),
                            p.value("friend", false)});
  if (m->pick >= (int)m->players.size()) m->pick = std::max(0, (int)m->players.size() - 1);
  m->party_size = j.value("party_size", 0);
  // Chat lines in the view (a hidden run's sample; the launcher's public chat once YouGame has one). The game's own
  // chat lines replace them as soon as there are any (yg_page.cpp).
  if (j.count("chat") && j["chat"].is_array()) {
    m->chat.clear();
    for (const auto& l : j["chat"]) if (l.is_object())
      m->chat.push_back({l.value("tag", std::string("All")), l.value("name", std::string()), l.value("text", std::string()), l.value("channel", 0)});
  }
  const int count = (int)tab_rooms(*m).size();
  if (m->focus >= count) m->focus = count - 1;
}
}  // namespace yg_panel

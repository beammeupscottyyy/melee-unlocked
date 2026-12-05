// SPDX-License-Identifier: GPL-2.0-or-later
#include "menu_label_art.h"
#include "../host/host.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>

namespace menu_label_art {
namespace {
struct Glyph { int index = -1, left = 0, right = 0; };
struct Font {
  bool tried = false, ok = false;
  std::array<Glyph, 128> glyph{};
  std::vector<uint8_t> pixels;   // 287 glyphs, 32x32 I4 (8x8 tiles, high nibble first)
};
Font g_font;
std::mutex g_mutex;

uint16_t sjis_for(char c) {
  if (c >= '0' && c <= '9') return (uint16_t)(0x824F + (c - '0'));
  if (c >= 'A' && c <= 'Z') return (uint16_t)(0x8260 + (c - 'A'));
  if (c >= 'a' && c <= 'z') return (uint16_t)(0x8281 + (c - 'a'));
  switch (c) {
    case ',': return 0x8143; case '.': return 0x8144; case ':': return 0x8146; case '?': return 0x8148;
    case '!': return 0x8149; case '/': return 0x815E; case '\'': return 0x8166; case '(': return 0x8169;
    case ')': return 0x816A; case '+': return 0x817B; case '-': return 0x817C; case '#': return 0x8194;
    case '&': return 0x8195; case '%': return 0x8193;
    // the lobby beta's chat tags and help lines ([All], All | Friends'): drawn only when the font has them
    case '[': return 0x816D; case ']': return 0x816E; case '|': return 0x8162; case '=': return 0x8181;
    case ';': return 0x8147; case '*': return 0x8196; case '@': return 0x8197; case '_': return 0x8151;
    case '<': return 0x8183; case '>': return 0x8184; case '"': return 0x8168; case '$': return 0x8190;
    default: return 0;
  }
}

// The same table practice_menu.cpp font_load reads (the game's own text font).
void load() {
  g_font.tried = true;
  std::vector<uint8_t> codes(576), sjis(576), metrics(576);
  g_font.pixels.resize(287 * 512);
  if (!host::dol_data_read(0x8040C680u, codes.data(), 576) || !host::dol_data_read(0x8040C8C0u, sjis.data(), 576) ||
      !host::dol_data_read(0x8040CB00u, metrics.data(), 576) ||
      !host::dol_data_read(0x8040CD40u, g_font.pixels.data(), (uint32_t)g_font.pixels.size()))
    return;
  for (int c = 32; c < 127; ++c) {
    const uint16_t want = sjis_for((char)c);
    if (!want) continue;
    for (int i = 0; i < 288; ++i) {
      if (((sjis[i * 2] << 8) | sjis[i * 2 + 1]) != want) continue;
      const int t = ((codes[i * 2] << 8) | codes[i * 2 + 1]) - 0x2000;
      if (t >= 0 && t < 287) g_font.glyph[c] = Glyph{t, metrics[t * 2], metrics[t * 2 + 1]};
      break;
    }
  }
  g_font.ok = g_font.glyph['A'].index >= 0;
}

// A glyph's coverage 0..1 at (x, y) in its 32x32 cell (bilinear).
float glyph_at(int index, float x, float y) {
  auto texel = [&](int tx, int ty) -> float {
    if (tx < 0 || ty < 0 || tx > 31 || ty > 31) return 0.0f;
    const int tile = (ty / 8) * 4 + tx / 8, in = (ty % 8) * 8 + tx % 8;
    const uint8_t b = g_font.pixels[(size_t)index * 512 + tile * 32 + in / 2];
    return (float)((in % 2 == 0) ? (b >> 4) : (b & 15)) / 15.0f;
  };
  const int x0 = (int)std::floor(x - 0.5f), y0 = (int)std::floor(y - 0.5f);
  const float fx = x - 0.5f - (float)x0, fy = y - 0.5f - (float)y0;
  return texel(x0, y0) * (1 - fx) * (1 - fy) + texel(x0 + 1, y0) * fx * (1 - fy) + texel(x0, y0 + 1) * (1 - fx) * fy +
         texel(x0 + 1, y0 + 1) * fx * fy;
}
constexpr float kTracking = 1.0f;
float advance(char c) {
  const Glyph& g = g_font.glyph[(unsigned char)c & 127];
  if (c == ' ' || g.index < 0) return 13.0f;
  return 32.0f - (float)(g.left + g.right - 2) + kTracking;
}
}  // namespace

std::vector<uint8_t> make(const std::string& text, int left_margin) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!g_font.tried) load();
  if (!g_font.ok) return {};
  // The letter size of the baked rows (their capitals 19 texels): a 32-texel cell at 0.8, smaller when it must fit.
  float width = 0.0f;
  for (char c : text) width += advance(c);
  const float margin = 10.0f;
  // A lobby's name (set in from the left) is smaller, over its seats, as the owner's R1 mockup has it.
  float k = left_margin > 0 ? 0.48f : 0.8f;
  const float room = left_margin > 0 ? (float)kWidth - (float)left_margin - margin : (float)kWidth - 2 * margin;
  if (width * k > room) k = room / std::max(1.0f, width);
  const float cell = 32.0f * k;
  std::vector<float> fill((size_t)kWidth * 32, 0.0f);
  float pen = left_margin > 0 ? (float)left_margin : (kWidth - width * k) / 2.0f;
  const float top = (kHeight - cell) / 2.0f + 1.0f - (left_margin > 0 ? 6.0f : 0.0f);
  for (char c : text) {
    const Glyph& g = g_font.glyph[(unsigned char)c & 127];
    if (c != ' ' && g.index >= 0) {
      const float gx0 = pen - (float)(g.left - 1) * k;
      for (int y = 0; y < kHeight; ++y)
        for (int x = (int)gx0; x < (int)(gx0 + cell) + 1 && x < kWidth; ++x) {
          if (x < 0) continue;
          // 2x2 samples a texel
          float a = 0.0f;
          for (int sy = 0; sy < 2; ++sy)
            for (int sx = 0; sx < 2; ++sx)
              a += glyph_at(g.index, ((float)x + 0.25f + 0.5f * sx - gx0) / k, ((float)y + 0.25f + 0.5f * sy - top) / k);
          float& f = fill[(size_t)y * kWidth + x];
          f = std::max(f, a / 4.0f);
        }
    }
    pen += advance(c) * k;
  }
  // The rim: the letters grown by 1.5 texels, dark, under the white.
  std::vector<float> rim(fill.size(), 0.0f);
  for (int y = 0; y < kHeight; ++y)
    for (int x = 0; x < kWidth; ++x) {
      float m = 0.0f;
      for (int dy = -2; dy <= 2; ++dy)
        for (int dx = -2; dx <= 2; ++dx) {
          const int xx = x + dx, yy = y + dy;
          if (xx < 0 || yy < 0 || xx >= kWidth || yy >= kHeight) continue;
          const float d = std::sqrt((float)(dx * dx + dy * dy));
          if (d > 2.2f) continue;
          m = std::max(m, fill[(size_t)yy * kWidth + xx] * std::min(1.0f, 2.2f - d + 0.3f));
        }
      rim[(size_t)y * kWidth + x] = m;
    }
  std::vector<uint8_t> out(kBytes, 0);
  for (int y = 0; y < 32; ++y)
    for (int x = 0; x < kWidth; ++x) {
      const float f = y < kHeight ? fill[(size_t)y * kWidth + x] : 0.0f, r = y < kHeight ? rim[(size_t)y * kWidth + x] : 0.0f;
      const float a = std::max(f, r);
      const int alpha = (int)std::lround(std::min(1.0f, a) * 15.0f);
      const int intensity = a > 0.0f ? (int)std::lround(std::min(1.0f, f / a) * 15.0f) : 0;
      // IA4 tiles: 8x4 texels, 32 bytes, tiles in rows
      const int tile = (y / 4) * (kWidth / 8) + x / 8, in = (y % 4) * 8 + x % 8;
      out[(size_t)tile * 32 + in] = (uint8_t)(alpha << 4 | intensity);
    }
  return out;
}
bool font_ready() {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!g_font.tried) load();
  return g_font.ok;
}
float coverage(char c, float u, float v) {
  const Glyph& g = g_font.glyph[(unsigned char)c & 127];
  return g_font.ok && c != ' ' && g.index >= 0 ? glyph_at(g.index, u, v) : 0.0f;
}
float advance_of(char c) { return g_font.ok ? advance(c) : 13.0f; }
float left_of(char c) { const Glyph& g = g_font.glyph[(unsigned char)c & 127]; return g.index >= 0 ? (float)(g.left - 1) : 0.0f; }
std::vector<uint8_t> make_heading(const std::string& text) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!g_font.tried) load();
  if (!g_font.ok) return {};
  constexpr int W = 168, H = 28, BH = 32;
  constexpr float slant = 0.30f;   // the headings' lean (texels right a texel up)
  float width = 0.0f;
  for (char c : text) width += advance(c);
  float k = 0.82f;
  const float room = (float)W - 4.0f - slant * H;
  if (width * k > room) k = room / std::max(1.0f, width);
  const float cell = 32.0f * k;
  std::vector<float> fill((size_t)W * H, 0.0f);
  float pen = 1.0f;
  const float top = ((float)H - cell) / 2.0f + 1.0f;   // centred: room for the descenders (y, p)
  for (char c : text) {
    const Glyph& g = g_font.glyph[(unsigned char)c & 127];
    if (c != ' ' && g.index >= 0) {
      const float gx0 = pen - (float)(g.left - 1) * k;
      for (int y = 0; y < H; ++y) {
        const float lean = slant * (float)(H - y);
        for (int x = 0; x < W; ++x) {
          float a = 0.0f;
          for (int sy = 0; sy < 2; ++sy)
            for (int sx = 0; sx < 2; ++sx) {
              const float u = ((float)x + 0.25f + 0.5f * sx - lean - gx0) / k, v = ((float)y + 0.25f + 0.5f * sy - top) / k;
              if (u < -1 || u > 33) continue;
              // heavier: the coverage of a little neighbourhood
              float m = glyph_at(g.index, u, v);
              m = std::max(m, glyph_at(g.index, u - 0.7f, v));
              m = std::max(m, glyph_at(g.index, u, v - 0.5f));
              a += m;
            }
          float& f = fill[(size_t)y * W + x];
          f = std::max(f, std::min(1.0f, a / 4.0f * 1.15f));
        }
      }
    }
    pen += advance(c) * k;
  }
  std::vector<uint8_t> out((size_t)W * BH / 2, 0);
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) {
      const int v = (int)std::lround(std::min(1.0f, fill[(size_t)y * W + x]) * 15.0f);
      const int tile = (y / 8) * (W / 8) + x / 8, in = (y % 8) * 8 + x % 8;
      uint8_t& b = out[(size_t)tile * 32 + in / 2];
      b = (in % 2 == 0) ? (uint8_t)((b & 0x0F) | (v << 4)) : (uint8_t)((b & 0xF0) | v);
    }
  return out;
}
}  // namespace menu_label_art


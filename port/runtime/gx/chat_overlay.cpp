// Chat on screen (chat_overlay.h). Every word is set in Melee's own menu font (practice_menu::text, read
// from the player's disc), the plates are the select's own (the door's name plate, the navy frames),
// the fighter icons are the disc's stock icons and emoji come from the system's colour emoji font.
// Nothing here has a window of its own: it is drawn on the foreground list like the game's HUD.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "chat_overlay.h"

#include "chat.h"
#include "practice_menu.h"
#include "user_texture.h"
#include "../host/cosmetic_mods.h"
#include "../host/host.h"
#include "../host/test_env.h"
#include "../host/voice.h"
#include "yougame_link.h"

#include "imgui.h"

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <wincodec.h>
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "windowscodecs.lib")
#endif

namespace chat_overlay {
namespace {

namespace wire = chat::wire;

// ---------------------------------------------------------------- colours
constexpr ImU32 kWhite = IM_COL32(255, 255, 255, 255);
constexpr ImU32 kGrey = IM_COL32(158, 166, 184, 255);
constexpr ImU32 kHint = IM_COL32(217, 220, 227, 255);
constexpr ImU32 kGold = IM_COL32(248, 216, 28, 255);
constexpr ImU32 kNote = IM_COL32(184, 191, 204, 255);
ImU32 port_colour(int c) {
  switch (c) {
    case 0: return IM_COL32(255, 90, 78, 255);
    case 1: return IM_COL32(107, 149, 255, 255);
    case 2: return IM_COL32(255, 210, 58, 255);
    case 3: return IM_COL32(79, 208, 103, 255);
    default: return IM_COL32(201, 207, 220, 255);
  }
}
ImU32 team_tint(int c) {
  switch (c) {
    case 0: return IM_COL32(255, 138, 128, 255);
    case 1: return IM_COL32(156, 184, 255, 255);
    case 3: return IM_COL32(143, 227, 157, 255);
    default: return IM_COL32(255, 210, 58, 255);
  }
}
ImU32 alpha(ImU32 c, float a) {
  const int v = (int)((float)((c >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(a, 0.0f, 1.0f));
  return (c & ~IM_COL32_A_MASK) | ((ImU32)v << IM_COL32_A_SHIFT);
}
ImDrawList* dl() { return ImGui::GetForegroundDrawList(); }

// ---------------------------------------------------------------- textures
struct Tex { ImTextureData* tex = nullptr; bool tried = false; ImGuiContext* context = nullptr; };
ImTextureData* make_texture(const std::vector<uint8_t>& rgba, int w, int h) {
  auto* t = IM_NEW(ImTextureData)();
  t->Create(ImTextureFormat_RGBA32, w, h);
  std::memcpy(t->GetPixels(), rgba.data(), rgba.size());
  t->UsedRect = ImTextureRect{0, 0, (unsigned short)w, (unsigned short)h};
  return t;
}

std::map<int, Tex> g_stock;
ImTextureData* stock_icon(int character) {
  if (character < 0 || character > 25) return nullptr;
  Tex& t = g_stock[character];
  if (!t.tried) {
    t.tried = true;
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    if (host::cosmetics::standard_stock_icon(character, 0, &rgba, &w, &h) && w > 0 && h > 0) t.tex = make_texture(rgba, w, h);
  }
  if (t.tex) gx::keep_user_texture(t.tex, t.context);
  return t.tex;
}

#ifdef _WIN32
// One emoji (a whole sequence: joiners, skin tones, flags) drawn by the system's colour emoji font.
struct EmojiPainter {
  bool tried = false, ok = false;
  ID2D1Factory1* d2d = nullptr;
  IWICImagingFactory* wic = nullptr;
  IDWriteFactory* dw = nullptr;
  IDWriteTextFormat* format = nullptr;
  bool start() {
    if (tried) return ok;
    tried = true;
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    (void)co;   // already set up on this thread either way
    D2D1_FACTORY_OPTIONS options{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &options, (void**)&d2d))) return false;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&dw))) return false;
    if (FAILED(dw->CreateTextFormat(L"Segoe UI Emoji", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                    DWRITE_FONT_STRETCH_NORMAL, 44.0f, L"en-us", &format))) return false;
    format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    ok = true;
    host::log("chat: emoji drawn by the system's colour emoji font");
    return true;
  }
  bool paint(const std::string& utf8, std::vector<uint8_t>* rgba) {
    if (!start()) return false;
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), nullptr, 0);
    if (n <= 0) return false;
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), w.data(), n);
    constexpr int kSide = 64;
    IWICBitmap* bmp = nullptr;
    ID2D1RenderTarget* rt = nullptr;
    ID2D1SolidColorBrush* brush = nullptr;
    bool done = false;
    if (SUCCEEDED(wic->CreateBitmap(kSide, kSide, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp)) &&
        SUCCEEDED(d2d->CreateWicBitmapRenderTarget(bmp, D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &rt)) &&
        SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush))) {
      rt->BeginDraw();
      rt->Clear(D2D1::ColorF(0, 0, 0, 0));
      rt->DrawText(w.data(), (UINT32)w.size(), format, D2D1::RectF(0, 0, (float)kSide, (float)kSide), brush,
                   D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
      if (SUCCEEDED(rt->EndDraw())) {
        std::vector<uint8_t> bgra(kSide * kSide * 4);
        if (SUCCEEDED(bmp->CopyPixels(nullptr, kSide * 4, (UINT)bgra.size(), bgra.data()))) {
          rgba->resize(bgra.size());
          for (size_t i = 0; i < bgra.size(); i += 4) {
            const uint8_t a = bgra[i + 3];
            const auto un = [a](uint8_t c) { return (uint8_t)(a ? std::min(255, c * 255 / a) : 0); };   // straight alpha
            (*rgba)[i] = un(bgra[i + 2]); (*rgba)[i + 1] = un(bgra[i + 1]); (*rgba)[i + 2] = un(bgra[i]); (*rgba)[i + 3] = a;
          }
          done = true;
        }
      }
    }
    if (brush) brush->Release();
    if (rt) rt->Release();
    if (bmp) bmp->Release();
    return done;
  }
} g_painter;
#endif

std::map<std::string, Tex> g_emoji;
ImTextureData* emoji_texture(const std::string& cluster) {
  if (g_emoji.size() > 400 && !g_emoji.count(cluster)) return nullptr;   // a bound on what one session keeps
  Tex& t = g_emoji[cluster];
  if (!t.tried) {
    t.tried = true;
#ifdef _WIN32
    std::vector<uint8_t> rgba;
    if (g_painter.paint(cluster, &rgba)) t.tex = make_texture(rgba, 64, 64);
#endif
  }
  if (t.tex) gx::keep_user_texture(t.tex, t.context);
  return t.tex;
}

// ---------------------------------------------------------------- rich text
// A line in pieces: words in the game's font, emoji, fighter icons and anything the game's font lacks
// (accents, other scripts) in the PC font.
enum class Kind : uint8_t { Text, Space, Emoji, Icon, Other };
struct Piece { Kind kind; std::string s; ImU32 colour; int character = -1; float w = 0; };

bool emoji_code_point(int32_t cp) {
  return (cp >= 0x1F000 && cp <= 0x1FAFF) || (cp >= 0x2600 && cp <= 0x27BF) || (cp >= 0x2B00 && cp <= 0x2BFF) ||
         (cp >= 0x2190 && cp <= 0x21FF) || (cp >= 0x2300 && cp <= 0x23FF) || cp == 0x3030 || cp == 0x303D || cp == 0x3297 ||
         cp == 0x3299 || cp == 0x00A9 || cp == 0x00AE || cp == 0x2122 || cp == 0x203C || cp == 0x2049;
}
bool joins(int32_t cp) {   // what continues an emoji: the presentation selector, skin tones, keycap, tags
  return cp == 0xFE0F || cp == 0xFE0E || (cp >= 0x1F3FB && cp <= 0x1F3FF) || cp == 0x20E3 || (cp >= 0xE0020 && cp <= 0xE007F);
}

float px_text_w(float px, const std::string& s) { return practice_menu::text_width(px, s.c_str()); }
float px_other_w(float px, const std::string& s) { return ImGui::GetFont()->CalcTextSizeA(px * 0.82f, FLT_MAX, 0.0f, s.c_str()).x; }

void pieces_of(const std::string& text, ImU32 colour, float px, std::vector<Piece>& out) {
  size_t i = 0;
  std::string run;
  const auto flush = [&] {
    if (run.empty()) return;
    out.push_back({Kind::Text, run, colour, -1, px_text_w(px, run)});
    run.clear();
  };
  while (i < text.size()) {
    size_t len = 0;
    const int icon = wire::icon_at(text, i, &len);
    if (icon >= 0) {
      flush();
      out.push_back({Kind::Icon, text.substr(i, len), colour, icon, px * 1.1f});
      i += len;
      continue;
    }
    const unsigned char c = (unsigned char)text[i];
    if (c == ' ') { flush(); out.push_back({Kind::Space, " ", colour, -1, px * 0.42f}); ++i; continue; }
    if (c < 0x80) { run += (char)c; ++i; continue; }
    flush();
    size_t at = i;
    const int32_t cp = wire::next_code_point(text, at);
    if (emoji_code_point(cp) || (cp >= 0x1F1E6 && cp <= 0x1F1FF)) {
      // One emoji: its code point and what joins it (a zero-width joiner takes the next one too).
      size_t end = at;
      if (cp >= 0x1F1E6 && cp <= 0x1F1FF) {   // a flag: two regional letters
        size_t k = end;
        const int32_t next = k < text.size() ? wire::next_code_point(text, k) : -1;
        if (next >= 0x1F1E6 && next <= 0x1F1FF) end = k;
      }
      for (;;) {
        size_t k = end;
        if (k >= text.size()) break;
        const int32_t next = wire::next_code_point(text, k);
        if (joins(next)) { end = k; continue; }
        if (next == 0x200D && k < text.size()) { wire::next_code_point(text, k); end = k; continue; }
        break;
      }
      out.push_back({Kind::Emoji, text.substr(i, end - i), colour, -1, px * 1.1f});
      i = end;
      continue;
    }
    // Any other character: the PC font, a run of them at a time.
    size_t end = at;
    while (end < text.size() && (unsigned char)text[end] >= 0x80) {
      size_t k = end;
      const int32_t next = wire::next_code_point(text, k);
      if (emoji_code_point(next) || (next >= 0x1F1E6 && next <= 0x1F1FF)) break;
      end = k;
    }
    const std::string other = text.substr(i, end - i);
    out.push_back({Kind::Other, other, colour, -1, px_other_w(px, other)});
    i = end;
  }
  flush();
}

// The pieces broken into rows no wider than `width`: at spaces, a word too long for a row by letters.
std::vector<std::vector<Piece>> wrap(std::vector<Piece> pieces, float px, float width) {
  std::vector<std::vector<Piece>> rows(1);
  float x = 0;
  for (size_t k = 0; k < pieces.size(); ++k) {
    Piece p = pieces[k];
    if (p.kind == Kind::Space) {
      if (x > 0) { rows.back().push_back(p); x += p.w; }
      continue;
    }
    // A word: the pieces up to the next space, kept together when they fit a row.
    float word = 0;
    size_t e = k;
    while (e < pieces.size() && pieces[e].kind != Kind::Space) word += pieces[e++].w;
    if (x > 0 && x + word > width && word <= width) {
      while (!rows.back().empty() && rows.back().back().kind == Kind::Space) rows.back().pop_back();
      rows.emplace_back();
      x = 0;
    }
    for (size_t j = k; j < e; ++j) {
      Piece q = pieces[j];
      if (q.kind == Kind::Text && x + q.w > width && q.s.size() > 1) {
        // Too long even alone: letters onto the next rows.
        std::string part;
        for (char c : q.s) {
          const std::string next = part + c;
          if (x + px_text_w(px, next) > width && !part.empty()) {
            rows.back().push_back({Kind::Text, part, q.colour, -1, px_text_w(px, part)});
            rows.emplace_back();
            x = 0;
            part.assign(1, c);
          } else part = next;
        }
        q.s = part;
        q.w = px_text_w(px, part);
      } else if (x > 0 && x + q.w > width) {
        rows.emplace_back();
        x = 0;
      }
      rows.back().push_back(q);
      x += q.w;
    }
    k = e - 1;
  }
  return rows;
}
float row_width(const std::vector<Piece>& row) {
  float w = 0;
  for (const auto& p : row) w += p.w;
  return w;
}

void draw_row(const std::vector<Piece>& row, float x, float y, float px, float a) {
  for (const auto& p : row) {
    switch (p.kind) {
      case Kind::Text: practice_menu::text(dl(), x, y, px, alpha(p.colour, a), p.s.c_str(), 0.0f, true); break;
      case Kind::Space: break;
      case Kind::Icon:
        if (ImTextureData* t = stock_icon(p.character)) {
          const float s = px * 1.0f;
          dl()->AddImage(t->GetTexRef(), ImVec2(x + px * 0.05f, y + px * 0.02f), ImVec2(x + px * 0.05f + s, y + px * 0.02f + s),
                         ImVec2(0, 0), ImVec2(1, 1), alpha(kWhite, a));
        } else {
          practice_menu::text(dl(), x, y, px, alpha(p.colour, a), p.s.c_str(), 0.0f, true);
        }
        break;
      case Kind::Emoji:
        if (ImTextureData* t = emoji_texture(p.s)) {
          const float s = px * 1.05f;
          dl()->AddImage(t->GetTexRef(), ImVec2(x, y - px * 0.02f), ImVec2(x + s, y - px * 0.02f + s), ImVec2(0, 0), ImVec2(1, 1), alpha(kWhite, a));
        }
        break;
      case Kind::Other: {
        const float fs = px * 0.82f;
        dl()->AddText(nullptr, fs, ImVec2(x + px * 0.06f, y + px * 0.16f), IM_COL32(0, 0, 0, (int)(200 * a)), p.s.c_str());
        dl()->AddText(nullptr, fs, ImVec2(x, y + px * 0.1f), alpha(p.colour, a), p.s.c_str());
        break;
      }
    }
    x += p.w;
  }
}

// One feed line's pieces: time, "(Team)", the name in its port colour, the text.
std::vector<Piece> line_pieces(const chat::Line& l, float px, bool with_name = true) {
  std::vector<Piece> out;
  if (!l.time.empty()) { pieces_of(l.time, kGrey, px, out); out.push_back({Kind::Space, " ", kGrey, -1, px * 0.6f}); }
  if (l.system) { pieces_of(l.text, kNote, px, out); return out; }
  const ImU32 body = l.team ? team_tint(l.team_colour) : kWhite;
  if (l.team) { pieces_of("(Team)", team_tint(l.team_colour), px, out); out.push_back({Kind::Space, " ", kGrey, -1, px * 0.42f}); }
  if (with_name) {
    if (l.fighter >= 0) { out.push_back({Kind::Icon, "", port_colour(l.colour), l.fighter, px * 1.1f}); out.push_back({Kind::Space, " ", kGrey, -1, px * 0.25f}); }
    pieces_of(l.name + ":", port_colour(l.colour), px, out);
    out.push_back({Kind::Space, " ", kGrey, -1, px * 0.5f});
  }
  pieces_of(l.text, body, px, out);
  return out;
}

// ---------------------------------------------------------------- plates
// The input line's plate: a soft dark field with one thin, quiet line around it (the owner's pick).
void name_plate(float x0, float y0, float x1, float y1, float u) {
  const float r = 3 * u;
  dl()->AddRectFilledMultiColor(ImVec2(x0, y0), ImVec2(x1, y1), IM_COL32(18, 14, 14, 199), IM_COL32(18, 14, 14, 199),
                                IM_COL32(4, 3, 3, 224), IM_COL32(4, 3, 3, 224));
  dl()->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), IM_COL32(200, 204, 214, 72), r, 0, std::max(1.0f, u));
}
// The select's navy frame: a silver rim around a deep navy field.
void navy_plate(float x0, float y0, float x1, float y1, float u, float a = 1.0f) {
  const float r = 6 * u;
  dl()->AddRectFilled(ImVec2(x0 - 4 * u, y0 - 4 * u), ImVec2(x1 + 4 * u, y1 + 4 * u), alpha(IM_COL32(127, 134, 150, 255), a), r + 4 * u);
  dl()->AddRectFilled(ImVec2(x0 - 2 * u, y0 - 2 * u), ImVec2(x1 + 2 * u, y1 + 2 * u), alpha(IM_COL32(29, 32, 41, 255), a), r + 2 * u);
  dl()->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), alpha(IM_COL32(201, 206, 216, 255), a), r);
  const float b = 2 * u;
  dl()->AddRectFilledMultiColor(ImVec2(x0 + b, y0 + b), ImVec2(x1 - b, y1 - b), alpha(IM_COL32(14, 20, 48, 236), a),
                                alpha(IM_COL32(14, 20, 48, 236), a), alpha(IM_COL32(4, 6, 18, 242), a), alpha(IM_COL32(4, 6, 18, 242), a));
}

// ---------------------------------------------------------------- the input line
void input_line(float x0, float y0, float x1, float y1, float u, float px, const chat::Typer* t, double time, bool show_name) {
  name_plate(x0, y0, x1, y1, u);
  const float pad = 16 * u, cy = (y0 + y1) * 0.5f, ty = cy - px * 0.5f;
  if (!t) {
    const char* idle = "Y: Chat    U: Team";
    practice_menu::text(dl(), x0 + pad, ty, px, kHint, idle, 0.0f, true);   // left aligned, as the typed text
    return;
  }
  float x = x0 + pad;
  if (show_name && !t->name.empty()) {
    practice_menu::text(dl(), x, ty, px, port_colour(t->colour), t->name.c_str(), 0.0f, true);
    x += practice_menu::text_width(px, t->name.c_str()) + px * 0.45f;
  }
  const char* who = t->team ? "Team:" : "All:";
  practice_menu::text(dl(), x, ty, px, t->team ? kGold : IM_COL32(214, 218, 226, 255), who, 0.0f, true);
  x += practice_menu::text_width(px, who) + px * 0.45f;
  // The emoji button at the end (the picker opens on it).
  const float eb = px * 1.1f, ex = x1 - pad - eb;
  if (ImTextureData* e = emoji_texture("\xF0\x9F\x99\x82")) dl()->AddImage(e->GetTexRef(), ImVec2(ex, cy - eb * 0.5f), ImVec2(ex + eb, cy + eb * 0.5f),
                                                                           ImVec2(0, 0), ImVec2(1, 1), alpha(kWhite, t->picker ? 1.0f : 0.8f));
  // The text, its tail when it is longer than the field, then the caret.
  const float room = ex - px * 0.4f - x;
  std::vector<Piece> ps;
  pieces_of(t->text, kWhite, px, ps);
  float total = 0;
  for (const auto& p : ps) total += p.w;
  size_t first = 0;
  while (first < ps.size() && total > room - px * 0.3f) total -= ps[first++].w;
  std::vector<Piece> tail(ps.begin() + (long)first, ps.end());
  dl()->PushClipRect(ImVec2(x, y0), ImVec2(ex, y1), true);
  draw_row(tail, x, ty, px, 1.0f);
  if (std::fmod(time, 1.0) < 0.6) {
    const float cx = x + total + px * 0.08f;
    dl()->AddRectFilled(ImVec2(cx, cy - px * 0.52f), ImVec2(cx + std::max(2.0f, 3 * u), cy + px * 0.52f), kWhite);
  }
  dl()->PopClipRect();
}

// ---------------------------------------------------------------- the feed
struct Shown { const chat::Line* line; float a; };
std::vector<Shown> shown_lines(const chat::View& v, bool open, size_t most) {
  std::vector<Shown> out;
  for (const auto& l : v.lines) {
    float a = 1.0f;
    if (!open) {
      if (l.age >= 10.0f) continue;
      if (l.age > 8.0f) a = (10.0f - l.age) / 2.0f;
    }
    out.push_back({&l, a});
  }
  if (out.size() > most) out.erase(out.begin(), out.end() - (long)most);
  return out;
}

// Lines stacked up from `bottom`, inside x0..x1 (`right`: each row ends at x1). Returns the top used.
float feed_up(const std::vector<Shown>& lines, float x0, float x1, float bottom, float top_limit, float px, bool right, bool two_row = false,
              float* used_x0 = nullptr, float* used_x1 = nullptr) {
  const float lh = px * 1.32f, gap = two_row ? px * 0.5f : px * 0.12f;
  float y = bottom;
  for (size_t k = lines.size(); k-- > 0;) {
    const chat::Line& l = *lines[k].line;
    std::vector<std::vector<Piece>> rows;
    if (two_row && !l.system) {
      std::vector<Piece> head, body;
      if (!l.time.empty()) pieces_of(l.time + " ", kGrey, px * 0.92f, head);
      if (l.team) { pieces_of("(Team)", team_tint(l.team_colour), px * 0.92f, head); head.push_back({Kind::Space, " ", kGrey, -1, px * 0.4f}); }
      if (l.fighter >= 0) { head.push_back({Kind::Icon, "", port_colour(l.colour), l.fighter, px * 1.0f}); head.push_back({Kind::Space, " ", kGrey, -1, px * 0.25f}); }
      pieces_of(l.name, port_colour(l.colour), px * 0.92f, head);
      pieces_of(l.text, l.team ? team_tint(l.team_colour) : kWhite, px, body);
      auto br = wrap(body, px, x1 - x0);
      rows.push_back(head);
      for (auto& r : br) rows.push_back(std::move(r));
    } else {
      rows = wrap(line_pieces(l, px), px, x1 - x0);
    }
    const float h = (float)rows.size() * lh;
    if (y - h < top_limit) break;
    y -= h;
    float ry = y;
    for (const auto& r : rows) {
      const float w = row_width(r);
      if (used_x0) *used_x0 = std::min(*used_x0, right ? x1 - w : x0);
      if (used_x1) *used_x1 = std::max(*used_x1, right ? x1 : x0 + w);
      draw_row(r, right ? x1 - w : x0, ry, (two_row && &r == &rows.front() && !l.system) ? px * 0.92f : px, lines[k].a);
      ry += lh;
    }
    y -= gap;
  }
  return y;
}

// ---------------------------------------------------------------- the picker and the controller keyboards
void picker(float x0, float x1, float bottom, float u, float px, bool fighters, int sel) {
  const int count = fighters ? (int)wire::icon_codes().size() : (int)chat::pad::emoji().size();
  const float w = x1 - x0, pad = 10 * u;
  const int cols = std::max(4, (int)std::floor((w - 2 * pad) / (px * 1.9f)));
  const float cell = (w - 2 * pad) / cols;
  const int rows = (count + cols - 1) / cols;
  const float head = px * 1.5f, h = pad * 2 + head + rows * cell;
  const float y0 = bottom - h;
  navy_plate(x0, y0, x1, bottom, u);
  float tx = x0 + pad;
  for (int k = 0; k < 2; ++k) {
    const char* name = k ? "Fighters" : "Emoji";
    const float tw = practice_menu::text_width(px * 0.85f, name) + px * 0.9f;
    const bool on = (k == 1) == fighters;
    if (on) dl()->AddRectFilled(ImVec2(tx, y0 + pad), ImVec2(tx + tw, y0 + pad + px * 1.15f), kGold, 3 * u);
    practice_menu::text(dl(), tx + px * 0.45f, y0 + pad + px * 0.1f, px * 0.85f, on ? IM_COL32(27, 19, 0, 255) : IM_COL32(201, 207, 220, 255), name, 0.0f, !on);
    tx += tw + 6 * u;
  }
  const float gy = y0 + pad + head;
  for (int i = 0; i < count; ++i) {
    const float cx = x0 + pad + (i % cols) * cell, cy = gy + (i / cols) * cell;
    if (i == sel) {
      dl()->AddRectFilled(ImVec2(cx, cy), ImVec2(cx + cell, cy + cell), IM_COL32(248, 216, 28, 80), 4 * u);
      dl()->AddRect(ImVec2(cx, cy), ImVec2(cx + cell, cy + cell), kGold, 4 * u, 0, 2 * u);
    }
    ImTextureData* t = fighters ? stock_icon(wire::icon_codes()[(size_t)i].character) : emoji_texture(chat::pad::emoji()[(size_t)i]);
    const float in = cell * 0.14f;
    if (t) dl()->AddImage(t->GetTexRef(), ImVec2(cx + in, cy + in), ImVec2(cx + cell - in, cy + cell - in));
  }
}

void mute_list(const chat::View& v, float x0, float x1, float bottom, float u, float px, int sel) {
  const float pad = 10 * u, lh = px * 1.4f;
  const int rows = std::max(1, (int)v.mute_names.size());
  const float h = pad * 2 + lh * (rows + 1);
  const float y0 = bottom - h;
  navy_plate(x0, y0, x1, bottom, u);
  practice_menu::text(dl(), x0 + pad, y0 + pad, px * 0.9f, kGrey, "Mute", 0.0f, true);
  if (v.mute_names.empty()) {
    practice_menu::text(dl(), x0 + pad, y0 + pad + lh, px, kNote, "Nobody has written yet", 0.0f, true);
    return;
  }
  for (int i = 0; i < (int)v.mute_names.size(); ++i) {
    const float y = y0 + pad + lh * (i + 1);
    if (i == sel) dl()->AddRectFilled(ImVec2(x0 + pad * 0.5f, y - px * 0.1f), ImVec2(x1 - pad * 0.5f, y + px * 1.2f), IM_COL32(248, 216, 28, 70), 3 * u);
    practice_menu::text(dl(), x0 + pad, y, px, kWhite, v.mute_names[(size_t)i].c_str(), 0.0f, true);
    if (v.mute_on[(size_t)i]) {
      const char* m = "Muted";
      practice_menu::text(dl(), x1 - pad - practice_menu::text_width(px, m), y, px, kGold, m, 0.0f, true);
    }
  }
}

// The word bar's chips: the C-stick's four directions, the partial word's completions.
float chips(const std::vector<std::string>& words, float x, float y, float x1, float u, float px) {
  static const char* const kDir[4] = {"<", "^", ">", "v"};
  float cx = x;
  for (size_t k = 0; k < words.size() && k < 4; ++k) {
    const float w = practice_menu::text_width(px, words[k].c_str()) + px * 1.6f;
    if (cx + w > x1) break;
    dl()->AddRectFilled(ImVec2(cx, y), ImVec2(cx + w, y + px * 1.3f), IM_COL32(255, 255, 255, 26), px * 0.65f);
    dl()->AddRect(ImVec2(cx, y), ImVec2(cx + w, y + px * 1.3f), IM_COL32(200, 206, 220, 110), px * 0.65f, 0, std::max(1.0f, u));
    practice_menu::text(dl(), cx + px * 0.35f, y + px * 0.15f, px * 0.8f, kGold, kDir[k], 0.0f, false);
    practice_menu::text(dl(), cx + px * 1.05f, y + px * 0.12f, px, kWhite, words[k].c_str(), 0.0f, true);
    cx += w + 6 * u;
  }
  return y + px * 1.3f;
}

void keys_grid(const chat::pad::Keyboard& k, float x0, float x1, float y, float u, float px) {
  const int cols = chat::pad::kGridCols;
  const float gap = 4 * u, cell = std::min(px * 2.0f, (x1 - x0 - gap * (cols - 1)) / cols);
  for (int r = 0; r < chat::pad::kGridRows; ++r) {
    const char* row = chat::pad::grid_row(k.symbols(), r);
    for (int c = 0; c < cols && row[c]; ++c) {
      const float cx = x0 + c * (cell + gap), cy = y + r * (cell + gap);
      const bool on = r == k.grid_row_at() && c == k.grid_col_at();
      if (on) {
        dl()->AddRectFilled(ImVec2(cx - 2 * u, cy - 2 * u), ImVec2(cx + cell + 2 * u, cy + cell + 2 * u), kWhite, 5 * u);
        dl()->AddRectFilledMultiColor(ImVec2(cx, cy), ImVec2(cx + cell, cy + cell), IM_COL32(255, 230, 74, 255), IM_COL32(255, 230, 74, 255),
                                      IM_COL32(240, 196, 20, 255), IM_COL32(240, 196, 20, 255));
      } else {
        dl()->AddRectFilledMultiColor(ImVec2(cx, cy), ImVec2(cx + cell, cy + cell), IM_COL32(38, 51, 110, 255), IM_COL32(38, 51, 110, 255),
                                      IM_COL32(20, 28, 74, 255), IM_COL32(20, 28, 74, 255));
        dl()->AddRect(ImVec2(cx, cy), ImVec2(cx + cell, cy + cell), IM_COL32(141, 150, 176, 255), 4 * u, 0, std::max(1.0f, u));
      }
      char s[2] = {row[c], 0};
      if (k.caps() && s[0] >= 'a' && s[0] <= 'z') s[0] = (char)(s[0] - 'a' + 'A');
      const float tw = practice_menu::text_width(cell * 0.6f, s);
      practice_menu::text(dl(), cx + (cell - tw) * 0.5f, cy + cell * 0.18f, cell * 0.6f, on ? IM_COL32(27, 19, 0, 255) : IM_COL32(238, 241, 247, 255), s, 0.0f, !on);
    }
  }
}

void keys_wheel(const chat::pad::Keyboard& k, float cx, float cy, float r, float u) {
  const float ps = r * 0.8f;
  const char* const* petals = chat::pad::petals(k.symbols());
  for (int i = 0; i < 8; ++i) {
    const float a = -1.5707963f + i * 0.7853982f;
    const float px = cx + r * std::cos(a), py = cy + r * std::sin(a);
    const bool on = i == k.petal();
    if (on) dl()->AddCircleFilled(ImVec2(px, py), ps * 0.5f + 3 * u, kGold, 32);
    dl()->AddCircleFilled(ImVec2(px, py), ps * 0.5f, on ? IM_COL32(38, 51, 110, 255) : IM_COL32(20, 28, 70, 225), 32);
    if (!on) dl()->AddCircle(ImVec2(px, py), ps * 0.5f, IM_COL32(154, 163, 187, 255), 32, std::max(1.0f, u));
    // Top, right, bottom, left: Y, X, A, B.
    static const float kOff[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
    static const ImU32 kBadge[4] = {IM_COL32(201, 204, 212, 255), IM_COL32(201, 204, 212, 255), IM_COL32(20, 163, 58, 255), IM_COL32(200, 36, 26, 255)};
    const float d = ps * 0.27f, fs = ps * 0.3f;
    for (int j = 0; j < 4; ++j) {
      const float lx = px + kOff[j][0] * d, ly = py + kOff[j][1] * d;
      if (on) dl()->AddCircleFilled(ImVec2(lx, ly), fs * 0.62f, kBadge[j], 20);
      char s[2] = {petals[i][j], 0};
      if (k.caps() && s[0] >= 'a' && s[0] <= 'z') s[0] = (char)(s[0] - 'a' + 'A');
      const float tw = practice_menu::text_width(fs, s);
      practice_menu::text(dl(), lx - tw * 0.5f, ly - fs * 0.5f, fs, on && j < 2 ? IM_COL32(17, 17, 17, 255) : kWhite, s, 0.0f, !on);
    }
  }
  dl()->AddCircleFilled(ImVec2(cx, cy), r * 0.32f, IM_COL32(26, 31, 46, 255), 32);
  dl()->AddCircleFilled(ImVec2(cx, cy), r * 0.32f - 2 * u, IM_COL32(176, 182, 196, 255), 32);
}

// A controller keyboard above the input line, `x0`..`x1` wide; returns its top.
float pad_keyboard(const chat::View& v, const chat::Typer& t, float x0, float x1, float bottom, float u, float px) {
  const chat::pad::Keyboard& k = t.keys;
  if (k.page() == chat::pad::Page::Picker) { picker(x0, x1, bottom, u, px, k.picker_fighters(), k.picker_index()); return bottom - px * 8; }
  if (k.page() == chat::pad::Page::Mute) { mute_list(v, x0, x1, bottom, u, px, k.mute_row()); return bottom - px * 8; }
  const float pad = 10 * u, w = x1 - x0;
  const float cpx = px * 0.85f;
  const bool grid = k.layout() == chat::pad::Layout::Grid;
  float body_h;
  if (grid) {
    const float gap = 4 * u, cell = std::min(px * 2.0f, (w - 2 * pad - gap * 9) / 10);
    body_h = 3 * cell + 2 * gap;
  } else {
    body_h = std::min(w * 0.42f, px * 9.5f);
  }
  const float legend_h = px * 1.25f, chips_h = cpx * 1.3f;
  const float h = pad * 2 + chips_h + 6 * u + body_h + 6 * u + legend_h;
  const float y0 = bottom - h;
  navy_plate(x0, y0, x1, bottom, u, 0.97f);
  float y = chips(chat::pad::word_bar(t.text), x0 + pad, y0 + pad, x1 - pad, u, cpx) + 6 * u;
  if (grid) keys_grid(k, x0 + pad, x1 - pad, y, u, px);
  else {
    const float r = body_h * 0.36f;
    keys_wheel(k, x0 + pad + body_h * 0.5f, y + body_h * 0.5f, r, u);
    // Beside the wheel: what its buttons do.
    const float lx = x0 + pad + body_h + 10 * u;
    practice_menu::legend(dl(), lx, y + body_h * 0.25f, u * 0.75f, "A:Space|B:Delete", 1.0f, true);
    practice_menu::legend(dl(), lx, y + body_h * 0.5f, u * 0.75f, "X:Capital|Y:Grid", 1.0f, true);
    practice_menu::legend(dl(), lx, y + body_h * 0.75f, u * 0.75f, "Z:123|D:Emoji", 1.0f, true);
  }
  y += body_h + 6 * u;
  practice_menu::legend(dl(), x0 + pad, y + legend_h * 0.5f, u * 0.7f, grid ? "R:Space|L:Del|Z:123|S:Send|Y:Wheel|D:Emoji" : "R:Space|L:Del|S:Send|D:Team", 1.0f, true);
  return y0;
}

// ---------------------------------------------------------------- one block: lines, keyboards, input
struct Block {
  float x0, x1, top, bottom;   // the whole block; the input line is the last row
  float plate_h;
  bool right = false;          // rows end on x1 (the corner block)
  bool two_row = false;        // name over text (the narrow side bar)
  bool always_plate = false;   // the input plate shows when nobody types (the select)
  size_t most = 6;
  bool panel = false;          // a soft dark panel under the lines (a match, chat_feed_bg 1)
  float rest_drop = 0;          // nobody typing: the lines this much lower (the select: their bottom on the card's)
  float input_dx = 0;           // the input line this much right of the lines (the select: clear of YouGame's party box)
};

// Where the lines were drawn last frame (the panel's box): the mouse grabs the chat there.
struct { float x0 = 0, y0 = 0, x1 = 0, y1 = 0; bool ok = false; } g_drawn;

void draw_block(const chat::View& v, const Block& b, float u, float px, double time) {
  g_drawn.ok = false;
  const chat::Typer* t = v.typers.empty() ? nullptr : &v.typers.front();
  const bool open = t != nullptr;
  float bottom = b.bottom + (open || b.always_plate ? 0.0f : b.rest_drop);
  if (open || b.always_plate) {
    input_line(b.x0 + b.input_dx, b.bottom - b.plate_h, b.x1 + b.input_dx, b.bottom, u, px, t, time, t && t->pad);
    bottom = b.bottom - b.plate_h - 8 * u;
  }
  // Other controllers typing at the same time: their own input lines above.
  for (size_t i = 1; i < v.typers.size(); ++i) {
    input_line(b.x0 + b.input_dx, bottom - b.plate_h, b.x1 + b.input_dx, bottom, u, px, &v.typers[i], time, true);
    bottom -= b.plate_h + 8 * u;
  }
  if (t && t->pad) bottom = pad_keyboard(v, *t, b.x0, b.x1, bottom, u, px) - 8 * u;
  else if (t && t->picker) { picker(b.x0, b.x1, bottom, u, px, t->picker_fighters, t->picker_index); return; }
  else if (t && t->mute_list) { mute_list(v, b.x0, b.x1, bottom, u, px, t->mute_row); return; }
  const auto shown = shown_lines(v, open || b.always_plate, b.most);
  if (!b.panel || shown.empty()) {
    float ux0 = b.x1, ux1 = b.x0;
    const float top = feed_up(shown, b.x0, b.x1, bottom, b.top, px, b.right, b.two_row, &ux0, &ux1);
    if (ux1 > ux0) g_drawn = {ux0, top, ux1, bottom, true};
    return;
  }
  // The panel goes under the lines: drawn after them on a lower channel, as big as the rows they took, fading with them.
  float a = 0.0f, ux0 = b.x1, ux1 = b.x0;
  for (const auto& s : shown) a = std::max(a, s.a);
  dl()->ChannelsSplit(2);
  dl()->ChannelsSetCurrent(1);
  const float top = feed_up(shown, b.x0, b.x1, bottom, b.top, px, b.right, b.two_row, &ux0, &ux1);
  dl()->ChannelsSetCurrent(0);
  if (ux1 > ux0) {
    const float m = px * 0.45f;
    dl()->AddRectFilled(ImVec2(ux0 - m, top + px * 0.12f - m * 0.6f), ImVec2(ux1 + m, bottom + m * 0.6f),
                        alpha(IM_COL32(6, 9, 26, 165), a), px * 0.35f);
    g_drawn = {ux0 - m, top, ux1 + m, bottom + m * 0.6f, true};
  }
  dl()->ChannelsMerge();
}

// ---------------------------------------------------------------- moving the chat in a match (owner 11-29)
// The mouse grabs the chat where its lines are and drops it anywhere on the picture; it then stays there
// (position 5, saved with the settings). A faint outline shows while it is held.
void drag(const chat::View& v, const Frame& f, const Block& b, float gw, float gh) {
  static bool held = false;
  static float off_x = 0, off_y = 0;
  const ImGuiIO& io = ImGui::GetIO();
  ImVec2 m = io.MousePos;
  bool clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left), down = ImGui::IsMouseDown(ImGuiMouseButton_Left);
  {   // Tests only (MELEE_TEST_CHAT_DRAG=<x>,<y>, fractions of the picture): the mouse grabs the chat's middle once
      // it shows in a match and carries it there over 30 frames, then lets go, as a player's drag would.
    static int step = -1;
    static float gx = 0, gy = 0, tx = 0, ty = 0;
    static const char* want = host::test_env::getenv("MELEE_TEST_CHAT_DRAG");
    if (want && *want && step < 32 && (step >= 0 || g_drawn.ok)) {
      if (step < 0) {
        gx = (g_drawn.x0 + g_drawn.x1) * 0.5f; gy = (g_drawn.y0 + g_drawn.y1) * 0.5f;
        float fx = 0.5f, fy = 0.5f;
        std::sscanf(want, "%f,%f", &fx, &fy);
        tx = f.game_x0 + fx * gw; ty = f.game_y0 + fy * gh;
        host::log("chat: test drag from %.0f,%.0f to %.0f,%.0f", gx, gy, tx, ty);
      }
      ++step;
      const float k = std::clamp((step - 2) / 28.0f, 0.0f, 1.0f);   // pressed on the chat first, then carried
      m = ImVec2(gx + (tx - gx) * k, gy + (ty - gy) * k);
      clicked = step == 1; down = step <= 30;
      if (step == 31) host::log("chat: test drag let go");
    }
  }
  if (!held) {
    if (!g_drawn.ok || !clicked || io.WantCaptureMouse) return;
    if (m.x < g_drawn.x0 || m.x > g_drawn.x1 || m.y < g_drawn.y0 || m.y > g_drawn.y1) return;
    held = true;
    off_x = b.x1 - m.x; off_y = b.bottom - m.y;   // the grab point stays under the mouse
  }
  if (!down) { held = false; chat::mark_settings_changed(); return; }
  chat::Settings s = v.settings;
  const float w = b.x1 - b.x0;
  s.feed_position = 5;
  s.feed_x = std::clamp((m.x + off_x - f.game_x0) / std::max(1.0f, gw), std::min(1.0f, w / std::max(1.0f, gw)), 1.0f);
  s.feed_y = std::clamp((m.y + off_y - f.game_y0) / std::max(1.0f, gh), 0.1f, 1.0f);
  chat::set_settings(s);
  if (g_drawn.ok) dl()->AddRect(ImVec2(g_drawn.x0, g_drawn.y0), ImVec2(g_drawn.x1, g_drawn.y1), IM_COL32(214, 218, 226, 140), 6.0f, 0, 2.0f);
}

// ---------------------------------------------------------------- bubbles over the fighters
// A short line (or only emoji and fighter icons) from a player in the match pops up over their P1-P4
// tag for 3 s, in their port colour, kept on the picture when the fighter is off it.
void bubbles(const chat::View& v, const Frame& f, float u, float px) {
  if (!f.in_match || v.settings.bubbles == 0) return;
  const float gw = f.game_x1 - f.game_x0, gh = f.game_y1 - f.game_y0;
  int done = 0;   // one bubble a port: its newest line
  for (size_t k = v.lines.size(); k-- > 0;) {
    const chat::Line& l = v.lines[k];
    if (l.age >= 3.0f) break;
    if (l.system || l.port < 0 || l.port > 3 || (done & (1 << l.port))) continue;
    const Frame::Tag& tag = f.tags[l.port];
    if (!tag.on) continue;
    std::vector<Piece> ps;
    pieces_of(l.text, kWhite, px, ps);
    bool icons_only = true;
    for (const auto& p : ps) if (p.kind != Kind::Emoji && p.kind != Kind::Icon && p.kind != Kind::Space) icons_only = false;
    if (!icons_only && (v.settings.bubbles < 2 || wire::char_count(l.text) > 24)) continue;
    done |= 1 << l.port;
    const float bpx = icons_only ? px * 1.35f : px;
    if (icons_only) { ps.clear(); pieces_of(l.text, kWhite, bpx, ps); }
    const float w = row_width(ps), pad = 10 * u, h = bpx * 1.45f;
    const float a = l.age > 2.5f ? (3.0f - l.age) / 0.5f : 1.0f;
    float cx = f.game_x0 + tag.x / 640.0f * gw;
    float bottom = f.game_y0 + tag.y / 480.0f * gh - 26 * u;
    cx = std::clamp(cx, f.game_x0 + w * 0.5f + pad + 8 * u, f.game_x1 - w * 0.5f - pad - 8 * u);
    bottom = std::clamp(bottom, f.game_y0 + h + 12 * u, f.game_y0 + 760 * u);   // never down on the HUD (stocks from about 800)
    const float x0 = cx - w * 0.5f - pad, x1 = cx + w * 0.5f + pad, y0 = bottom - h;
    const ImU32 rim = alpha(port_colour(l.colour), a);
    dl()->AddRectFilled(ImVec2(x0 - 2 * u, y0 - 2 * u), ImVec2(x1 + 2 * u, bottom + 2 * u), rim, 6 * u);
    dl()->AddRectFilledMultiColor(ImVec2(x0, y0), ImVec2(x1, bottom), alpha(IM_COL32(18, 26, 60, 240), a), alpha(IM_COL32(18, 26, 60, 240), a),
                                  alpha(IM_COL32(6, 9, 26, 245), a), alpha(IM_COL32(6, 9, 26, 245), a));
    dl()->AddTriangleFilled(ImVec2(cx - 9 * u, bottom + 1 * u), ImVec2(cx + 9 * u, bottom + 1 * u), ImVec2(cx, bottom + 12 * u), rim);
    draw_row(ps, cx - w * 0.5f, y0 + (h - bpx) * 0.5f - bpx * 0.05f, bpx, a);
  }
}

}  // namespace


// Melee's own Zelda/Sheik switch sits right of P1's card, where the chat line is, while P1 has Zelda (18) or Sheik
// (19) (owner 11-30, Furby's report): the line keeps its place across and stands just above the switch instead.
float sheik_lift(const Frame& f) {
  const int p1 = host::g_css_p1_fighter.load(std::memory_order_relaxed);
  return f.css && (p1 == 18 || p1 == 19) ? 81.0f : 0.0f;
}

// The voice icons on the Friends lobby's doors (owner 12-04, picks VM1 default and VM2): only players with voice on
// (their build said so; you when yours is on). Drawn to the owner's mockups (mu991/friends-mockups/voice1204.py) at
// their numbers, in pixels of the 1314 x 1080 picture: VM1 a round badge (radius 19, 3 px ring, dark fill) whose
// centre is 26 px in from the door's right and 26 px under its top, a 22 px speaker in it; VM2 a 34 x 38 chip, 44 px
// in from the door's right on its bottom strip, a 22 px mic. Green with arcs while they talk, red and crossed while
// muted here, white otherwise. Doors: the six-door select (a six-seat room) spans 88 + 192.2 n to 270 + 192.2 n from
// a top at 580 (measured on the mockup and on the game's own capture); the 4-door one 42.4 + 140.2 n to
// 175.8 + 140.2 n of 640, its top at 258 of 480.
void door_voice_icons(const Frame& f) {
  const host::voice::Settings vs = host::voice::settings();
  static const int test_talk = [] { const char* v = host::test_env::getenv("MELEE_TEST_VOICE_TALK"); return v ? std::atoi(v) : 0; }();
  static const int test_on = [] { const char* v = host::test_env::getenv("MELEE_TEST_VOICE_ON"); return v ? std::atoi(v) : 0; }();
  static const int test_six = [] { const char* v = host::test_env::getenv("MELEE_TEST_VOICE_SIX"); return v ? std::atoi(v) : 0; }();
  if ((!test_on && (!f.css || !f.many_doors)) || vs.door_icons == 2) return;   // hidden runs: MELEE_TEST_VOICE_ON=<port bits> on any select
  const float gw = f.game_x1 - f.game_x0, gh = f.game_y1 - f.game_y0;
  if (gw < 100 || gh < 100) return;
  const float u = gh / 1080.0f, mid = (f.game_x0 + f.game_x1) / 2, unit = f.wide ? gh * 4.0f / 3.0f / 640.0f : gw / 640.0f;
  // a point of the 1314 x 1080 picture (640 x 480 units scaled 2.053)
  auto X = [&](float x) { return mid + (x / 2.053125f - 320.0f) * unit; };
  auto Y = [&](float y) { return f.game_y0 + y * u; };
  const bool six = test_six != 0 || f.six_doors;
  const int doors = six ? 6 : 4;
  const int self = host::voice::local_player();
  const ImU32 kGreen = IM_COL32(88, 230, 120, 255), kRed = IM_COL32(240, 70, 70, 255), kWhite = IM_COL32(255, 255, 255, 255);
  for (int p = 0; p < doors; ++p) {
    const bool on = (test_on >> p) & 1 ? true : p == self ? vs.enabled : host::voice::voice_on(p);
    if (!on) continue;
    const bool talking = (test_talk >> p) & 1 ? true : p == self ? host::voice::sending() : host::voice::talking(p);
    const bool muted = p == self ? vs.muted : host::voice::muted(p);
    // the door's right edge and top, in picture pixels
    const float right = six ? 270.0f + 192.2f * p : (175.8f + 140.2f * p) * 2.053125f;
    const float top = six ? 580.0f : 258.0f * 2.25f;
    if (vs.door_icons == 0) {   // VM1
      const float cx = X(right - 26), cy = Y(top + 26), r = 19 * u;
      const ImU32 ring = talking ? kGreen : muted ? kRed : IM_COL32(220, 220, 230, 255);
      const ImU32 glyph = talking ? kGreen : kWhite;
      dl()->AddCircleFilled(ImVec2(cx, cy), r + 1.5f * u, IM_COL32(20, 20, 30, 230), 40);
      dl()->AddCircle(ImVec2(cx, cy), r, ring, 40, 3.0f * u);
      // the speaker, 22 px, its box from (cx - 13, cy - 11)
      const float s = 22 * u, x = cx - 13 * u, y = cy - 11 * u;
      dl()->AddRectFilled(ImVec2(x, y + s * 0.35f), ImVec2(x + s * 0.29f, y + s * 0.65f), glyph);
      const ImVec2 cone[4] = {ImVec2(x + s * 0.28f, y + s * 0.35f), ImVec2(x + s * 0.58f, y + s * 0.08f), ImVec2(x + s * 0.58f, y + s * 0.92f), ImVec2(x + s * 0.28f, y + s * 0.65f)};
      dl()->AddConvexPolyFilled(cone, 4, glyph);
      if (talking)
        for (int k = 0; k < 2; ++k) {
          const float pulse = k == 0 ? 1.0f : 0.55f + 0.45f * std::sin((float)f.time * 9.0f);
          dl()->PathArcTo(ImVec2(x + s * 0.55f, y + s * 0.5f), s * (0.28f + 0.2f * k), -0.873f, 0.873f, 12);
          dl()->PathStroke((glyph & 0x00FFFFFF) | ((ImU32)(255 * pulse) << 24), 0, 2.0f * u);
        }
      if (muted) {
        const float w = 3.0f * u;
        dl()->AddLine(ImVec2(x + s * 0.66f, y + s * 0.3f), ImVec2(x + s * 1.02f, y + s * 0.7f), kRed, w);
        dl()->AddLine(ImVec2(x + s * 0.66f, y + s * 0.7f), ImVec2(x + s * 1.02f, y + s * 0.3f), kRed, w);
      }
    } else {   // VM2: on the door's bottom strip
      const float bottom = six ? 944.0f : 427.0f * 2.25f;
      const float x0 = X(right - 44), y0 = Y(bottom), w = 34 * u, h = 38 * u;
      const ImU32 ring = talking ? kGreen : muted ? kRed : kWhite;
      dl()->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + w, y0 + h), IM_COL32(16, 16, 24, 235), 8 * u);
      dl()->AddRect(ImVec2(x0, y0), ImVec2(x0 + w, y0 + h), ring, 8 * u, 0, 2.0f * u);
      const float s = 22 * u, mx = x0 + 7 * u, my = y0 + 6 * u, t = 2.0f * u;
      dl()->AddRectFilled(ImVec2(mx + s * 0.32f, my), ImVec2(mx + s * 0.68f, my + s * 0.62f), ring, s * 0.18f);
      dl()->PathArcTo(ImVec2(mx + s * 0.5f, my + s * 0.525f), s * 0.32f, 0.0f, 3.14159f, 14);
      dl()->PathStroke(ring, 0, t);
      dl()->AddLine(ImVec2(mx + s * 0.5f, my + s * 0.8f), ImVec2(mx + s * 0.5f, my + s * 0.95f), ring, t);
      if (muted) dl()->AddLine(ImVec2(mx + s * 0.1f, my + s * 0.05f), ImVec2(mx + s * 0.9f, my + s * 0.95f), kRed, 3.0f * u);
    }
  }
}

// The owner's pick KP2 (kick1204.py KP2r): the menu on another person's door, in PC1's look: rows on dark plates
// (10, 10, 14) with a grey edge, the selected row orange (255, 144, 0) with dark letters; Message, then for the host
// Promote and Kick. Its place, in the 1280 x 960 capture of the mockup (KP2r): right under the door's HMN tag, rows
// 38 px tall, 44 apart, the first at y 548 (six doors: door n's left edge 135 + 171.5 n, 158 wide).
void door_menu(const Frame& f) {
  const int door = f.menu_door, row = f.menu_row; const bool host = f.menu_host;
  if (!f.css || !f.many_doors || door < 0) return;
  const float gw = f.game_x1 - f.game_x0, gh = f.game_y1 - f.game_y0;
  if (gw < 100 || gh < 100) return;
  practice_menu::font_ensure();
  const float k = gh / 960.0f;   // the mockup's pixels
  auto X = [&](float x) { return f.game_x0 + (x - 64.0f * 1280.0f / 1440.0f) * k; };   // its picture 1168 wide from x 56
  auto Y = [&](float y) { return f.game_y0 + y * k; };
  const float left = f.six_doors ? 135.0f + 171.5f * door : 117.0f + 289.0f * door, w = f.six_doors ? 158.0f : 260.0f;
  const char* const names[3] = {"Message", "Promote", "Kick"};
  const int rows = host ? 3 : 1;
  for (int r = 0; r < rows; ++r) {
    const float x0 = X(left + 6), x1 = X(left + w - 6), y0 = Y(548 + r * 44), y1 = Y(548 + r * 44 + 38);
    const bool on = r == row;
    dl()->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), on ? IM_COL32(255, 144, 0, 255) : IM_COL32(10, 10, 14, 235), 5 * k);
    dl()->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), on ? IM_COL32(165, 108, 25, 255) : IM_COL32(150, 150, 160, 255), 5 * k, 0, 2 * k);
    const float px = 17 * k, tw = practice_menu::text_width(px, names[r]);
    practice_menu::text(dl(), (x0 + x1) / 2 - tw / 2, (y0 + y1) / 2 - px / 2, px, on ? IM_COL32(20, 12, 6, 255) : IM_COL32(255, 255, 255, 255),
                        names[r], 0.0f, true);
  }
}

void frame(const Frame& f) {
  const chat::View v = chat::view();
  const float gw = f.game_x1 - f.game_x0, gh = f.game_y1 - f.game_y0;
  if (gw < 100 || gh < 100) return;
  const float u = gh / 1080.0f;
  // The select's "User <name>" block is the game's own on YouGame selects too (1.0.40 on): never drawn here.
  if (f.css && !v.settings.css_show) return;   // the player hid chat on the select
  if (v.settings.mode == chat::kOff) return;
  if (!chat::hud_shows(chat::kHudChat)) return;   // Settings > Online > Online HUD (owner 12-04)
  // No chat yet (nobody connected): nothing at all (owner 11-30: no "Chat opens when you're matched" line).
  if (!v.available && v.typers.empty()) return;
  practice_menu::font_ensure();
  const float size_k = v.settings.feed_size == 0 ? 0.86f : v.settings.feed_size == 2 ? 1.22f : 1.0f;
  const float px = 19.0f * u * size_k;
  // The captures the layout was measured on: 1440x1080 with the picture 1314 wide from x 63.
  const auto X = [&](float x) { return f.game_x0 + (x - 63.0f) * gw / 1314.0f; };
  const auto Y = [&](float y) { return f.game_y0 + y * u; };
  const float bar = f.game_x0;              // the black bar left of the picture
  const bool bars = bar >= 180.0f * u;      // wide enough for the side bar (16:9 and wider)
  const float plate_h = std::max(px * 2.0f, 40.0f * u);
  Block b{};
  b.plate_h = plate_h;

  // Where: the select, or a match (and the results, watching: the match's places).
  int place = 0;   // 0 under the name, 1 side bar, 2 bottom drawer, 3 corner, 4 top right
  if (f.css) {
    place = v.settings.css_place == 1 ? 1 : v.settings.css_place == 2 ? 2 : (v.local_players > 1 || f.many_doors ? 1 : 0);
    if (place == 1 && !bars) place = 2;
  } else {
    const int pos = v.settings.feed_position;
    const bool crowded = v.match_players > 2;
    place = pos == 5 ? 5 : pos == 1 ? 3 : pos == 2 ? 1 : pos == 3 ? 4 : pos == 4 ? 2 : (crowded ? 1 : 3);
    if (place == 1 && !bars) place = 4;
  }
  switch (place) {
    case 0: {   // under "User <name>", the input at the card's foot (True 16:9: from the select's middle, as above)
      b.x0 = f.wide ? f.game_x0 + gw * 0.5f + (508.0f - 720.0f) * u : X(508);
      b.x1 = f.wide ? f.game_x0 + gw * 0.5f + (835.0f - 720.0f) * u : X(835);
      b.top = Y(f.ranked ? 852 : 690);
      b.bottom = Y(1008 - sheik_lift(f));
      b.plate_h = Y(1008) - Y(961);
      b.most = 8;
      b.rest_drop = 18.0f * u;   // the last line's letters end on the card's bottom edge (owner 11-29, measured)
      break;
    }
    case 1: {   // the bar left of the picture: the lines straight on the black, the input line under them
      const float in = 14 * u;
      b.x0 = in; b.x1 = bar - in; b.top = Y(80); b.bottom = Y(1000);
      b.most = 14;
      break;
    }
    case 2: {   // the drawer at the very bottom, under the name plates, only while typing
      if (v.typers.empty()) {
        // Closed: the newest line fades along the bottom edge for a while.
        const auto last = shown_lines(v, false, 1);
        feed_up(last, X(85), X(1355), Y(1072), Y(990), px * 0.95f, false);
        return;
      }
      const float y0 = Y(962), y1 = f.game_y1;
      dl()->AddRectFilledMultiColor(ImVec2(f.game_x0, y0), ImVec2(f.game_x1, y1), IM_COL32(10, 14, 36, 235), IM_COL32(10, 14, 36, 235),
                                    IM_COL32(4, 6, 18, 247), IM_COL32(4, 6, 18, 247));
      dl()->AddRectFilled(ImVec2(f.game_x0, y0), ImVec2(f.game_x1, y0 + 3 * u), IM_COL32(163, 167, 176, 255));
      b.x0 = X(85); b.x1 = X(1355); b.top = y0 + 6 * u; b.bottom = y1 - 6 * u;
      b.most = 2;
      break;
    }
    case 3: {   // the very bottom-right corner, the input level with the name tags
      b.x0 = X(820); b.x1 = X(1340); b.top = Y(560); b.bottom = Y(1046);
      b.right = true;
      b.most = 5;
      break;
    }
    case 5: {   // where the player dragged it: its bottom right corner there, the corner block's size
      const float w = X(1340) - X(820), h = Y(1046) - Y(560);
      b.x1 = f.game_x0 + v.settings.feed_x * gw; b.x0 = b.x1 - w;
      b.bottom = f.game_y0 + v.settings.feed_y * gh; b.top = b.bottom - h;
      b.right = true;
      b.most = 5;
      break;
    }
    default: {   // top right under the timer row
      b.x0 = X(880); b.x1 = X(1340); b.top = Y(190); b.bottom = Y(470);
      b.right = true;
      b.most = 4;
      // The input line goes under the lines here: drawn by the block at its bottom.
      break;
    }
  }
  b.panel = !f.css && v.settings.feed_bg == 1;
  draw_block(v, b, u, px, f.time);
  if (!f.css && place != 2) drag(v, f, b, gw, gh);
  bubbles(v, f, u, px);
}

}  // namespace chat_overlay

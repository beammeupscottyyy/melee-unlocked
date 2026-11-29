// Chat: the controller keyboards (the petal wheel and the letter grid) as a pure model, one per
// controller that opened chat. step() takes the controller as the game would have read it this frame
// and changes the line being typed; the overlay draws state(). Tested in tests/chat_wire_test.cpp.
//
// Both keyboards: R space, L delete, Z numbers and symbols, START send (on an empty line: close),
// the C-stick one of the four words of the word bar (left, up, right, down), Y switch wheel / grid,
// X capitals for the next letter, D-pad Up All / Team, D-pad Down emoji and fighter icons, D-pad Left
// the mute list. Z + D-pad Up (the opening chord) closes it again.
//   Wheel: the stick picks one of eight petals (up first, then clockwise); each petal's four
//   characters sit where Y, X, A and B are (top, right, bottom, left). Stick in the middle: A space,
//   B delete.
//   Grid: the stick moves the cursor (it wraps), A types, B deletes.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "chat_wire.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace chat::pad {

// GameCube button bits as the game reads them.
constexpr uint16_t kLeft = 0x0001, kRight = 0x0002, kDown = 0x0004, kUp = 0x0008, kZ = 0x0010, kR = 0x0020,
                   kL = 0x0040, kA = 0x0100, kB = 0x0200, kX = 0x0400, kY = 0x0800, kStart = 0x1000;

struct In { uint16_t buttons = 0; int8_t sx = 0, sy = 0, cx = 0, cy = 0; uint8_t l = 0, r = 0; };

// Eight petals of four (top, right, bottom, left = Y, X, A, B), letters and the symbol page.
inline const char* const* petals(bool symbols) {
  static const char* const kLetters[8] = {"abcd", "efgh", "ijkl", "mnop", "qrst", "uvwx", "yz.,", "?!'@"};
  static const char* const kSymbols[8] = {"1234", "5678", "90-+", "!?#&", "()/:", "*=_~", "<>\"%", "$;^@"};
  return symbols ? kSymbols : kLetters;
}
constexpr int kGridCols = 10, kGridRows = 3;
inline const char* grid_row(bool symbols, int row) {
  static const char* const kLetters[kGridRows] = {"abcdefghij", "klmnopqrst", "uvwxyz.,?!"};
  static const char* const kSymbols[kGridRows] = {"1234567890", "-+=/:;'\"()", "@#&*%$_~<>"};
  return (symbols ? kSymbols : kLetters)[std::clamp(row, 0, kGridRows - 1)];
}

// The emoji page (UTF-8) and the fighters page (wire::icon_codes order).
inline const std::vector<std::string>& emoji() {
  static const std::vector<std::string> k = {
      "\xF0\x9F\x91\x8B", "\xF0\x9F\x91\x8D", "\xF0\x9F\x98\x82", "\xF0\x9F\x94\xA5", "\xE2\x9D\xA4\xEF\xB8\x8F", "\xF0\x9F\x8E\xAE",
      "\xF0\x9F\xA4\x9D", "\xF0\x9F\x8E\x89", "\xF0\x9F\x98\xAD", "\xF0\x9F\x92\x80", "\xF0\x9F\x99\x8F", "\xF0\x9F\x91\x8F",
      "\xF0\x9F\xA4\x94", "\xF0\x9F\x98\x8E", "\xF0\x9F\x98\xA1", "\xF0\x9F\x98\xA2", "\xF0\x9F\x98\xB1", "\xF0\x9F\xA5\xB3",
      "\xF0\x9F\x92\xAA", "\xF0\x9F\x91\x80", "\xF0\x9F\x8F\x86", "\xE2\xAD\x90", "\xF0\x9F\x92\xAF", "\xE2\x9A\xA1",
      "\xF0\x9F\x98\x80", "\xF0\x9F\x98\x85", "\xF0\x9F\x98\x89", "\xF0\x9F\x98\x8D", "\xF0\x9F\x98\x90", "\xF0\x9F\x98\xB4",
      "\xF0\x9F\x99\x83", "\xF0\x9F\x91\x8E"};
  return k;
}
constexpr int kPickerCols = 8;

// Quick words with nothing typed, and the words the bar completes from.
inline const std::vector<std::string>& quick_words() {
  static const std::vector<std::string> k = {"gg", "gl hf", "one more?", "nice"};
  return k;
}
inline const std::vector<std::string>& vocabulary() {
  static const std::vector<std::string> k = {
      "gg", "ggs", "gl", "hf", "wp", "ty", "np", "lol", "lmao", "nice", "nt", "brb", "ready", "rematch", "one", "more",
      "again", "good", "game", "games", "great", "well", "played", "thanks", "thank", "you", "your", "yes", "yeah", "no",
      "nope", "ok", "okay", "sure", "sorry", "my", "bad", "lag", "laggy", "ping", "delay", "fun", "fast", "close", "clutch",
      "combo", "combos", "edgeguard", "edgeguards", "edge", "ledge", "recovery", "tech", "chase", "shine", "waveshine",
      "wavedash", "dash", "dance", "multishine", "shield", "grab", "throw", "smash", "spike", "stock", "stocks", "set",
      "sets", "best", "of", "three", "five", "bo3", "bo5", "doubles", "singles", "teams", "team", "left", "right", "top",
      "plat", "platform", "stage", "battlefield", "final", "destination", "dreamland", "yoshis", "story", "fountain",
      "pokemon", "stadium", "main", "mains", "secondary", "switch", "counterpick", "pick", "what", "when", "where", "who",
      "why", "how", "that", "this", "the", "was", "wow", "insane", "sick", "cracked", "clean", "crazy", "hello", "hi",
      "hey", "bye", "later", "night", "sleep", "now", "wait", "minute", "min", "quick", "last", "after", "before", "play",
      "playing", "practice", "warm", "up", "let", "lets", "go", "come", "on", "and", "for", "with", "have", "had",
      "fox", "falco", "marth", "sheik", "puff", "peach", "falcon", "ics", "samus", "pikachu", "luigi", "yoshi", "doc",
      "ganon", "link", "mario"};
  return k;
}

// The current partial word (the letters after the last space) and the bar's four words for it.
inline std::string partial_word(const std::string& text) {
  const size_t sp = text.find_last_of(' ');
  return sp == std::string::npos ? text : text.substr(sp + 1);
}
inline std::vector<std::string> word_bar(const std::string& text) {
  const std::string part = partial_word(text);
  if (part.empty()) return quick_words();
  std::string low;
  for (char c : part) low += (char)std::tolower((unsigned char)c);
  std::vector<std::string> out;
  for (const auto& w : vocabulary())
    if (w.size() > low.size() && w.compare(0, low.size(), low) == 0) {
      out.push_back(w);
      if (out.size() == 4) break;
    }
  for (const auto& w : quick_words()) {   // too few completions: the quick words fill the bar
    if (out.size() == 4) break;
    if (std::find(out.begin(), out.end(), w) == out.end()) out.push_back(w);
  }
  return out;
}

enum class Layout : uint8_t { Wheel = 0, Grid = 1 };
enum class Page : uint8_t { Keys = 0, Picker = 1, Mute = 2 };

// What one step asks of the chat beyond the line itself.
struct Result {
  bool send = false;        // START with text: send the line
  bool close = false;       // the chord again, START or B on an empty line
  bool team_toggled = false;
  bool layout_changed = false;
  int mute_pick = -1;       // the mute list's row A was pressed on
};

class Keyboard {
 public:
  Keyboard(Layout layout = Layout::Wheel) : layout_(layout) {}

  // The petal the stick points at (0 up, clockwise), -1 in the middle.
  static int petal_of(int8_t sx, int8_t sy) {
    const float x = sx, y = sy;
    if (x * x + y * y < 45.0f * 45.0f) return -1;
    float a = std::atan2(x, y) * 57.29578f;   // 0 up, clockwise (stick y is up-positive)
    if (a < 0) a += 360.0f;
    return (int)std::floor((a + 22.5f) / 45.0f) % 8;
  }

  // One frame. `held` is the controller now; the edges come from the frame before.
  Result step(const In& now, std::string& text, bool& team, int mute_rows = 0) {
    Result r;
    const uint16_t pressed = now.buttons & ~prev_.buttons;
    const int cdir = c_direction(now), cprev = c_direction(prev_);
    const bool cflick = cdir >= 0 && cprev < 0;
    petal_ = layout_ == Layout::Wheel && page_ == Page::Keys ? petal_of(now.sx, now.sy) : -1;
    // The opening chord closes it from any page.
    if ((now.buttons & kZ) && (pressed & kUp)) { r.close = true; prev_ = now; return r; }
    if (page_ == Page::Picker) { step_picker(now, pressed, text); prev_ = now; return r; }
    if (page_ == Page::Mute) {
      move_cursor(now, mute_row_, mute_rows, true);
      if (pressed & kA && mute_rows > 0) r.mute_pick = mute_row_;
      if (pressed & (kB | kLeft)) page_ = Page::Keys;
      prev_ = now;
      return r;
    }
    if (pressed & kUp) { team = !team; r.team_toggled = true; }
    if (pressed & kDown) { page_ = Page::Picker; pick_ = 0; }
    if (pressed & kLeft) { page_ = Page::Mute; mute_row_ = 0; }
    if (pressed & kZ) symbols_ = !symbols_;
    if (pressed & kR) type(text, ' ');
    if (pressed & kL) wire::pop_char(text);
    if (cflick) {
      const auto bar = word_bar(text);
      if (cdir < (int)bar.size()) take_word(text, bar[(size_t)cdir]);
    }
    if (pressed & kStart) {
      if (wire::sanitize(text).empty()) r.close = true;
      else r.send = true;
    }
    if (layout_ == Layout::Wheel) {
      if (petal_ >= 0) {
        const char* chars = petals(symbols_)[petal_];
        if (pressed & kY) type(text, chars[0]);
        if (pressed & kX) type(text, chars[1]);
        if (pressed & kA) type(text, chars[2]);
        if (pressed & kB) type(text, chars[3]);
      } else {
        if (pressed & kA) type(text, ' ');
        if (pressed & kB) { if (text.empty()) r.close = true; else wire::pop_char(text); }
        if (pressed & kX) caps_ = !caps_;
        if (pressed & kY) { layout_ = Layout::Grid; r.layout_changed = true; }
      }
    } else {
      move_cursor(now, row_, kGridRows, false);
      move_cursor_x(now);
      if (pressed & kA) type(text, grid_row(symbols_, row_)[col_]);
      if (pressed & kB) { if (text.empty()) r.close = true; else wire::pop_char(text); }
      if (pressed & kX) caps_ = !caps_;
      if (pressed & kY) { layout_ = Layout::Wheel; r.layout_changed = true; }
    }
    prev_ = now;
    return r;
  }

  // The first frame: the chord's own buttons are not presses.
  void begin(const In& now) { prev_ = now; page_ = Page::Keys; hold_x_ = hold_y_ = 0; }

  Layout layout() const { return layout_; }
  void set_layout(Layout l) { layout_ = l; }
  Page page() const { return page_; }
  bool symbols() const { return symbols_; }
  bool caps() const { return caps_; }
  int petal() const { return petal_; }
  int grid_row_at() const { return row_; }
  int grid_col_at() const { return col_; }
  int picker_index() const { return pick_; }
  bool picker_fighters() const { return fighters_; }
  int mute_row() const { return mute_row_; }

 private:
  static int c_direction(const In& p) {
    if (std::abs((int)p.cx) < 50 && std::abs((int)p.cy) < 50) return -1;
    if (std::abs((int)p.cx) >= std::abs((int)p.cy)) return p.cx < 0 ? 0 : 2;   // left 0, right 2
    return p.cy > 0 ? 1 : 3;                                                     // up 1, down 3
  }
  void type(std::string& text, char c) {
    if (wire::char_count(text) >= wire::kMaxChars) return;
    if (caps_ && c >= 'a' && c <= 'z') { c = (char)(c - 'a' + 'A'); caps_ = false; }
    text += c;
  }
  void take_word(std::string& text, const std::string& word) {
    const std::string part = partial_word(text);
    std::string next = text.substr(0, text.size() - part.size()) + word + " ";
    if (wire::char_count(next) <= wire::kMaxChars) text = next;
  }
  // A held direction repeats: once on the push, then after 18 frames every 5.
  static bool repeat(int& hold, bool on) {
    if (!on) { hold = 0; return false; }
    ++hold;
    return hold == 1 || (hold > 18 && (hold - 18) % 5 == 0);
  }
  void move_cursor(const In& now, int& row, int rows, bool clamp_rows) {
    if (rows <= 0) return;
    const bool up = now.sy > 50, down = now.sy < -50;
    if (repeat(hold_y_, up || down)) {
      row += up ? -1 : 1;
      if (clamp_rows) row = std::clamp(row, 0, rows - 1);
      else row = (row + rows) % rows;
    }
  }
  void move_cursor_x(const In& now) {
    const bool left = now.sx < -50, right = now.sx > 50;
    if (repeat(hold_x_, left || right)) col_ = (col_ + (left ? -1 : 1) + kGridCols) % kGridCols;
  }
  void step_picker(const In& now, uint16_t pressed, std::string& text) {
    const int count = fighters_ ? (int)wire::icon_codes().size() : (int)emoji().size();
    const int cols = kPickerCols;
    const bool left = now.sx < -50, right = now.sx > 50, up = now.sy > 50, down = now.sy < -50;
    if (repeat(hold_x_, left || right)) pick_ = (pick_ + (left ? -1 : 1) + count) % count;
    if (repeat(hold_y_, up || down)) pick_ = std::clamp(pick_ + (up ? -cols : cols), 0, count - 1);
    if (pressed & (kL | kR)) { fighters_ = !fighters_; pick_ = 0; }
    if (pressed & kA) {
      const std::string add = fighters_ ? std::string(":") + wire::icon_codes()[(size_t)pick_].code + ":" : emoji()[(size_t)pick_];
      if (wire::char_count(text) + wire::char_count(add) <= wire::kMaxChars) text += add;
    }
    if (pressed & (kB | kDown)) page_ = Page::Keys;
    if (pressed & kStart) page_ = Page::Keys;
  }

  Layout layout_;
  Page page_ = Page::Keys;
  In prev_;
  bool symbols_ = false, caps_ = false, fighters_ = false;
  int petal_ = -1, row_ = 0, col_ = 0, pick_ = 0, mute_row_ = 0;
  int hold_x_ = 0, hold_y_ = 0;
};

// The opening chord: Z held and D-pad Up pressed this frame.
inline bool chord(const In& now, const In& before) {
  return (now.buttons & kZ) && (now.buttons & kUp) && !(before.buttons & kUp);
}

}  // namespace chat::pad

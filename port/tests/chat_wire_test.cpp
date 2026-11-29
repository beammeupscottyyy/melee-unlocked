// Chat: the message codec, the text rules (sanitizing, hidden words), the limits and the controller
// keyboards' input mapping (runtime/hle/chat_wire.h, runtime/hle/chat_pad.h).
// SPDX-License-Identifier: GPL-2.0-or-later
#include "chat_pad.h"
#include "chat_wire.h"

#include <cstdio>
#include <functional>
#include <string>
#include <vector>

using namespace chat;

namespace {
int g_failed = 0, g_checks = 0;
const char* g_test = "";
#define CHECK(x) do { ++g_checks; if (!(x)) { std::printf("  FAIL %s line %d: %s\n", g_test, __LINE__, #x); ++g_failed; } } while (0)

struct Case { const char* name; std::function<void()> body; };
std::vector<Case>& cases() { static std::vector<Case> c; return c; }
struct Add { Add(const char* n, std::function<void()> f) { cases().push_back({n, std::move(f)}); } };
#define TEST(name) static void name(); static Add add_##name(#name, name); static void name()

std::vector<uint8_t> bytes(const wire::Message& m) { return wire::encode(m); }

// ---- the codec ----
TEST(codec_round_trip) {
  wire::Message m;
  m.team = true; m.sender = 3; m.to = 0x05; m.seq = 0xBEEF; m.text = "gl hf :fox: \xF0\x9F\x94\xA5";
  const auto b = bytes(m);
  CHECK(b.size() == wire::kHeader + m.text.size());
  CHECK(b[0] == 'M' && b[1] == 'U' && b[2] == 'T' && b[3] == wire::kVersion);
  wire::Message out;
  CHECK(wire::decode(b.data(), b.size(), &out));
  CHECK(out.team && out.sender == 3 && out.to == 0x05 && out.seq == 0xBEEF && out.text == m.text);
}
TEST(codec_refuses) {
  wire::Message m; m.sender = 1; m.text = "hello";
  auto b = bytes(m);
  wire::Message out;
  CHECK(!wire::decode(b.data(), b.size() - 1, &out));          // short
  auto longer = b; longer.push_back('x');
  CHECK(!wire::decode(longer.data(), longer.size(), &out));    // length does not match
  auto bad = b; bad[3] = 2;
  CHECK(!wire::decode(bad.data(), bad.size(), &out));          // another version
  bad = b; bad[4] = 0x02;
  CHECK(!wire::decode(bad.data(), bad.size(), &out));          // unknown flag bits
  bad = b; bad[5] = 6;
  CHECK(!wire::decode(bad.data(), bad.size(), &out));          // no such port
  bad = b; bad[0] = 'X';
  CHECK(!wire::decode(bad.data(), bad.size(), &out));
  // A text the sender did not sanitize (a control character, a broken byte) is refused, not repaired.
  bad = b; bad[wire::kHeader + 1] = 0x07;
  CHECK(!wire::decode(bad.data(), bad.size(), &out));
  bad = b; bad[wire::kHeader + 1] = (uint8_t)0xC3;
  CHECK(!wire::decode(bad.data(), bad.size(), &out));
  // Empty text.
  wire::Message e; e.text = "   ";
  const auto eb = bytes(e);
  CHECK(!wire::decode(eb.data(), eb.size(), &out));
  CHECK(!wire::decode(nullptr, 0, &out));
}
TEST(codec_caps_length) {
  wire::Message m; m.text = std::string(300, 'a');
  const auto b = bytes(m);
  wire::Message out;
  CHECK(wire::decode(b.data(), b.size(), &out));
  CHECK(out.text.size() == wire::kMaxChars);
}

// ---- sanitizing ----
TEST(sanitize_rules) {
  CHECK(wire::sanitize("  hi   there \n\t you  ") == "hi there you");
  CHECK(wire::sanitize("a\x01" "b\x7F" "c") == "abc");
  CHECK(wire::sanitize("ok\xFF\xFEyes") == "okyes");                         // broken bytes dropped
  CHECK(wire::sanitize("\xC0\xAF") == "");                                   // an overlong slash
  CHECK(wire::sanitize("\xED\xA0\x80x") == "x");                             // a surrogate
  CHECK(wire::sanitize("abc\xE2\x80\xAE" "def") == "abcdef");                 // right-to-left override
  CHECK(wire::sanitize("a\xE2\x80\x8B" "b") == "ab");                         // zero-width space
  const std::string family = "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9";   // man, joiner, woman: kept whole
  CHECK(wire::sanitize(family) == family);
  CHECK(wire::sanitize("caf\xC3\xA9") == "caf\xC3\xA9");
  std::string many;
  for (int i = 0; i < 200; ++i) many += "\xC3\xA9";
  CHECK(wire::char_count(wire::sanitize(many)) == wire::kMaxChars);
  CHECK(wire::sanitize(std::string(119, 'a') + "   bc").size() == 120);       // the joining space counts
}
TEST(pop_char_utf8) {
  std::string s = "a\xC3\xA9\xF0\x9F\x94\xA5";
  wire::pop_char(s); CHECK(s == "a\xC3\xA9");
  wire::pop_char(s); CHECK(s == "a");
  wire::pop_char(s); CHECK(s.empty());
  wire::pop_char(s); CHECK(s.empty());
}

// ---- the limits ----
TEST(rate_limit) {
  wire::RateLimit r(3, 5000);
  CHECK(r.allow(0) && r.allow(100) && r.allow(200));
  CHECK(!r.allow(300));
  CHECK(r.wait_ms(300) == 4700);
  CHECK(!r.allow(4999));
  CHECK(r.allow(5000));      // the first has left the window
  CHECK(!r.allow(5050));
  CHECK(r.allow(5200));
}

// ---- hidden words ----
TEST(hidden_words) {
  const auto w = wire::parse_word_list("# a comment\nheck\n  darn  # trailing\n\nx\n");
  CHECK(w.count("heck") && w.count("darn") && !w.count("x"));
  CHECK(wire::mask_words("oh heck no", w) == "oh **** no");
  CHECK(wire::mask_words("HECK!", w) == "****!");
  CHECK(wire::mask_words("h3ck it", w) == "**** it");
  CHECK(wire::mask_words("heeeck", w) == "******");
  CHECK(wire::mask_words("hecks and darning", w) == "***** and *******");
  CHECK(wire::mask_words("checking", w) == "checking");     // inside another word: left alone
  CHECK(wire::mask_words("shecky", w) == "shecky");
  CHECK(wire::mask_words("gg \xF0\x9F\x94\xA5 heck", w) == "gg \xF0\x9F\x94\xA5 ****");
}

// ---- fighter icons ----
TEST(icon_codes) {
  size_t len = 0;
  CHECK(wire::icon_at(":fox: hi", 0, &len) == 2 && len == 5);
  CHECK(wire::icon_at("a :marth:", 2, &len) == 9);
  CHECK(wire::icon_at(":nobody:", 0, &len) == -1);
  CHECK(wire::icon_at("::", 0, &len) == -1);
  CHECK(wire::icon_codes().size() == 26);
}

// ---- the controller keyboards ----
pad::In stick(int8_t x, int8_t y, uint16_t buttons = 0) { pad::In i; i.sx = x; i.sy = y; i.buttons = buttons; return i; }

TEST(petal_directions) {
  CHECK(pad::Keyboard::petal_of(0, 0) == -1);
  CHECK(pad::Keyboard::petal_of(0, 80) == 0);      // up
  CHECK(pad::Keyboard::petal_of(60, 60) == 1);     // up right
  CHECK(pad::Keyboard::petal_of(80, 0) == 2);      // right
  CHECK(pad::Keyboard::petal_of(0, -80) == 4);     // down
  CHECK(pad::Keyboard::petal_of(-80, 0) == 6);     // left
  CHECK(pad::Keyboard::petal_of(-60, 60) == 7);    // up left
  CHECK(pad::Keyboard::petal_of(20, 20) == -1);    // inside the dead zone
}
TEST(wheel_types) {
  pad::Keyboard k(pad::Layout::Wheel);
  std::string text; bool team = false;
  k.begin(stick(0, 0));
  // Up petal "abcd": Y top a, X right b, A bottom c, B left d.
  k.step(stick(0, 80), text, team);
  k.step(stick(0, 80, pad::kY), text, team); k.step(stick(0, 80), text, team);
  k.step(stick(0, 80, pad::kA), text, team); k.step(stick(0, 80), text, team);
  CHECK(text == "ac");
  // Right petal "ijkl" with X: j.
  k.step(stick(80, 0, pad::kX), text, team); k.step(stick(80, 0), text, team);
  CHECK(text == "acj");
  // Middle: A space, B delete, R space, L delete.
  k.step(stick(0, 0), text, team);
  k.step(stick(0, 0, pad::kA), text, team); k.step(stick(0, 0), text, team);
  CHECK(text == "acj ");
  k.step(stick(0, 0, pad::kB), text, team); k.step(stick(0, 0), text, team);
  CHECK(text == "acj");
  k.step(stick(0, 0, pad::kR), text, team); k.step(stick(0, 0), text, team);
  CHECK(text == "acj ");
  k.step(stick(0, 0, pad::kL), text, team); k.step(stick(0, 0), text, team);
  CHECK(text == "acj");
  // Held buttons type once.
  k.step(stick(0, 80, pad::kY), text, team);
  k.step(stick(0, 80, pad::kY), text, team);
  CHECK(text == "acja");
  k.step(stick(0, 0), text, team);
  // X in the middle: the next letter is a capital.
  k.step(stick(0, 0, pad::kX), text, team); k.step(stick(0, 0), text, team);
  k.step(stick(0, 80, pad::kY), text, team); k.step(stick(0, 80), text, team);
  CHECK(text == "acjaA");
  // Z: the number page, up petal "1234".
  k.step(stick(0, 80, pad::kZ), text, team); k.step(stick(0, 80), text, team);
  k.step(stick(0, 80, pad::kY), text, team); k.step(stick(0, 80), text, team);
  CHECK(text == "acjaA1");
  CHECK(k.symbols());
}
TEST(wheel_send_close_team) {
  pad::Keyboard k(pad::Layout::Wheel);
  std::string text; bool team = false;
  k.begin(stick(0, 0, pad::kZ | pad::kUp));   // the chord's own buttons are not presses
  auto r = k.step(stick(0, 0, pad::kZ | pad::kUp), text, team);
  CHECK(!r.close && text.empty());
  k.step(stick(0, 0), text, team);
  r = k.step(stick(0, 0, pad::kStart), text, team);
  CHECK(r.close && !r.send);                  // START on an empty line closes
  k.step(stick(0, 0), text, team);
  r = k.step(stick(0, 0, pad::kUp), text, team);
  CHECK(r.team_toggled && team);              // D-pad Up: team
  k.step(stick(0, 0), text, team);
  text = "gg";
  r = k.step(stick(0, 0, pad::kStart), text, team);
  CHECK(r.send);
  k.step(stick(0, 0), text, team);
  r = k.step(stick(0, 0, pad::kZ), text, team);   // Z alone: the number page, not a close
  CHECK(!r.close);
  r = k.step(stick(0, 0, pad::kZ | pad::kUp), text, team);   // the chord again: close
  CHECK(r.close);
}
TEST(grid_moves_and_wraps) {
  pad::Keyboard k(pad::Layout::Grid);
  std::string text; bool team = false;
  k.begin(stick(0, 0));
  k.step(stick(0, 0, pad::kA), text, team); k.step(stick(0, 0), text, team);
  CHECK(text == "a");
  k.step(stick(-80, 0), text, team); k.step(stick(0, 0), text, team);   // left from column 0 wraps to 9
  CHECK(k.grid_col_at() == 9);
  k.step(stick(0, 0, pad::kA), text, team); k.step(stick(0, 0), text, team);
  CHECK(text == "aj");
  k.step(stick(0, 80), text, team); k.step(stick(0, 0), text, team);    // up from row 0 wraps to 2
  CHECK(k.grid_row_at() == 2);
  k.step(stick(0, 0, pad::kA), text, team); k.step(stick(0, 0), text, team);
  CHECK(text == "aj!");
  // A held direction repeats after 18 frames, every 5.
  int moves_before = k.grid_col_at();
  for (int f = 0; f < 18; ++f) k.step(stick(80, 0), text, team);
  CHECK(k.grid_col_at() == (moves_before + 1) % 10);
  for (int f = 0; f < 5; ++f) k.step(stick(80, 0), text, team);
  CHECK(k.grid_col_at() == (moves_before + 2) % 10);
  k.step(stick(0, 0), text, team);
  // Y switches to the wheel and says so (the choice is remembered by the chat).
  auto r = k.step(stick(0, 0, pad::kY), text, team);
  CHECK(r.layout_changed && k.layout() == pad::Layout::Wheel);
  k.step(stick(0, 0), text, team);
  r = k.step(stick(0, 0, pad::kY), text, team);
  CHECK(r.layout_changed && k.layout() == pad::Layout::Grid);
}
TEST(word_bar_and_cstick) {
  CHECK(pad::word_bar("") == pad::quick_words());
  const auto bar = pad::word_bar("nice edgeg");
  CHECK(!bar.empty() && bar[0] == "edgeguard");
  pad::Keyboard k(pad::Layout::Wheel);
  std::string text = "nice edgeg"; bool team = false;
  k.begin(stick(0, 0));
  pad::In c; c.cx = -80;   // C-stick left: the first word
  k.step(c, text, team);
  CHECK(text == "nice edgeguard ");
  k.step(stick(0, 0), text, team);
  pad::In up; up.cy = 80;  // nothing typed after the space: the quick words; up is the second ("gl hf")
  k.step(up, text, team);
  CHECK(text == "nice edgeguard gl hf ");
}
TEST(picker_adds_emoji_and_icons) {
  pad::Keyboard k(pad::Layout::Wheel);
  std::string text; bool team = false;
  k.begin(stick(0, 0));
  k.step(stick(0, 0, pad::kDown), text, team);
  CHECK(k.page() == pad::Page::Picker);
  k.step(stick(0, 0), text, team);
  k.step(stick(80, 0), text, team); k.step(stick(0, 0), text, team);   // the second emoji
  k.step(stick(0, 0, pad::kA), text, team); k.step(stick(0, 0), text, team);
  CHECK(text == pad::emoji()[1]);
  k.step(stick(0, 0, pad::kR), text, team); k.step(stick(0, 0), text, team);   // fighters page
  CHECK(k.picker_fighters());
  k.step(stick(80, 0), text, team); k.step(stick(0, 0), text, team);
  k.step(stick(80, 0), text, team); k.step(stick(0, 0), text, team);
  k.step(stick(0, 0, pad::kA), text, team); k.step(stick(0, 0), text, team);
  CHECK(text == pad::emoji()[1] + ":fox:");
  k.step(stick(0, 0, pad::kB), text, team);
  CHECK(k.page() == pad::Page::Keys);
}
TEST(chord) {
  pad::In before, now;
  now.buttons = pad::kZ | pad::kUp;
  CHECK(pad::chord(now, before));
  before.buttons = pad::kZ | pad::kUp;
  CHECK(!pad::chord(now, before));        // held: once
  before.buttons = 0; now.buttons = pad::kUp;
  CHECK(!pad::chord(now, before));        // Up alone (a taunt) is not it
}
TEST(length_cap_typing) {
  pad::Keyboard k(pad::Layout::Grid);
  std::string text(wire::kMaxChars, 'x'); bool team = false;
  k.begin(stick(0, 0));
  k.step(stick(0, 0, pad::kA), text, team);
  CHECK(wire::char_count(text) == wire::kMaxChars);
}

}  // namespace

int main() {
  int passed = 0;
  for (const Case& c : cases()) {
    g_test = c.name;
    const int before = g_failed;
    c.body();
    if (g_failed == before) ++passed;
    std::printf("%s %s\n", g_failed == before ? "PASS" : "FAIL", c.name);
  }
  std::printf("%d of %zu cases passed, %d checks, %d failed\n", passed, cases().size(), g_checks, g_failed);
  return g_failed ? 1 : 0;
}

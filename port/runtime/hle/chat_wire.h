// Chat: the message bytes, the text rules and the limits, shared by every link chat rides on (the
// match connection's NP_MSG_MU_CHAT, the arena room's kChat). Pure, no host state, so the unit test
// (tests/chat_wire_test.cpp) checks exactly what the game runs.
//
//   'M' 'U' 'T' version 1, flags (bit 0: team only), sender port (0-5), to-mask (a bit per port,
//   0 everyone), sequence (2 bytes, big end), text length (2 bytes), the text (UTF-8)
//
// The text is plain: UTF-8 that has been sanitized (sanitize below), at most kMaxChars characters.
// Fighter icons travel as :fox: style codes inside it and each machine draws them from its own disc.
// The sender's name is never in the message: every receiver takes it from its own connection.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <set>
#include <string>
#include <vector>

namespace chat::wire {

constexpr uint8_t kVersion = 1;
constexpr size_t kMaxChars = 120;            // characters (code points) per message
constexpr size_t kMaxBytes = kMaxChars * 4;  // the most UTF-8 bytes those can take
constexpr size_t kHeader = 11;
constexpr uint8_t kTeam = 0x01;
constexpr int kPorts = 6;

struct Message {
  bool team = false;
  uint8_t sender = 0;   // the sender's port, 0-5
  uint8_t to = 0;       // a bit per port it is for, 0 for everyone
  uint16_t seq = 0;
  std::string text;
};

// ---- text ----
// One code point from s at i (advancing i), or -1 for a byte that does not start a valid sequence
// (i then moves one byte). Overlong forms, surrogates and values past U+10FFFF are invalid.
inline int32_t next_code_point(const std::string& s, size_t& i) {
  const auto b = [&](size_t k) { return (uint8_t)s[k]; };
  const uint8_t c = b(i);
  if (c < 0x80) { ++i; return c; }
  int n = 0;
  int32_t cp = 0;
  if ((c & 0xE0) == 0xC0) { n = 1; cp = c & 0x1F; }
  else if ((c & 0xF0) == 0xE0) { n = 2; cp = c & 0x0F; }
  else if ((c & 0xF8) == 0xF0) { n = 3; cp = c & 0x07; }
  else { ++i; return -1; }
  for (int k = 1; k <= n; ++k) {
    if (i + k >= s.size() || (b(i + k) & 0xC0) != 0x80) { ++i; return -1; }
    cp = (cp << 6) | (b(i + k) & 0x3F);
  }
  static const int32_t least[4] = {0, 0x80, 0x800, 0x10000};
  if (cp < least[n] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) { ++i; return -1; }
  i += (size_t)n + 1;
  return cp;
}

inline void append_utf8(std::string& out, int32_t cp) {
  if (cp < 0x80) out += (char)cp;
  else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
  else if (cp < 0x10000) { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
  else { out += (char)(0xF0 | (cp >> 18)); out += (char)(0x80 | ((cp >> 12) & 0x3F)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
}

// Characters a line never shows: controls, the direction overrides and isolates (they can turn a
// line around on screen), the invisible formatting marks except the joiner emoji are built with.
inline bool hidden_code_point(int32_t cp) {
  if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) return true;
  if (cp == 0x00AD || cp == 0x061C || cp == 0x180E) return true;
  if ((cp >= 0x200B && cp <= 0x200C) || (cp >= 0x200E && cp <= 0x200F)) return true;   // 0x200D (joiner) stays
  if (cp >= 0x202A && cp <= 0x202E) return true;
  if (cp >= 0x2060 && cp <= 0x206F) return true;
  if (cp == 0xFEFF || (cp >= 0xFFF9 && cp <= 0xFFFB)) return true;
  if (cp == 0xE0001) return true;   // the language tag (the flag tags U+E0020 to U+E007F stay)
  return false;
}
inline bool space_code_point(int32_t cp) {
  return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == 0xA0 || cp == 0x3000 || (cp >= 0x2000 && cp <= 0x200A) ||
         cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F;
}

// What a line may hold: valid UTF-8 (broken bytes dropped), no hidden characters, every run of white
// space one plain space, no space at either end, at most `max_chars` characters.
inline std::string sanitize(const std::string& in, size_t max_chars = kMaxChars) {
  std::string out;
  size_t chars = 0;
  bool space = false;
  for (size_t i = 0; i < in.size() && chars < max_chars;) {
    const int32_t cp = next_code_point(in, i);
    if (cp < 0) continue;
    if (space_code_point(cp)) { space = !out.empty(); continue; }
    if (hidden_code_point(cp)) continue;
    if (space) {
      out += ' ';
      space = false;
      if (++chars >= max_chars) break;
    }
    append_utf8(out, cp);
    ++chars;
  }
  return out;
}

inline size_t char_count(const std::string& s) {
  size_t n = 0;
  for (size_t i = 0; i < s.size();) { next_code_point(s, i); ++n; }
  return n;
}

// The last character of s removed (a whole UTF-8 sequence; a joined emoji goes one part at a time).
inline void pop_char(std::string& s) {
  if (s.empty()) return;
  size_t k = s.size() - 1;
  while (k > 0 && ((uint8_t)s[k] & 0xC0) == 0x80) --k;
  s.erase(k);
}

// ---- the message ----
inline std::vector<uint8_t> encode(const Message& m) {
  const std::string text = sanitize(m.text);
  std::vector<uint8_t> out = {'M', 'U', 'T', kVersion, (uint8_t)(m.team ? kTeam : 0), m.sender, m.to,
                              (uint8_t)(m.seq >> 8), (uint8_t)m.seq, (uint8_t)(text.size() >> 8), (uint8_t)text.size()};
  out.insert(out.end(), text.begin(), text.end());
  return out;
}

// This version, a known sender port, the length matching the bytes, a text that is non-empty and
// already what sanitize makes of it (a message is refused, never repaired). Unknown flag bits are
// refused too, so a later layout cannot be half read.
inline bool decode(const uint8_t* data, size_t size, Message* out) {
  if (!data || !out || size < kHeader || data[0] != 'M' || data[1] != 'U' || data[2] != 'T' || data[3] != kVersion) return false;
  if (data[4] & ~kTeam) return false;
  if (data[5] >= kPorts) return false;
  const size_t n = (size_t)data[9] << 8 | data[10];
  if (n == 0 || n > kMaxBytes || size != kHeader + n) return false;
  Message m;
  m.team = (data[4] & kTeam) != 0;
  m.sender = data[5];
  m.to = data[6];
  m.seq = (uint16_t)(data[7] << 8 | data[8]);
  m.text.assign((const char*)data + kHeader, n);
  if (sanitize(m.text) != m.text || m.text.empty()) return false;
  *out = std::move(m);
  return true;
}

// ---- limits ----
// At most `count` events in any `window_ms`: the sender's own limit (3 messages in 5 s) and each
// sender's limit on the receiving side (a little looser: a link can bunch messages up).
class RateLimit {
 public:
  RateLimit(int count = 3, uint64_t window_ms = 5000) : count_(count), window_(window_ms) {}
  bool allow(uint64_t now_ms) {
    while (!times_.empty() && now_ms - times_.front() >= window_) times_.pop_front();
    if ((int)times_.size() >= count_) return false;
    times_.push_back(now_ms);
    return true;
  }
  // How long until allow() can say yes again, 0 now.
  uint64_t wait_ms(uint64_t now_ms) const {
    if ((int)times_.size() < count_ || times_.empty()) return 0;
    const uint64_t until = times_.front() + window_;
    return until > now_ms ? until - now_ms : 0;
  }
 private:
  int count_;
  uint64_t window_;
  std::deque<uint64_t> times_;
};

// ---- hiding words ----
// A word list (one word a line, # comments) and the masking: a listed word inside a line, as a whole
// word, in any case, also spelled with the usual look-alike digits and symbols (0 o, 1 i, 3 e, 4 a,
// 5 s, 7 t, @ a, $ s) or with repeated letters ("fuuuck"), shows as asterisks, one per character.
inline char fold_char(char c) {
  switch (c) {
    case '0': return 'o'; case '1': case '!': case '|': return 'i'; case '3': return 'e'; case '4': case '@': return 'a';
    case '5': case '$': return 's'; case '7': case '+': return 't'; case '8': return 'b'; case '9': return 'g';
    default: return (char)std::tolower((unsigned char)c);
  }
}
inline std::string fold_word(const std::string& w) {
  std::string out;
  for (char c : w) {
    const char f = fold_char(c);
    if (!std::isalpha((unsigned char)f)) continue;
    if (!out.empty() && out.back() == f) continue;   // repeated letters count once
    out += f;
  }
  return out;
}
inline std::set<std::string> parse_word_list(const std::string& text) {
  std::set<std::string> out;
  size_t at = 0;
  while (at <= text.size()) {
    size_t end = text.find('\n', at);
    if (end == std::string::npos) end = text.size();
    std::string line = text.substr(at, end - at);
    at = end + 1;
    const size_t hash = line.find('#');
    if (hash != std::string::npos) line.erase(hash);
    const std::string f = fold_word(line);
    if (f.size() >= 2) out.insert(f);
    if (end == text.size()) break;
  }
  return out;
}
// Word characters for the masking: ASCII letters, digits and the look-alike symbols.
inline bool word_char(char c) {
  return std::isalnum((unsigned char)c) || c == '@' || c == '$' || c == '!' || c == '|' || c == '+';
}
inline std::string mask_words(const std::string& text, const std::set<std::string>& words) {
  if (words.empty()) return text;
  std::string out = text;
  size_t i = 0;
  while (i < out.size()) {
    if (!word_char(out[i]) || (out[i] & 0x80)) { ++i; continue; }
    size_t j = i;
    while (j < out.size() && word_char(out[j]) && !(out[j] & 0x80)) ++j;
    // Trailing ! or | are punctuation, not letters.
    size_t k = j;
    while (k > i && (out[k - 1] == '!' || out[k - 1] == '|')) --k;
    if (k > i) {
      const std::string f = fold_word(out.substr(i, k - i));
      bool hit = words.count(f) > 0;
      // Plural and -ing/-er forms of a listed word.
      for (const char* suffix : {"s", "es", "ing", "er", "ers", "ed"}) {
        const std::string sx = suffix;
        if (!hit && f.size() > sx.size() + 2 && f.compare(f.size() - sx.size(), sx.size(), sx) == 0 && words.count(f.substr(0, f.size() - sx.size())))
          hit = true;
      }
      if (hit) std::fill(out.begin() + (long)i, out.begin() + (long)k, '*');
    }
    i = j;
  }
  return out;
}

// ---- fighter icons ----
// The :name: codes a line may carry and the fighter (Slippi's character number, 0-25) each draws.
struct IconCode { const char* code; uint8_t character; };
inline const std::vector<IconCode>& icon_codes() {
  static const std::vector<IconCode> k = {
      {"falcon", 0}, {"dk", 1}, {"fox", 2}, {"gnw", 3}, {"kirby", 4}, {"bowser", 5}, {"link", 6}, {"luigi", 7},
      {"mario", 8}, {"marth", 9}, {"mewtwo", 10}, {"ness", 11}, {"peach", 12}, {"pikachu", 13}, {"ics", 14},
      {"puff", 15}, {"samus", 16}, {"yoshi", 17}, {"zelda", 18}, {"sheik", 19}, {"falco", 20}, {"ylink", 21},
      {"doc", 22}, {"roy", 23}, {"pichu", 24}, {"ganon", 25}};
  return k;
}
// The fighter of the :code: starting at s[i] (its length in *len), -1 when there is none.
inline int icon_at(const std::string& s, size_t i, size_t* len) {
  if (i >= s.size() || s[i] != ':') return -1;
  const size_t end = s.find(':', i + 1);
  if (end == std::string::npos || end - i - 1 > 8 || end == i + 1) return -1;
  const std::string name = s.substr(i + 1, end - i - 1);
  for (const auto& c : icon_codes())
    if (name == c.code) { if (len) *len = end - i + 1; return c.character; }
  return -1;
}

}  // namespace chat::wire

// A lobby's short code (owner 12-01: "lobby code could be 3 characters, as easy as possible"): three characters made
// from its creator's player code, the same in the game, the launcher and the Lobbies page. No 0/O or 1/I, so it
// reads aloud and types without mix-ups. Typed in place of a code, it finds the lobby (launcher_yglobby resolve).
#pragma once
#include <cstdint>
#include <string>

namespace lobby_code {

// Melee's code entry is Shift-JIS. Its UTF-8 conversion retains full-width ASCII,
// including #, so normalize width before choosing code versus username lookup.
// Preserve other UTF-8 rather than silently aliasing distinct player names.
inline std::string typed_text(const std::string& input) {
  std::string out;
  for (size_t i = 0; i < input.size();) {
    if (i + 2 < input.size()) {
      const auto a = (unsigned char)input[i], b = (unsigned char)input[i + 1], c = (unsigned char)input[i + 2];
      if ((a & 0xF0) == 0xE0 && (b & 0xC0) == 0x80 && (c & 0xC0) == 0x80) {
        const unsigned cp = ((a & 15) << 12) | ((b & 63) << 6) | (c & 63);
        if (cp >= 0xFF01 && cp <= 0xFF5E) { out += (char)(cp - 0xFEE0); i += 3; continue; }
        if (cp == 0x3000) { out += ' '; i += 3; continue; }
      }
    }
    out += input[i++];
  }
  const auto first = out.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) return {};
  return out.substr(first, out.find_last_not_of(" \t\r\n") - first + 1);
}

inline bool is_connect_code(const std::string& input) {
  const auto text = typed_text(input);
  const auto hash = text.find('#');
  if (hash == std::string::npos || hash == 0 || hash > 4 || hash + 1 == text.size()) return false;
  for (size_t i = 0; i < hash; ++i)
    if (!((text[i] >= 'A' && text[i] <= 'Z') || (text[i] >= 'a' && text[i] <= 'z') ||
          (text[i] >= '0' && text[i] <= '9'))) return false;
  for (size_t i = hash + 1; i < text.size(); ++i) if (text[i] < '0' || text[i] > '9') return false;
  return true;
}

inline std::string short_code(const std::string& player_code) {
  static const char kAlphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";   // 32: three of them make 32768 codes
  uint32_t h = 2166136261u;
  bool any = false;
  for (unsigned char c : player_code) {
    if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 'a' + 'A');
    if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) continue;   // "HERO#461" and "hero461" are one code
    h ^= c;
    h *= 16777619u;
    any = true;
  }
  if (!any) return {};
  std::string out;
  for (int i = 0; i < 3; ++i) { out += kAlphabet[h % 32]; h /= 32; }
  return out;
}

// What a player typed, folded for comparing with a short code or a name: upper case, preserving username hyphens.
inline std::string fold(const std::string& s) {
  std::string out;
  for (unsigned char c : typed_text(s)) {
    if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 'a' + 'A');
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-') out += (char)c;
  }
  return out;
}

}  // namespace lobby_code

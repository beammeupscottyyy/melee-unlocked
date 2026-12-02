// A lobby's short code (owner 12-01: "lobby code could be 3 characters, as easy as possible"): three characters made
// from its creator's player code, the same in the game, the launcher and the Lobbies page. No 0/O or 1/I, so it
// reads aloud and types without mix-ups. Typed in place of a code, it finds the lobby (launcher_yglobby resolve).
#pragma once
#include <cstdint>
#include <string>

namespace lobby_code {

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

// What a player typed, folded for comparing with a short code or a name: upper case, letters and digits only.
inline std::string fold(const std::string& s) {
  std::string out;
  for (unsigned char c : s) {
    if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 'a' + 'A');
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) out += (char)c;
  }
  return out;
}

}  // namespace lobby_code

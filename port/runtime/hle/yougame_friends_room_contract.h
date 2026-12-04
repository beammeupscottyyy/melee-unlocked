// Shared validation for native Friends room codes and supported seat counts.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>
#include <string>

namespace yougame::friends_room_contract {

inline bool valid_seats(int seats) {
  return seats == 2 || seats == 4 || seats == 6;
}

inline bool friends_lobby_seats(int seats) {
  return seats == 4 || seats == 6;
}

inline bool declared_mode(const std::string& mode) {
  return mode == "singles" || mode == "ffa" || mode == "squad";
}

inline int launcher_join_seats(const std::string& mode, int listed_size) {
  if (mode == "ffa" || mode == "squad") return 6;  // Friends v2 joins use the six-seat room profile, including Squad's two-player match.
  return mode == "singles" && valid_seats(listed_size) ? listed_size : 0;
}

inline bool valid_code(const std::string& code) {
  if (code.size() < 6 || code.size() > 12) return false;
  for (unsigned char c : code)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return false;
  return true;
}

inline bool valid_join(const std::string& code, int seats) {
  return valid_code(code) && valid_seats(seats);
}

// One route for a typed code under YouGame (owner 12-03): every player's Friends room has a fixed code made
// from their YouGame connect code, so a friend who types that code (or their name) joins it. The same on the
// game and the launcher, for any build: a different build is refused by the room with its own words.
inline std::string home_room(const std::string& connect_code) {
  uint64_t h = 1469598103934665603ull;   // FNV-1a 64
  for (const char* p = "mu-friends-home:"; *p; ++p) { h ^= (unsigned char)*p; h *= 1099511628211ull; }
  bool any = false;
  for (char c : connect_code) {
    if (c == ' ') continue;
    any = true;
    h ^= (unsigned char)(c >= 'a' && c <= 'z' ? c - 32 : c);
    h *= 1099511628211ull;
  }
  if (!any) return {};
  static const char kDigits[] = "abcdefghijklmnopqrstuvwxyz0123456789";
  std::string room = "mf";
  for (int i = 0; i < 10; ++i) { room += kDigits[h % 36]; h /= 36; }
  return room;
}

}  // namespace yougame::friends_room_contract

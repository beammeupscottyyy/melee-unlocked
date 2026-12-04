// Public YouGame room summaries used by the launcher.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <nlohmann/json.hpp>
#include "../runtime/hle/yougame_friends_room_contract.h"
#include <cctype>
#include <string>
#include <vector>

namespace launcher::room_directory {
using json = nlohmann::json;

enum class Kind { Singles, Teams, FreeForAll, Other };

struct Listing {
  std::string code, mode, name, host, rules;
  int players = 0, size = 0;
  Kind kind = Kind::Other;
  bool supported = false;
  bool joinable() const { return supported && players < size; }
};

inline bool valid_code(const std::string& code) {
  return ::yougame::friends_room_contract::valid_code(code);
}

inline std::string field(const json& value, const char* key, size_t limit) {
  if (!value.is_object()) return {};
  const auto it = value.find(key);
  if (it == value.end() || !it->is_string()) return {};
  const auto& s = it->get_ref<const std::string&>();
  if (s.size() > limit) return {};
  for (unsigned char c : s) if (c < 0x20 || c == 0x7f) return {};
  return s;
}

inline Kind kind_of(const std::string& mode) {
  if (mode == "singles" || mode == "single") return Kind::Singles;
  if (mode == "squad" || mode == "teams" || mode.find("team") != std::string::npos) return Kind::Teams;
  if (mode == "ffa" || mode == "free-for-all") return Kind::FreeForAll;
  return Kind::Other;
}

inline std::vector<Listing> parse(const json& rooms) {
  std::vector<Listing> out;
  if (!rooms.is_array()) return out;
  out.reserve(rooms.size() < 50 ? rooms.size() : 50);
  for (const auto& value : rooms) {
    if (!value.is_object()) continue;
    Listing room;
    room.code = field(value, "code", 12);
    room.mode = field(value, "mode", 32);
    if (!valid_code(room.code) || room.mode.empty()) continue;
    // This private rendezvous belongs to the retired launcher Arena surface.
    if (room.mode == "mu-launcher") continue;
    bool valid_mode = true;
    for (unsigned char c : room.mode)
      if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) valid_mode = false;
    if (!valid_mode || !value.count("players") || !value["players"].is_number_integer() ||
        !value.count("size") || !value["size"].is_number_integer()) continue;
    room.players = value["players"].get<int>();
    room.size = value["size"].get<int>();
    if (room.size < 2 || room.size > 10 || room.players < 0 || room.players > room.size) continue;
    room.name = field(value, "name", 32);
    room.host = field(value, "host", 80);  // null on the public, signed-out response
    room.rules = field(value, "rules", 32);
    room.kind = kind_of(room.mode);
    // Friends v2 declares "ffa" as its first mode and uses it for the admission ticket. Keep
    // accepting legacy "singles" listings during rollout, but don't classify the current native
    // room mode as unsupported just because its ticket no longer says "singles".
    room.supported = (room.mode == "singles" || room.mode == "ffa" || room.mode == "squad") &&
                     ::yougame::friends_room_contract::valid_seats(room.size);
    out.push_back(std::move(room));
    if (out.size() == 50) break;
  }
  return out;
}
}  // namespace launcher::room_directory

// Shared snapshot of the Friends room currently open in the game.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <nlohmann/json.hpp>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace launcher::room_snapshot {
using json = nlohmann::json;

struct Member {
  int seat = -1, local_index = 0, team = 0;
  std::string kind, name;
  bool ready = false, picked = false;
};

struct Lobby {
  bool active = false, hosting = false, in_match = false, public_room = false;
  int capacity = 0;
  std::string name, code, short_code, host, mode, native_mode, rules, inviting, status;
  std::vector<Member> members;
};

inline std::string string_value(const json& object, const char* key) {
  if (!object.is_object()) return {};
  const auto it = object.find(key);
  return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

inline int int_value(const json& object, const char* key, int fallback = 0) {
  if (!object.is_object()) return fallback;
  const auto it = object.find(key);
  if (it == object.end() || !it->is_number_integer()) return fallback;
  if (it->is_number_unsigned()) {
    const uint64_t n = it->get<uint64_t>();
    return n > 1000000 ? fallback : static_cast<int>(n);
  }
  const int64_t n = it->get<int64_t>();
  return n < -1 || n > 1000000 ? fallback : static_cast<int>(n);
}

inline bool bool_value(const json& object, const char* key) {
  if (!object.is_object()) return false;
  const auto it = object.find(key);
  return it != object.end() && it->is_boolean() && it->get<bool>();
}

inline Lobby parse(const json& value) {
  Lobby out;
  if (!value.is_object() || !bool_value(value, "active")) return out;
  out.active = true;
  out.hosting = bool_value(value, "hosting");
  out.in_match = bool_value(value, "in_match");
  out.public_room = bool_value(value, "public");
  out.capacity = int_value(value, "size");
  out.name = string_value(value, "name");
  out.code = string_value(value, "code");
  out.short_code = string_value(value, "short");
  out.host = string_value(value, "host");
  out.mode = string_value(value, "mode");
  out.native_mode = string_value(value, "native_mode");
  out.rules = string_value(value, "rules");
  out.inviting = string_value(value, "inviting");
  out.status = string_value(value, "status");
  const auto entries = value.find("members");
  if (entries == value.end() || !entries->is_array()) return out;
  for (const auto& entry : *entries) {
    Member member;
    // Keep the original v1 writer readable during upgrades.
    if (entry.is_string()) {
      member.kind = "human";
      member.name = entry.get<std::string>();
    } else if (entry.is_object()) {
      member.seat = int_value(entry, "seat", -1);
      member.kind = string_value(entry, "kind");
      member.name = string_value(entry, "name");
      member.local_index = int_value(entry, "local_index");
      member.team = int_value(entry, "team");
      member.ready = bool_value(entry, "ready");
      member.picked = bool_value(entry, "picked");
    } else continue;
    if (member.name.empty()) continue;
    if (member.kind != "human" && member.kind != "cpu" && member.kind != "local") member.kind = "human";
    out.members.push_back(std::move(member));
  }
  return out;
}
}  // namespace launcher::room_snapshot

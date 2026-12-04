// Resolve launcher room entries without guessing between duplicate names.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "../runtime/hle/lobby_code.h"
#include <string>
#include <vector>

namespace launcher::identity_resolver {
struct Person {
  std::string username, display_name, connect_code, room_code;
  int room_size = 0;
};

inline std::string code_key(const std::string& value) {
  std::string key = lobby_code::typed_text(value);
  for (char& c : key) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
  return key;
}

inline std::vector<Person> matches(const std::string& typed, const std::vector<Person>& people) {
  const std::string alias = lobby_code::fold(typed);
  const std::string code = code_key(typed);
  std::vector<Person> out;
  if (alias.empty() && (!lobby_code::is_connect_code(typed) || code.empty())) return out;
  for (const Person& person : people) {
    if (person.connect_code.empty()) continue;
    if (lobby_code::fold(person.username) != alias && lobby_code::fold(person.display_name) != alias &&
        code_key(person.connect_code) != code) continue;
    const std::string key = lobby_code::fold(person.username);
    bool duplicate = false;
    for (const Person& present : out)
      if ((!key.empty() && lobby_code::fold(present.username) == key) ||
          (key.empty() && code_key(present.connect_code) == code_key(person.connect_code))) {
        duplicate = true;
        break;
      }
    if (!duplicate) out.push_back(person);
  }
  return out;
}
}  // namespace launcher::identity_resolver

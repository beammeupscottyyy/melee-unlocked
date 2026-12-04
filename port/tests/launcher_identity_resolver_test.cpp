#include "../app/launcher_identity_resolver.h"
#include <cassert>
#include <iostream>

using launcher::identity_resolver::Person;

int main() {
  const std::vector<Person> people{
      {"user-a", "Crunk#123", "AAA#10", "public1234", 4},
      {"user-b", "Crunk#123", "BBB#20", "public5678", 2},
      {"code-owner", "Other", "NAM#456", "", 0},
  };
  const auto duplicate_names = launcher::identity_resolver::matches("crunk#123", people);
  assert(duplicate_names.size() == 2);
  assert(duplicate_names[0].username == "user-a" && duplicate_names[1].username == "user-b");

  const auto by_username = launcher::identity_resolver::matches("USER-A", people);
  assert(by_username.size() == 1 && by_username[0].room_code == "public1234");

  // A display name that looks like a connect code remains a name candidate.
  const std::vector<Person> code_shaped_name{{"account", "TAG#123", "ACCOUNT#4", "room123456", 4}};
  const auto by_code_shaped_name = launcher::identity_resolver::matches("TAG#123", code_shaped_name);
  assert(by_code_shaped_name.size() == 1 && by_code_shaped_name[0].username == "account");

  // A typed connect code can also be another player's display name; ask the UI to disambiguate.
  const std::vector<Person> collision{
      {"code-owner", "Ordinary", "TAG#123", "", 0},
      {"name-owner", "TAG#123", "NAME#8", "public1234", 4},
  };
  assert(launcher::identity_resolver::matches("TAG#123", collision).size() == 2);
  assert(launcher::identity_resolver::matches("unknown#123", people).empty());
  std::cout << "Launcher player identity matching passed\n";
}

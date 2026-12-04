#include "../app/launcher_room_directory.h"
#include "../app/launcher_room_sharing.h"
#include "../app/launcher_room_snapshot.h"
#include <cassert>
#include <iostream>

using namespace launcher::room_directory;

int main() {
  const json rooms = json::array({
      {{"code", "room12345678"}, {"mode", "singles"}, {"players", 2}, {"size", 4},
       {"name", "Friends room"}, {"host", "Host"}, {"rules", "Items off"}},
      {{"code", "room13572468"}, {"mode", "ffa"}, {"players", 3}, {"size", 6},
       {"name", "Friends v2 room"}, {"host", "Host"}, {"rules", "Items off"}},
      {{"code", "room97531864"}, {"mode", "squad"}, {"players", 2}, {"size", 6},
       {"name", "Squad room"}, {"host", "Host"}, {"rules", "Squad"}},
      {{"code", "oldroom12345"}, {"mode", "mu-launcher"}, {"players", 1}, {"size", 8}},
      {{"code", "room23456789"}, {"mode", "teams"}, {"players", 4}, {"size", 4}},
      {{"code", "room34567890"}, {"mode", "singles"}, {"players", 2}, {"size", 6}},
      {{"code", "bad#code"}, {"mode", "singles"}, {"players", 1}, {"size", 2}},
      {{"code", "room45678901"}, {"mode", "singles"}, {"players", 5}, {"size", 4}},
      {{"code", "room56789012"}, {"mode", "invalid mode"}, {"players", 1}, {"size", 4}},
      {{"code", "room67890123"}, {"mode", "default"}, {"players", 1}, {"size", 2}},
  });
  const auto parsed = parse(rooms);
  assert(parsed.size() == 6);
  assert(parsed[0].code == "room12345678" && parsed[0].players == 2 && parsed[0].size == 4);
  assert(parsed[0].name == "Friends room" && parsed[0].host == "Host" && parsed[0].rules == "Items off");
  assert(parsed[0].supported && parsed[0].joinable() && parsed[0].kind == Kind::Singles);
  assert(parsed[1].code == "room13572468" && parsed[1].kind == Kind::FreeForAll &&
         parsed[1].supported && parsed[1].joinable() && parsed[1].size == 6);
  assert(parsed[2].code == "room97531864" && parsed[2].kind == Kind::Teams && parsed[2].supported && parsed[2].joinable());
  assert(parsed[3].kind == Kind::Teams && !parsed[3].supported && !parsed[3].joinable());
  assert(parsed[4].mode == "singles" && parsed[4].size == 6 && parsed[4].supported && parsed[4].joinable());
  assert(parsed[5].mode == "default" && !parsed[5].supported && !parsed[5].joinable());
  assert(parsed[0].mode == "singles");
  assert(::yougame::friends_room_contract::launcher_join_seats("singles", 2) == 2);
  assert(::yougame::friends_room_contract::launcher_join_seats("ffa", 6) == 6);
  assert(::yougame::friends_room_contract::launcher_join_seats("squad", 2) == 6);
  assert(::yougame::friends_room_contract::launcher_join_seats("teams", 6) == 0);
  assert(!valid_code("short") && !valid_code("room#123"));
  assert(::yougame::friends_room_contract::valid_join("room123456", 6));
  assert(!::yougame::friends_room_contract::valid_join("room123456", 5));
  using launcher::room_sharing::Room;
  Room shared;
  const auto public_room = launcher::room_sharing::make_entry(true, true, "public1234", 1000, 4, "singles");
  assert(public_room.size() == 5 && public_room[4] == true);
  assert(launcher::room_sharing::parse_entry(public_room, 1050, &shared));
  assert(shared.code == "public1234" && shared.size == 4 && shared.mode == "singles");
  assert(launcher::room_sharing::directory_confirms_public("public1234", {"PUBLIC1234"}, true));
  assert(!launcher::room_sharing::directory_confirms_public("public1234", {"public1234"}, false));
  assert(!launcher::room_sharing::directory_confirms_public("private12", {"public1234"}, true));
  assert(!launcher::room_sharing::parse_entry({"private12", 1000, 4, "singles"}, 1050, &shared));
  assert(launcher::room_sharing::make_entry(false, true, "public1234", 1000, 4, "singles").empty());
  assert(launcher::room_sharing::make_entry(true, false, "private12", 1000, 4, "singles").empty());
  const auto public_six = launcher::room_sharing::make_entry(true, true, "public1234", 1000, 6, "singles");
  assert(launcher::room_sharing::parse_entry(public_six, 1050, &shared) && shared.size == 6);
  const auto public_ffa = launcher::room_sharing::make_entry(true, true, "public1234", 1000, 6, "ffa");
  assert(launcher::room_sharing::parse_entry(public_ffa, 1050, &shared) && shared.mode == "ffa");
  const auto public_squad = launcher::room_sharing::make_entry(true, true, "public1234", 1000, 6, "squad");
  assert(launcher::room_sharing::parse_entry(public_squad, 1050, &shared) && shared.mode == "squad");
  assert(launcher::room_sharing::make_entry(true, true, "public1234", 1000, 6, "teams").empty());
  assert(launcher::room_sharing::make_entry(true, true, "public1234", 1000, 8, "singles").empty());
  assert(!launcher::room_sharing::parse_entry({"public1234", 1000, 8, "singles", true}, 1050, &shared));
  assert(!launcher::room_sharing::parse_entry(public_room, 1180, &shared));
  assert(!launcher::room_sharing::parse_entry(public_room, 940, &shared));
  const auto room = launcher::room_snapshot::parse({
      {"active", true}, {"hosting", true}, {"in_match", true}, {"size", 6},
      {"public", true},
      {"name", "Host's Friends room"}, {"code", "room12345678"}, {"host", "Host"},
      {"mode", "teams"}, {"native_mode", "ffa"}, {"rules", "{\"teams\":true,\"stocks\":4}"}, {"status", "Match in progress"},
      {"members", json::array({
          {{"seat", 0}, {"kind", "human"}, {"name", "Host"}, {"ready", true}, {"picked", true}, {"team", 0}},
          {{"seat", 1}, {"kind", "cpu"}, {"name", "CPU"}, {"local_index", 0}, {"team", 1}},
          {{"seat", 2}, {"kind", "local"}, {"name", "Couch player"}, {"local_index", 1}, {"team", 1}},
      })},
  });
  assert(room.active && room.hosting && room.in_match && room.public_room && room.capacity == 6);
  assert(room.code == "room12345678" && room.host == "Host" && room.mode == "teams" && room.native_mode == "ffa");
  assert(room.members.size() == 3 && room.members[0].ready && room.members[0].picked);
  assert(room.members[1].kind == "cpu" && room.members[2].kind == "local" && room.members[2].local_index == 1);
  const auto old_room = launcher::room_snapshot::parse({{"active", true}, {"members", json::array({"Old member"})}});
  assert(old_room.active && !old_room.public_room && old_room.members.size() == 1 && old_room.members[0].name == "Old member");
  assert(!launcher::room_snapshot::parse({{"active", "yes"}}).active);
  std::cout << "Public room parsing and protocol support checks passed\n";
}

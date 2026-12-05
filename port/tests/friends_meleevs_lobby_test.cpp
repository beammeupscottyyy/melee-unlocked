// MeleeVS (Tag Battle) in the Friends v2 room: the declared mode, the mode cycle (one mode at a time, never with
// Squad Strike), the 2 people + 2 CPU assists shape, the frozen setup's checks and the select's hints.
#include "yougame_lobby_setup.h"
#include "yougame_lobby_screen.h"
#include <cstdio>
#include <cstdlib>
using namespace yougame::lobby;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

static json seat(int i, const char* kind, int ch, int team) {
  json s = {{"seat", i}, {"kind", kind}};
  if (std::string(kind) == "human") { s["id"] = std::string(1, char('a' + i)); s["name"] = s["id"]; }
  if (std::string(kind) == "cpu") s["level"] = 9;
  if (std::string(kind) != "open") s["pick"] = {{"char", ch}, {"color", 0}, {"team", team}};
  return s;
}
// A Friends v2 room: seats 0 and 1 people, seats 2 and 3 CPUs (teams 0,1,0,1), 4 and 5 open.
static json room(const Rules& r, const std::string& mode) {
  json seats = json::array({seat(0, "human", 2, 0), seat(1, "human", 9, 1), seat(2, "cpu", 20, 0), seat(3, "cpu", 13, 1),
                            seat(4, "open", 0, 0), seat(5, "open", 0, 0)});
  return {{"t", kType}, {"v", 1}, {"op", "state"}, {"rev", 1}, {"host", 0}, {"seats", seats},
          {"rules", rules_json(r)}, {"mode", mode}, {"friends", friends_declaration_json()}, {"setup", nullptr}};
}
static Rules meleevs_rules() { Rules r; r.meleevs = true; r.teams = true; r.stocks = 3; return r; }
static json frozen() {
  json seats = json::array();
  const char* kinds[4] = {"human", "human", "cpu", "cpu"};
  const int chars[4] = {2, 9, 20, 13};
  for (int i = 0; i < 4; ++i) {
    json s = {{"seat", i}, {"port", i}, {"kind", kinds[i]}, {"char", chars[i]}, {"color", 0}, {"team", i % 2}};
    if (i < 2) { s["id"] = std::string(1, char('a' + i)); s["name"] = s["id"]; }
    else { s["id"] = "cpu:" + std::to_string(i); s["name"] = "CPU " + std::to_string(i + 1); s["level"] = 9; }
    seats.push_back(s);
  }
  return {{"t", kType}, {"v", 1}, {"op", "setup"}, {"rev", 2}, {"matchId", "meleevs-test"}, {"seed", 7}, {"stage", 31},
          {"seats", seats}, {"rules", rules_json(meleevs_rules())}, {"mode", kMeleeVsMode}};
}
static Plan build(const json& f) {
  const auto in = decode(f, Profile::FriendsV2);
  CHECK(in.op == Op::Setup && !in.why);
  CHECK(in.setup.rules.meleevs && in.setup.mode == kMeleeVsMode);
  return plan(in.setup, "b", {}, {}, Profile::FriendsV2);
}
static Session::Options options(const char* id = "a") {
  Session::Options o; o.me = id; o.profile = Profile::FriendsV2; o.settings_digest = "settings"; o.card_digest = "card"; o.input_delay = 3;
  return o;
}
static std::vector<json> frames(Session& s) {
  std::vector<json> out;
  for (const auto& f : s.due(100000)) if (f.value("t", "") == kType) out.push_back(f);
  return out;
}
static json next(json st, const json& sent) {
  st["rules"] = sent["rules"]; st["mode"] = sent["mode"]; st["rev"] = st["rev"].get<int>() + 1; return st;
}

int main() {
  // The declaration: a 4-seat teams mode with no Squad flag, and the rules object Rooms checks keeps its keys.
  const auto d = native_friends_declaration();
  const FriendsMode* m = find_friends_mode(d, kMeleeVsMode);
  CHECK(m && m->min_players == 4 && m->max_players == 4 && m->teams && !m->squad);
  CHECK(friends_declaration_json()["modes"].size() == 3);
  CHECK(!rules_json(meleevs_rules()).count("meleevs"));
  CHECK(valid_outgoing(rules_frame(meleevs_rules(), 0, kMeleeVsMode), Profile::FriendsV2));
  { Rules both = meleevs_rules(); both.squad = true; CHECK(!mode_rules_ok(d, "squad", meleevs_rules()) && !mode_rules_ok(d, kMeleeVsMode, both)); }
  // The mode id is the whole flag: a state in "meleevs" reads as MeleeVS, one in "ffa" never does.
  { const auto in = decode(room(meleevs_rules(), kMeleeVsMode), Profile::FriendsV2); CHECK(!in.why && in.state.rules.meleevs); }
  { const auto in = decode(room(Rules{}, "ffa"), Profile::FriendsV2); CHECK(!in.why && !in.state.rules.meleevs); }

  // The frozen setup: 2 people + 2 CPU assists, teams on, one of each per team.
  CHECK(build(frozen()).ok);
  json changed = frozen(); changed["seats"][3]["team"] = 0; changed["seats"][1]["team"] = 1;
  CHECK(build(changed).why == "meleevs_two_players");   // both CPUs on one team
  changed = frozen(); changed["seats"][2] = changed["seats"][1]; changed["seats"][2]["seat"] = 2; changed["seats"][2]["port"] = 2;
  changed["seats"][2]["id"] = "c"; changed["seats"][2]["name"] = "c";
  CHECK(build(changed).why == "meleevs_two_players");   // 3 people
  changed = frozen(); changed["seats"].erase(3);
  { const auto in = decode(changed, Profile::FriendsV2);
    CHECK(in.why || !plan(in.setup, "b", {}, {}, Profile::FriendsV2).ok); }   // 3 seats: Rooms' mode seats or ours
  { auto s = decode(frozen(), Profile::FriendsV2).setup; s.rules.teams = false;
    CHECK(plan(s, "b", {}, {}, Profile::FriendsV2).why == "meleevs_two_players"); }
  { auto s = decode(frozen(), Profile::FriendsV2).setup;
    CHECK(plan(s, "b", {}, {}, Profile::Friends4).why == "meleevs_unavailable"); }

  // The host's cycle: Normal > Teams > Squad Strike > MeleeVS > Normal (Squad Strike only with its admission).
  {
    Session host(options()); json st = room(Rules{}, "ffa"); host.receive(st); frames(host);
    CHECK(host.meleevs_available());
    CHECK(host.cycle_mode()); auto out = frames(host);
    CHECK(out.size() == 1 && out[0]["rules"]["teams"] == true && out[0]["mode"] == "ffa");
    st = next(st, out[0]); host.receive(st);
#if MU_SQUAD
    if (host.squad_available()) { CHECK(host.cycle_mode()); out = frames(host); CHECK(out[0]["mode"] == "squad"); st = next(st, out[0]); host.receive(st); }
#endif
    CHECK(host.cycle_mode()); out = frames(host);
    CHECK(out.size() == 1 && out[0]["mode"] == kMeleeVsMode && out[0]["rules"]["teams"] == true &&
          out[0]["rules"]["stocks"] == 3 && !out[0]["rules"].count("squad") && !out[0]["rules"].count("meleevs"));
    CHECK(host.refusal().empty());   // the room already holds 2 people and 2 CPUs
    st = next(st, out[0]); host.receive(st);
    CHECK(host.state().rules.meleevs && !host.state().rules.squad);
    // Every MeleeVS check passes: what is left is every Friends match's own last step, the item settings handshake
    // (rules_x, its own tests), which this room has not run.
    CHECK(host.can_start() == StartBlock::RulesSync);
    Control c; c.run(host); ScreenFlags sf; sf.armed = true;
    const auto v = screen_view(c.view(), sf);
    CHECK((v.mode & MU_LOBBY_M_MELEEVS) && !(v.mode & MU_LOBBY_M_SQUAD) && v.block_hint == MU_LOBBY_HINT_RULES_SYNC);
    CHECK(host.cycle_mode()); out = frames(host);
    CHECK(out.size() == 1 && out[0]["mode"] == "ffa" && out[0]["rules"]["teams"] == false);
  }
  // Two people and one CPU: refused with its own reason, on cycling and at Start.
  {
    Session host(options()); json st = room(meleevs_rules(), kMeleeVsMode); st["seats"][3] = seat(3, "open", 0, 0);
    host.receive(st); frames(host);
    CHECK(host.can_start() == StartBlock::MeleeVsTwoPlayers && !host.start(31));
    Control c; c.run(host); ScreenFlags sf; sf.armed = true;
    CHECK(screen_view(c.view(), sf).block_hint == MU_LOBBY_HINT_MELEEVS_TWO);
    json teams = room(Rules{}, "ffa"); teams["rules"]["teams"] = true; teams["seats"][3] = seat(3, "open", 0, 0);
    Session h2(options()); h2.receive(teams); frames(h2);
#if MU_SQUAD
    if (!h2.squad_available())
#endif
    { CHECK(h2.cycle_mode() && h2.refusal() == "meleevs_two_players"); }
  }
  // A room declared without the mode (an older build's) never offers it, and a guest is told why.
  {
    json st = room(meleevs_rules(), kMeleeVsMode);
    Session host(options()); json old = room(Rules{}, "ffa"); old["friends"]["modes"].erase(2); host.receive(old); frames(host);
    CHECK(!host.meleevs_available() && !host.set_rules(meleevs_rules()));
  }
  CHECK(refusal_hint("meleevs_two_players", "start") == MU_LOBBY_HINT_MELEEVS_TWO);
  CHECK(refusal_hint("meleevs_unavailable", "start") == MU_LOBBY_HINT_MELEEVS_UNAVAILABLE);
  CHECK(std::string(mu_lobby_hint_text(MU_LOBBY_HINT_MELEEVS_TWO)).find("2 players") != std::string::npos);
  CHECK(MU_LOBBY_HINT_COUNT == 35);
  // A guest never cycles.
  { Session guest(options("b")); guest.receive(room(Rules{}, "ffa")); frames(guest); CHECK(!guest.cycle_mode()); }
  std::puts("friends meleevs lobby: ok");
  return 0;
}

// "Beta: new lobby system" in the game (owner 12-04): on only when the launcher started this game with
// MELEE_LOBBY_BETA=1 (launcher_beta.h). Every piece of the new lobby, launcher pages excepted, checks this at its
// entry; off, the game runs exactly as the stable build. Plain getenv, not test_env: it must work under YouGame.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdlib>

namespace host {
// Owner 12-04 night: the beta waits for the next patch; 1.0.60's game never turns it on (MU_LOBBY_BETA_SHIPS 1 to offer it).
#ifndef MU_LOBBY_BETA_SHIPS
#define MU_LOBBY_BETA_SHIPS 0
#endif
inline bool lobby_beta() {
  if (!MU_LOBBY_BETA_SHIPS) return false;
  static const bool on = [] { const char* v = std::getenv("MELEE_LOBBY_BETA"); return v && v[0] == '1' && v[1] == 0; }();
  return on;
}
}  // namespace host

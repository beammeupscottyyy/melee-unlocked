// "Beta: new lobby system" (owner 12-04): one switch in the same release package, so the game files and
// their hashes (what YouGame's listing checks) are the same with it on or off. On: the launcher starts again in
// its beta mode and passes MELEE_LOBBY_BETA=1 to each game it starts (that start only, never a saved game
// setting). Off: everything exactly as before. Reports sent with it on say so (the note and X-MU-Beta), so the
// bug loop can tell beta reports from stable ones. Shared by the Windows and Linux launchers.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <string>

namespace launcher::beta {
// Owner 12-04 night: the lobby beta waits for the next patch. 1.0.60 ships without it: no menu item, the saved line
// kept but unused, and the game never sees MELEE_LOBBY_BETA. Set true to offer it again.
constexpr bool kShips = false;
constexpr const char* kIniLine = "lobbybeta=1";              // launcher.ini; no line = off
constexpr const char* kGameEnv = "MELEE_LOBBY_BETA";         // host/lobby_beta.h reads it in the game
constexpr const char* kLabel = "Beta: new lobby system (restarts the launcher)";
constexpr const char* kReportHeader = "X-MU-Beta: lobby";    // tools/crash_relay reads it
constexpr const char* kNoteMark = "[Beta: new lobby system]";
// The note a report carries: marked first when the beta is on. The relay posts the note as visible text, so the
// mark reaches every report even before the relay knows the header.
inline std::string mark_note(bool on, const std::string& note) {
  if (!on) return note;
  return note.empty() ? std::string(kNoteMark) : std::string(kNoteMark) + " " + note;
}
}  // namespace launcher::beta

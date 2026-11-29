// The command line an in-game restart starts again with (host::request_restart).
//
// A disc the launcher's Mods page played reaches the game as an explicit --mod-iso (a save as
// --mod-gci), and an explicit layer outranks the Mods folder's saved choices. The restart reused
// the whole command line, so a disc the player switched Off on the in-game Mods page came back
// after "Restart now" (Bee, report 1177: "after I disabled all my mods and used the in-game restart
// button it didn't reload the assets"). The pairs here are left out of the new command line; every
// other argument is kept as it was written.
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace source_port::restart_args {

// One flag and its value to leave out ("--mod-iso", "C:\\Games\\Mods\\Discs\\ACE.iso").
using Pair = std::pair<std::wstring, std::wstring>;

// Two paths name the same file: compared case-insensitively with either slash, after making both
// absolute against `base` (the folder relative paths are read from) and normalising "." and "..".
bool same_path(const std::wstring& a, const std::wstring& b, const std::wstring& base);

// `command_line` without each `flag value` pair of `without` (a value may be quoted). argv[0] and
// every other argument keep their exact text and order, joined by single spaces.
std::wstring without_pairs(const std::wstring& command_line, const std::vector<Pair>& without,
                           const std::wstring& base);

}  // namespace source_port::restart_args

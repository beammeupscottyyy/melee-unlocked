// The in-game restart's command line (restart_args.h): a disc switched Off on the Mods page is left
// out, everything else is kept as written.
#include "restart_args.h"

#include <cstdio>
#include <string>

using namespace source_port::restart_args;

static int failures = 0;
static void check(bool ok, const char* what) {
  if (!ok) { std::printf("FAIL %s\n", what); ++failures; }
}

int main() {
  const std::wstring base = L"C:\\Games\\MeleeUnlocked";
  // The launcher's Play on a Mods-page disc (launcher.cpp: --iso, --mod-iso, --threaded-renderer, --settings-path).
  const std::wstring launched =
      L"\"C:\\Games\\MeleeUnlocked\\melee_source.exe\" --iso \"C:\\Games\\Melee.iso\" "
      L"--mod-iso \"C:\\Games\\MeleeUnlocked\\Mods\\Discs\\ACE-2.0.1.iso\" --threaded-renderer "
      L"--settings-path \"C:\\Users\\p\\AppData\\Roaming\\MeleeUnlocked\\settings.ini\"";
  const std::wstring expected =
      L"\"C:\\Games\\MeleeUnlocked\\melee_source.exe\" --iso \"C:\\Games\\Melee.iso\" --threaded-renderer "
      L"--settings-path \"C:\\Users\\p\\AppData\\Roaming\\MeleeUnlocked\\settings.ini\"";

  check(without_pairs(launched, {}, base) == launched, "nothing switched off: the same command line");
  // The Mods page lists the disc relative to the game folder, with forward slashes and another case.
  check(without_pairs(launched, {{L"--mod-iso", L"mods/discs/ace-2.0.1.ISO"}}, base) == expected,
        "the disc switched off is left out, by the same file under another spelling");
  check(without_pairs(launched, {{L"--mod-iso", L"Mods\\Discs\\Other.iso"}}, base) == launched,
        "another disc switched off leaves this one");
  check(without_pairs(launched, {{L"--mod-gci", L"Mods\\Discs\\ACE-2.0.1.iso"}}, base) == launched,
        "only the flag that loaded it matches");
  // The --iso value is the same file as a --mod-iso pair would name: never dropped (only the named flag).
  check(without_pairs(launched, {{L"--mod-iso", L"C:\\Games\\Melee.iso"}}, base) == launched,
        "the base disc stays");
  // Two layers, one switched off; a save layer (--mod-gci) too.
  const std::wstring two =
      L"melee_source.exe --mod-iso C:\\Mods\\A.iso --mod-gci \"C:\\Mods\\TE save.gci\" --mod-iso C:\\Mods\\B.iso --volume 0";
  check(without_pairs(two, {{L"--mod-iso", L"C:\\Mods\\A.iso"}}, base) ==
            L"melee_source.exe --mod-gci \"C:\\Mods\\TE save.gci\" --mod-iso C:\\Mods\\B.iso --volume 0",
        "the first of two discs");
  check(without_pairs(two, {{L"--mod-gci", L"c:/mods/te save.gci"}, {L"--mod-iso", L"C:\\Mods\\B.iso"}}, base) ==
            L"melee_source.exe --mod-iso C:\\Mods\\A.iso --volume 0",
        "a quoted save path and the last disc");
  // argv[0] is never a flag, and a flag as the last word has no value to match.
  check(without_pairs(L"--mod-iso C:\\A.iso", {{L"--mod-iso", L"C:\\A.iso"}}, base) ==
            L"--mod-iso C:\\A.iso",
        "argv[0] is kept");
  check(without_pairs(L"game.exe --mod-iso", {{L"--mod-iso", L"C:\\A.iso"}}, base) == L"game.exe --mod-iso",
        "a trailing flag stays");
  // Escaped quotes and backslashes keep their exact text.
  const std::wstring escaped = L"game.exe --name \"a \\\"b\\\" c\\\\\" --mod-iso \"C:\\A dir\\x.iso\"";
  check(without_pairs(escaped, {{L"--mod-iso", L"C:\\A dir\\x.iso"}}, base) == L"game.exe --name \"a \\\"b\\\" c\\\\\"",
        "escaped quotes in another argument");
  check(same_path(L"C:\\Games\\MeleeUnlocked\\Mods\\..\\Mods\\Discs\\x.iso", L"Mods/Discs/X.iso", base),
        "dot-dot and relative paths");
  check(!same_path(L"", L"", base), "an empty path matches nothing");
  if (!failures) std::printf("restart_args: all checks passed\n");
  return failures ? 1 : 0;
}

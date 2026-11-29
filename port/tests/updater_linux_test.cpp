// The updater's Linux half: the release .tar.gz's checks and in-process unpack (permission bits kept), and
// update.sh run on install folders made here (waits with an end, user files kept, the game started again).
// SPDX-License-Identifier: GPL-2.0-or-later
#include "updater.h"
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

extern char** environ;

namespace host {
void log(const char*, ...) {}
void request_exit(int) {}
}

namespace {
namespace fs = std::filesystem;
int failures = 0;
void check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++failures;
}
std::string quote(const std::string& s) {
  std::string out = "'";
  for (char c : s) { if (c == '\'') out += "'\\''"; else out += c; }
  return out + "'";
}
int sh(const std::string& command) { return std::system(command.c_str()); }
void write(const fs::path& p, const std::string& text, bool program = false) {
  fs::create_directories(p.parent_path());
  { std::ofstream(p, std::ios::binary) << text; }
  fs::permissions(p, program ? fs::perms(0755) : fs::perms(0644), fs::perm_options::replace);
}
std::string read(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), {});
}
bool runnable(const fs::path& p) { struct stat st{}; return stat(p.c_str(), &st) == 0 && (st.st_mode & S_IXUSR); }
pid_t spawn(const std::vector<std::string>& args) {
  std::vector<char*> argv;
  for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
  argv.push_back(nullptr);
  pid_t pid = 0;
  return posix_spawn(&pid, argv[0], nullptr, nullptr, argv.data(), environ) == 0 ? pid : -1;
}
bool alive(pid_t pid) { return kill(pid, 0) == 0; }
// The user's own files in an install: none of them is in a release, so an update leaves every one as it was.
const char* kUserFiles[] = {"User/GC/CardA/MemoryCardA.USA.raw", "User/Slippi/user.json", "port-settings.ini", "launcher.ini",
                            "Replays/Game_20261128T120000.slp", "Mods/Discs/Akaneia.iso", "Versions/1.0.0-legacy/melee_source"};
}  // namespace

int main() {
  using namespace host::updater;
  const fs::path root = fs::temp_directory_path() / ("mu-updater-linux-test-" + std::to_string(getpid()));
  std::error_code ec;
  fs::remove_all(root, ec);
  fs::create_directories(root);

  // The checks a download passes: the release's SHA-256.
  const std::string abc = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
  check(download_matches("abc", abc), "a download that matches the listed digest passes");
  check(!download_matches("abd", abc), "a damaged download of the same size is refused");

  // A release folder as the Linux package has it: programs with their exec bit, Sys, lib, a long file name.
  const std::string release = "MeleeUnlocked-9.9.9";
  const fs::path src = root / "src", folder = src / release;
  const std::string long_name = std::string(140, 'n') + ".png";
  write(folder / "MeleeUnlocked", "#!/bin/sh\necho new launcher\n", true);
  write(folder / "melee_source", "#!/bin/sh\necho 9.9.9\n", true);
  write(folder / "tools" / "7zr", "#!/bin/sh\nexit 0\n", true);
  write(folder / "Sys" / "codehandler.bin", "new codehandler");
  write(folder / "Shaders" / std::string(110, 'd') / long_name, "picture");
  {
    fs::create_directories(folder / "lib");
    std::ofstream big(folder / "lib" / "libbig.so", std::ios::binary);
    for (int i = 0; i < 300000; ++i) big << (char)(i * 7 % 251);
  }
  write(src / "Other" / "stray.txt", "x");
  write(src / "evil.txt", "x");
  const fs::path good = root / "good.tar.gz", pax = root / "pax.tar.gz", gnu = root / "gnu.tar.gz", stray = root / "stray.tar.gz",
                 evil = root / "evil.tar.gz", damaged = root / "damaged.tar.gz";
  const std::string in_src = "cd " + quote(src.string()) + " && tar ";
  check(sh(in_src + "-czf " + quote(good.string()) + " " + release) == 0 &&
        sh(in_src + "--format=pax -czf " + quote(pax.string()) + " " + release) == 0 &&
        sh(in_src + "--format=gnu -czf " + quote(gnu.string()) + " " + release) == 0 &&
        sh(in_src + "-czf " + quote(stray.string()) + " " + release + " Other") == 0 &&
        sh("cd " + quote((folder / "Sys").string()) + " && tar -P -czf " + quote(evil.string()) + " ../../evil.txt") == 0,
        "test archives made with tar");
  {
    std::string bytes = read(good);
    bytes[bytes.size() / 2] ^= 0x5a;
    std::ofstream(damaged, std::ios::binary) << bytes;
  }
  for (const fs::path& archive : {good, pax, gnu})
    check(archive_inside(archive.string(), release), "an archive holding only its release folder passes: " + archive.filename().string());
  check(!archive_inside(good.string(), "MeleeUnlocked-9.9.8"), "the wrong release folder is refused");
  check(!archive_inside(stray.string(), release), "an entry outside the release folder is refused");
  check(!archive_inside(evil.string(), "Sys") && !archive_inside(evil.string(), ".."), "an entry leaving its folder is refused");
  check(!archive_inside(damaged.string(), release), "a damaged archive is refused");
  check(!archive_inside((root / "missing.tar.gz").string(), release), "a missing archive is refused");

  // Unpacked in process: every byte, the programs still runnable, long names, nothing outside the folder.
  for (const fs::path& archive : {good, pax, gnu}) {
    const fs::path out = root / ("out-" + archive.stem().stem().string());
    const bool unpacked = unpack_download(archive.string(), out.string());
    const std::string big = read(out / release / "lib" / "libbig.so");
    bool same = big.size() == 300000;
    for (int i = 0; same && i < 300000; ++i) same = big[(size_t)i] == (char)(i * 7 % 251);
    check(unpacked && same && read(out / release / "Shaders" / std::string(110, 'd') / long_name) == "picture",
          "the release unpacks byte for byte without tar: " + archive.filename().string());
    check(runnable(out / release / "melee_source") && runnable(out / release / "MeleeUnlocked") && runnable(out / release / "tools" / "7zr") &&
          !runnable(out / release / "Sys" / "codehandler.bin"), "the programs keep their exec bit, data files stay data: " + archive.filename().string());
  }
  check(!unpack_download(evil.string(), (root / "out-evil" / "in").string()) && !fs::exists(root / "out-evil" / "evil.txt"),
        "an entry leaving the folder is not unpacked");
  check(!unpack_download(damaged.string(), (root / "out-damaged").string()), "a damaged archive does not unpack");

  // update.sh on an installed folder (a space and a quote in its path), as download_and_install leaves it: the
  // archive beside the game, unpacked into update_tmp with unpacked.txt. One install has only the archive (tar
  // fallback). A launcher that closes after 2 s is waited for; a game from the folder that hangs is ended after its
  // limit; a program from elsewhere is never ended.
  for (int pass = 0; pass < 2; ++pass) {
    const fs::path install = root / (pass ? "fallback install" : "it's my game");
    write(install / "MeleeUnlocked", "#!/bin/sh\necho old launcher\n", true);
    write(install / "melee_source", "#!/bin/sh\necho 1.0.42\n", true);
    write(install / "Sys" / "codehandler.bin", "old codehandler");
    write(install / "only-old.txt", "a file the new release does not have");
    for (const char* user : kUserFiles) write(install / user, std::string("player data: ") + user);
    fs::copy_file(good, install / "update.tar.gz", fs::copy_options::overwrite_existing);
    if (!pass) {
      check(unpack_download((install / "update.tar.gz").string(), (install / "update_tmp").string()), "launcher unpack into update_tmp");
      std::ofstream(install / "update_tmp" / "unpacked.txt") << "unpacked by the launcher\n";
    }
    const pid_t launcher = spawn({"/bin/sleep", "2"});
    fs::copy_file("/bin/sleep", install / "melee_hold", fs::copy_options::overwrite_existing);
    const pid_t hung = spawn({(install / "melee_hold").string(), "120"});
    const pid_t foreign = spawn({"/bin/sleep", "120"});
    const std::string relaunch = "echo \"started $*\" > relaunched.txt";
    const std::string script = install_script_sh(install.string(), (unsigned long)launcher, {(unsigned long)hung, (unsigned long)foreign, 999999ul},
                                                 relaunch, false);
    write(install / "update.sh", script);
    const auto started = std::chrono::steady_clock::now();
    // The launcher's own wait would be 30 s and a game's 60; the test shortens the game's.
    const pid_t runner = spawn({"/usr/bin/env", "MU_UPDATE_GAME_WAIT=3", "/bin/sh", (install / "update.sh").string()});
    int status = -1;
    // The launcher is left uncollected once it exits (a zombie, as when its parent still waits on its output):
    // it has closed all the same. The hung game is collected, as its parent would.
    for (int i = 0; i < 600; ++i) {
      waitpid(hung, nullptr, WNOHANG);
      if (waitpid(runner, &status, WNOHANG) == runner) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    for (int i = 0; i < 50 && !fs::exists(install / "relaunched.txt"); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const std::string where = pass ? " (tar fallback)" : " (unpacked by the launcher)";
    const std::string log = read(install / "update.log");
    std::printf("  update.sh finished in %.1f s, exit %d\n", seconds, WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "update.sh succeeds" + where);
    check(seconds >= 2.0, "update.sh waits for the launcher to close" + where);
    check(seconds < 25.0 && log.find("the launcher") == std::string::npos, "a launcher that exited but was not yet collected counts as closed" + where);
    waitpid(launcher, nullptr, 0);
    check(!alive(hung) && log.find("had not closed after 3 s, ending it") != std::string::npos, "a hung game from this folder is ended after its limit" + where);
    check(alive(foreign) && log.find("is not from this folder; going on") != std::string::npos, "a program from elsewhere is left running" + where);
    check(read(install / "melee_source") == "#!/bin/sh\necho 9.9.9\n" && read(install / "Sys" / "codehandler.bin") == "new codehandler" &&
          read(install / "Shaders" / std::string(110, 'd') / long_name) == "picture" &&
          read(install / "lib" / "libbig.so") == read(folder / "lib" / "libbig.so"), "the release's files are in place" + where);
    check(runnable(install / "melee_source") && runnable(install / "MeleeUnlocked") && runnable(install / "tools" / "7zr"),
          "the updated programs are runnable" + where);
    bool kept = fs::exists(install / "only-old.txt");
    for (const char* user : kUserFiles) kept = kept && read(install / user) == std::string("player data: ") + user;
    check(kept, "settings, saves, replays, mods and other versions are kept" + where);
    check(fs::exists(install / "relaunched.txt"), "update.sh starts the game again" + where);
    check(!fs::exists(install / "update.tar.gz") && !fs::exists(install / "update_tmp") && !fs::exists(install / "update.sh"),
          "no archive, unpack folder or script is left behind" + where);
    check(log.find("copying from") != std::string::npos && log.find("done") != std::string::npos, "update.log tells what happened" + where);
    kill(foreign, SIGKILL); waitpid(foreign, nullptr, 0);
    if (alive(hung)) { kill(hung, SIGKILL); waitpid(hung, nullptr, 0); }
  }
  // An archive that will not unpack: update.sh stops with the reason and changes nothing.
  {
    const fs::path install = root / "broken";
    write(install / "melee_source", "old");
    std::ofstream(install / "update.tar.gz") << "not an archive";
    write(install / "update.sh", install_script_sh(install.string(), 999998ul, {}, "echo started > relaunched.txt", false));
    const int code = sh("/bin/sh " + quote((install / "update.sh").string()) + " 2>/dev/null");
    check(code != 0 && read(install / "melee_source") == "old" && !fs::exists(install / "relaunched.txt") &&
          read(install / "update.log").find("Could not unpack the update.") != std::string::npos,
          "an archive that will not unpack changes nothing and does not restart");
  }
  fs::remove_all(root, ec);
  std::printf("%s\n", failures ? "Linux updater checks FAILED" : "Linux updater checks passed");
  return failures ? 1 : 0;
}

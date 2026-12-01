// Verification, routing, copy independence, replacement and save preservation.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "launcher_mod_catalog.h"
#include <windows.h>
#include <nlohmann/json.hpp>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
using namespace launcher::mod_catalog;
namespace fs = std::filesystem;
int failures = 0;
void check(bool ok, const char* what) { std::cout << (ok ? "ok   " : "FAIL ") << what << '\n'; failures += !ok; }
void write(const fs::path& p, const std::string& text) { fs::create_directories(p.parent_path()); std::ofstream(p, std::ios::binary) << text; }
std::string read(const fs::path& p) { std::ifstream f(p,std::ios::binary); return {std::istreambuf_iterator<char>(f),std::istreambuf_iterator<char>()}; }
// Windows' own tar (bsdtar) makes and reads the test zips: the launcher's zip reader lives in the updater.
std::wstring tar_exe() { wchar_t sys[MAX_PATH]; GetSystemDirectoryW(sys, MAX_PATH); return std::wstring(sys) + L"\\tar.exe"; }
bool run_tar(const std::wstring& args) {
  std::wstring cmd = L"\"" + tar_exe() + L"\" " + args;
  STARTUPINFOW si{sizeof si}; PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return false;
  WaitForSingleObject(pi.hProcess, 60000); DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread); CloseHandle(pi.hProcess); return code == 0;
}
bool make_zip(const fs::path& from, const fs::path& zip) { return run_tar(L"-a -cf \"" + zip.wstring() + L"\" -C \"" + from.wstring() + L"\" ."); }
bool unpack_zip_test(const std::string& zip, const std::string& dest) {
  return run_tar(L"-xf \"" + fs::u8path(zip).wstring() + L"\" -C \"" + fs::u8path(dest).wstring() + L"\"");
}
int main(int argc, char** argv) {
  const auto root=fs::temp_directory_path() / ("mu-mod-catalog-test-"+std::to_string(GetCurrentProcessId()));
  fs::create_directories(root);
  const std::string abc="ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
  std::string digest,error;
  check(!download_digest("","",&digest,&error),"a missing download hash is refused");
  check(download_digest("sha256:"+abc,"",&digest,&error)&&digest==abc,"GitHub SHA-256 is accepted");
  check(download_digest("",abc,&digest,&error),"a measured pinned hash is accepted");
  check(!download_digest("sha256:"+abc,std::string(64,'0'),&digest,&error),"a replaced release cannot override a pinned hash");
  check(!download_digest("sha256:wrong","",&digest,&error),"malformed digest refused");
  std::vector<CatalogMod> mods;
  nlohmann::json j={{"mods", {{{"id","te"},{"name","20XX TE"},{"repo","official/save"},{"page","https://example.com/release"},
    {"kind","gci"},{"one_click",true},{"policy","licensed"},{"sha256",abc},{"version","2"},{"future",5}}}}};
  check(parse(j.dump(),&mods,&error)&&mods.size()==1&&mods[0].version=="2"&&mods[0].one_click,"full catalog fields parse and unknown fields are ignored");
  j["mods"][0]["policy"]="official_page_only";
  check(parse(j.dump(),&mods,&error)&&!mods[0].one_click,"catalog download policy is retained");
  j["mods"][0]["id"]="../../escape";
  check(!parse(j.dump(),&mods,&error),"unsafe catalog IDs are refused");
  j["mods"][0]["id"]="te";j["mods"].push_back(j["mods"][0]);
  check(!parse(j.dump(),&mods,&error),"duplicate catalog IDs are refused");
  j["mods"].erase(1); j["mods"][0]["policy"]="permission_granted";
  j["mods"][0]["output_sha256"]=abc; j["mods"][0]["note"]="Untested on the Static Recomp.";
  check(parse(j.dump(),&mods,&error)&&mods[0].one_click&&mods[0].output_sha256==abc&&mods[0].note=="Untested on the Static Recomp.","permitted downloads retain result hashes and support notes");
  j["mods"][0]["output_sha256"]="not-a-hash";
  check(!parse(j.dump(),&mods,&error),"malformed result hashes cannot enter the catalog");
  j["mods"][0]["output_sha256"]=abc; j["mods"][0]["note"]="first\nsecond";
  check(!parse(j.dump(),&mods,&error),"multiline metadata cannot enter card support notes");
  // Validate the launcher's actual offline catalog so packaging cannot ship a stale fallback.
  const fs::path source_file=fs::path(__FILE__).parent_path().parent_path()/"app/launcher_mods.inl";
  const std::string launcher=read(source_file), open_marker="R\"catalog(", close_marker=")catalog\"";
  const size_t open=launcher.find(open_marker), close=open==std::string::npos ? std::string::npos : launcher.find(close_marker,open+open_marker.size());
  std::vector<CatalogMod> defaults;
  const bool parsed_defaults=open!=std::string::npos&&close!=std::string::npos&&parse(launcher.substr(open+open_marker.size(),close-open-open_marker.size()),&defaults,&error);
  check(parsed_defaults&&defaults.size()==10,"embedded offline catalog contains all ten planned mods");
  std::set<std::string> default_ids;
  bool ready=parsed_defaults;
  const std::string xdelta_pin="d81f59b2fe5e8589c0ee9782e231c805084f4d23dfade413903a4cad63b4e342";
  for(const auto& item:defaults) {
    default_ids.insert(item.id);
    ready&=(item.one_click||item.id=="melee3d"||item.id=="meleemaker"||item.id=="roguemelee"||item.id=="animelee"||item.id=="animelee-dbz")&&valid_sha256(item.sha256)&&!item.url.empty()&&!item.tag.empty()&&!item.asset_pattern.empty()&&!item.version.empty()&&!item.credits.empty();
    if(item.kind!="gci") ready&=valid_sha256(item.patch_sha256)&&item.tool_sha256==xdelta_pin;
    if(item.id=="akaneia"||item.id=="ace"||item.id=="hackpack"||item.id=="melee3d"||item.id=="meleemaker"||item.id=="roguemelee"||item.id=="animelee"||item.id=="animelee-dbz") ready&=valid_sha256(item.output_sha256)&&!item.note.empty();
  }
  check(ready&&default_ids==std::set<std::string>{"te","tmce","akaneia","ace","hackpack","melee3d","meleemaker","roguemelee","animelee","animelee-dbz"},"every planned offline row has one-click retrieval (Melee 3D, Melee Maker, rogueMelee, Animelee: link only, no permission on record) and its required verification pins");
  const std::string detected_json=R"({"items":[{"id":"custom123","key":"abcd","kind":"asset_mod","name":"ACE in a filename","path":"Mods/Discs/a.iso","needs_engine":"either","status":"supported","enabled":true},{"id":"tmce","key":"tmce","kind":"tmce","path":"Mods/Discs/t.iso","needs_engine":"source","status":"supported"},{"id":"bad","key":"bad","kind":"code_mod","needs_engine":"recomp","status":"not_supported_yet"}]})";
  const auto found=detected(detected_json);
  check(found.size()==3&&found[0].id=="custom123","detected kinds and content IDs retained without name guesses");
  check(play_engine(found[0],"recomp")=="recomp"&&play_engine(found[0],"source")=="source","both-engine packs follow the player's selection");
  check(play_engine(found[1],"recomp")=="source"&&!playable(found[2]),"Source-only and unsupported routing follows metadata");
  Installed known_code=found[2]; known_code.status="supported";
  check(playable(known_code)&&play_engine(known_code,"source")=="recomp","a code mod the scan knows (Melee 3D) plays on the Static Recomp");
  Installed any_code=found[0]; any_code.kind="code_mod"; any_code.status="untested";   // needs_engine "either"
#ifndef MELEE_NO_SLIPPI
  check(play_engine(any_code,"source")=="recomp"&&play_engine(any_code,"recomp")=="recomp","an unknown code mod disc (SD Remix) plays on the Static Recomp even with the Source Port picked");
  Installed ace=found[0]; ace.kind="mex"; ace.name="ACE"; ace.id="ace"; ace.status="supported";   // needs_engine "either"
  check(play_engine(ace,"source")=="recomp","ACE plays on the Static Recomp, where its select pages work");
  Installed other=found[0]; other.kind="mex"; other.name="Akaneia 1.0.1"; other.status="supported";
  check(play_engine(other,"source")=="source","another m-ex disc still follows the player's pick");
#endif
  write(root/"original.iso","abc");
  check(sha256_file(root/"original.iso")==abc,"streaming SHA-256 matches the standard vector");
  CatalogMod m;m.id="mod";m.sha256=abc;mods={m};
  check(matching_archive(mods,abc)&&!matching_archive(mods,std::string(64,'0')),"dropped archives require exact catalog hashes");
  write(root/"tools/xdelta-untrusted.exe","wrong");write(root/"tools/xdelta-verified.EXE","abc");
  check(pinned_xdelta(root/"tools",abc).filename()=="xdelta-verified.EXE","selection skips an unpinned tool and handles uppercase extension");
  check(pinned_xdelta(root/"tools","").empty(),"a tool cannot be selected without a pin");
  check(shipped_tool(root,"xdelta-verified.EXE",abc).filename()=="xdelta-verified.EXE","shipped tools are found under the launcher tools directory");
  check(shipped_tool(root,"missing.exe",abc).empty()&&shipped_tool(root,"xdelta-verified.EXE","").empty(),"missing or unpinned shipped tools are refused");
  write(root/"tools/xdelta-verified.EXE","changed");
  check(shipped_tool(root,"xdelta-verified.EXE",abc).empty(),"altered shipped tool bytes are refused");
  write(root/"tools/xdelta-verified.EXE","abc");
  const auto pack=root/"game/Mods/Discs/mod.iso";
  check(copy_pack(root/"original.iso",pack,true,&error),"pack copy installs atomically");
  write(root/"original.iso","edited");check(read(pack)=="abc","editing the original cannot change the installed pack");
  check(copy_pack(root/"original.iso",pack,true,&error)&&read(pack)=="edited","an update replaces the installed contents");
  check(!copy_pack(root/"missing.iso",pack,true,&error)&&read(pack)=="edited","failed update preserves the installed disc");
  write(root/"game/User/GC/Mods/mod/save.gci","save");write(root/"game/Mods/.cache/detected.json","cache");
  check(!remove_pack(root/"game",root/"original.iso",&error),"remove refuses unmanaged original files");
  check(remove_pack(root/"game",pack,&error)&&!fs::exists(pack)&&read(root/"game/User/GC/Mods/mod/save.gci")=="save","remove clears the disc/cache and keeps saves");
  check(link_pack(root/"game",root/"original.iso",&error)&&remove_pack(root/"game",root/"original.iso",&error)&&fs::exists(root/"original.iso"),"removing a managed link keeps the original disc");
  write(root/"settings.ini","volume 17\nmod_te_enabled 0\nmod_enabled abcd 0\n");
  check(enable_pack(root/"settings.ini","te",true,&error)&&enable_pack(root/"settings.ini","abcd",true,&error)&&read(root/"settings.ini").find("volume 17")!=std::string::npos&&read(root/"settings.ini").find("mod_enabled abcd 1")!=std::string::npos,"launcher choices preserve other preferences");
  fs::create_directories(root/"blocked.ini");
  check(!enable_pack(root/"blocked.ini","te",true,&error),"unreadable existing settings cannot be overwritten");
  write(root/"patch.xdelta","fake");
  check(!apply_delta(root/"tools/xdelta-verified.EXE",std::string(64,'0'),root/"patch.xdelta",abc,root/"original.iso",root/"output.iso",&error)&&!fs::exists(root/"output.iso"),"unverified executables are refused before starting a process");
  // Optional integration gate uses an independently verified official xdelta and synthetic data.
  if(argc==5) {
    const fs::path tool=fs::u8path(argv[1]),patch=fs::u8path(argv[2]),source=fs::u8path(argv[3]),expected=fs::u8path(argv[4]);
    check(apply_delta(tool,sha256_file(tool),patch,sha256_file(patch),source,root/"synthetic.out",&error)&&read(root/"synthetic.out")==read(expected),"verified xdelta applies a synthetic patch byte for byte");
    std::atomic<bool> cancelled{true};
    check(!apply_delta(tool,sha256_file(tool),patch,sha256_file(patch),source,root/"cancelled.out",&error,&cancelled)&&!fs::exists(root/"cancelled.out")&&error=="Cancelled. Nothing was installed.","cancelled patch jobs leave no staged output");

  }
  {  // kind "plugin" (a game plugin): a release zip into Mods/Plugins/<folder>, On / Off, Update, Remove
    nlohmann::json pj={{"mods",{{{"id","shffl"},{"name","SHFFL"},{"repo","owner/repo"},{"page","https://example.com/p"},
      {"kind","plugin"},{"folder","SHFFL"},{"one_click",true},{"policy","licensed"},{"asset_pattern","SHFFL.zip"}}}}};
    check(parse(pj.dump(),&mods,&error)&&mods.size()==1&&mods[0].folder=="SHFFL"&&mods[0].kind=="plugin","a plugin entry parses with its folder");
    pj["mods"][0]["folder"]="../Plugins"; check(!parse(pj.dump(),&mods,&error),"an unsafe plugin folder is refused");
    pj["mods"][0].erase("folder"); check(!parse(pj.dump(),&mods,&error),"a plugin entry needs its folder");
    const auto game=root/"plugin-game"; fs::create_directories(game);
    write(root/"p-good/Mods/Plugins/SHFFL/mu_media.dll","dll v1"); write(root/"p-good/Mods/Plugins/SHFFL/MeleeUnlockedMedia.exe","exe");
    write(root/"p-bad/Mods/Plugins/SHFFL/mu_media.dll","dll"); write(root/"p-bad/melee_source.exe","replaced");
    write(root/"p-nodll/Mods/Plugins/SHFFL/readme.txt","no plugin");
    const bool zips=make_zip(root/"p-good",root/"good.zip")&&make_zip(root/"p-bad",root/"bad.zip")&&make_zip(root/"p-nodll",root/"nodll.zip");
    check(zips,"test zips made");
    const auto P=[&](){return plugin_state(game,"SHFFL");};
    const std::string good=sha256_file(root/"good.zip");
    check(!install_plugin(game,root/"good.zip",std::string(64,'0'),"SHFFL","1.0.0",unpack_zip_test,&error)&&P()==PluginState::None,
          "a zip that is not the pinned SHA-256 is refused");
    check(install_plugin(game,root/"good.zip",good,"SHFFL","1.0.0",unpack_zip_test,&error)&&P()==PluginState::On&&
          read(game/"Mods/Plugins/SHFFL/mu_media.dll")=="dll v1"&&plugin_version(game,"SHFFL")=="1.0.0","the verified zip installs into Mods/Plugins/SHFFL, on");
    check(!install_plugin(game,root/"bad.zip",sha256_file(root/"bad.zip"),"SHFFL","9",unpack_zip_test,&error)&&!fs::exists(game/"melee_source.exe")&&
          read(game/"Mods/Plugins/SHFFL/mu_media.dll")=="dll v1","a zip with files outside its plugin folder is refused, the installed one kept");
    check(!install_plugin(game,root/"nodll.zip",sha256_file(root/"nodll.zip"),"SHFFL","9",unpack_zip_test,&error)&&plugin_version(game,"SHFFL")=="1.0.0",
          "a zip with no plugin DLL is refused");
    check(enable_plugin(game,"SHFFL",false,&error)&&P()==PluginState::Off&&fs::exists(game/"Mods/Plugins/SHFFL.off/mu_media.dll")&&
          !fs::exists(game/"Mods/Plugins/SHFFL"),"Off moves it out of the game's reach");
    write(root/"p-good/Mods/Plugins/SHFFL/mu_media.dll","dll v2");
    check(make_zip(root/"p-good",root/"good2.zip")&&install_plugin(game,root/"good2.zip",sha256_file(root/"good2.zip"),"SHFFL","1.0.1",unpack_zip_test,&error)&&
          P()==PluginState::Off&&read(game/"Mods/Plugins/SHFFL.off/mu_media.dll")=="dll v2"&&plugin_version(game,"SHFFL")=="1.0.1","an Update while Off stays Off");
    check(enable_plugin(game,"SHFFL",true,&error)&&P()==PluginState::On,"On puts it back");
    check(remove_plugin(game,"SHFFL",&error)&&P()==PluginState::None,"Remove takes it out");
    std::error_code pe;
    check(fs::is_empty(game/"Mods/Plugins",pe)&&!fs::exists(game/"melee_source.exe"),"nothing else was left or written");
  }
  fs::remove_all(root);
  std::cout << (failures?"FAILED":"PASS") << ": mod catalog, " << failures << " failures\n";
  return failures?1:0;
}

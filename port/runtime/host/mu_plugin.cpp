// Plugins (mu_plugin.h): the loader and the game's side of the table.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "mu_plugin.h"
#include "test_env.h"
#include "audio.h"
#ifdef MELEE_NO_SLIPPI
#include "netplay_state.h"   // the same jukebox names, from the neutral netplay state
#else
#include "../hle/jukebox.h"
#endif

#include <imgui.h>

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#ifndef MELEE_PORT_VERSION
#define MELEE_PORT_VERSION "dev"
#endif

namespace host {
void log(const char* fmt, ...);
void* window_native();
uint32_t retrace_count();
}

namespace mu_plugin {
namespace {
std::atomic<uint32_t (*)(int)> g_pad_source{nullptr};
std::atomic<uint32_t> g_action[MU_PAD_ACTIONS]{0x0001u, 0x0002u, 0u, 0u, 0u};   // D-pad Left, D-pad Right, the rest none
uint32_t h_pad_buttons(int port) { const auto f = g_pad_source.load(); return f && port >= 0 && port < 4 ? f(port) : 0u; }
void h_set_pad_action(int action, uint32_t buttons) {
  if (action < 0 || action >= MU_PAD_ACTIONS) return;
  buttons &= 0x1F7Fu;   // the GameCube buttons only
  if (!buttons && action <= MU_PAD_NEXT) buttons = action == MU_PAD_PREVIOUS ? 0x0001u : 0x0002u;
  g_action[action].store(buttons);
}
}  // namespace
void set_pad_source(uint32_t (*buttons)(int port)) { g_pad_source.store(buttons); }
uint32_t pad_action(int action) { return action >= 0 && action < MU_PAD_ACTIONS ? g_action[action].load() : 0u; }

namespace {

struct Link { LinkUp up = nullptr; LinkSend send = nullptr; LinkName name = nullptr; };
Link g_links[3];
Widgets g_widgets;
MuPluginHost g_host{};
MuPlugin g_plugin{};
const MuPlugin* g_loaded = nullptr;
std::once_flag g_once;
std::wstring g_game_dir, g_plugin_dir;

// ---- the table ----
void h_log(const char* text) { host::log("%s", text ? text : ""); }
const char* h_getenv(const char* name) { return host::test_env::getenv(name); }
const wchar_t* h_game_dir() { return g_game_dir.c_str(); }
const wchar_t* h_plugin_dir() { return g_plugin_dir.c_str(); }
void* h_window() { return host::window_native(); }
uint32_t h_retrace() { return host::retrace_count(); }
uint64_t h_now() {
  return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
int h_hidden() {
#ifdef _WIN32
  HWND w = (HWND)host::window_native();
  return !w || !IsWindowVisible(w) ? 1 : 0;
#else
  return 0;
#endif
}
void* h_context() { return g_widgets.context ? g_widgets.context() : ImGui::GetCurrentContext(); }
void h_allocators(void** a, void** f, void** u) {
  ImGuiMemAllocFunc af = nullptr; ImGuiMemFreeFunc ff = nullptr; void* ud = nullptr;
  ImGui::GetAllocatorFunctions(&af, &ff, &ud);
  if (a) *a = (void*)af;
  if (f) *f = (void*)ff;
  if (u) *u = ud;
}
int h_game_volume() { return host::audio_volume(); }
void h_set_game_volume(int v) { host::audio_set_volume(v); }
int h_music_volume() { return slippi::jukebox::user_volume(); }
void h_set_music_volume(int v) { slippi::jukebox::set_user_volume(v); }
void h_duck(float g) {
#ifndef MELEE_NO_SLIPPI
  slippi::jukebox::set_music_duck(g);
#else
  (void)g;
#endif
}
int h_link_up(int kind, uint8_t* self) {
  if (kind < 1 || kind > 2 || !g_links[kind].up) return 0;
  uint8_t s = 0xFE;
  const int up = g_links[kind].up(&s);
  if (self) *self = s;
  return up;
}
void h_link_send(int kind, const uint8_t* data, size_t size) {
  if (kind >= 1 && kind <= 2 && g_links[kind].send && data && size && size <= 190) g_links[kind].send(data, size);
}
int h_link_name(int kind, uint8_t id, char* out, size_t cap) {
  if (out && cap) out[0] = 0;
  if (kind < 1 || kind > 2 || !g_links[kind].name || !out || !cap) return 0;
  return g_links[kind].name(id, out, cap);
}
int h_button(const char* label) { return g_widgets.button ? g_widgets.button(label) : (int)ImGui::Button(label); }
int h_slider(const char* label, int* v, int lo, int hi, const char* fmt) {
  return g_widgets.slider ? g_widgets.slider(label, v, lo, hi, fmt) : (int)ImGui::SliderInt(label, v, lo, hi, fmt);
}
int h_toggle(const char* label, int* v) {
  if (g_widgets.toggle) return g_widgets.toggle(label, v);
  bool b = *v != 0;
  const bool c = ImGui::Checkbox(label, &b);
  *v = b ? 1 : 0;
  return c;
}

void load() {
#ifdef _WIN32
  wchar_t exe[MAX_PATH]{};
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  g_game_dir = exe;
  g_game_dir.resize(g_game_dir.find_last_of(L"\\/"));
  g_plugin_dir = g_game_dir + L"\\Mods\\Plugins\\SHFFL";
  const std::wstring dll = g_plugin_dir + L"\\mu_media.dll";
  if (GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES) return;   // no plugin: the game as it ships
  // Its own folder first for its dependencies.
  HMODULE m = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  if (!m) { host::log("plugin: SHFFL did not load (error %lu)", (unsigned long)GetLastError()); return; }
  const uint32_t* api = (const uint32_t*)GetProcAddress(m, MU_PLUGIN_API_NAME);
  const auto init = (MuPluginInitFn)(void*)GetProcAddress(m, MU_PLUGIN_INIT_NAME);
  if (!api || !init || *api != MU_PLUGIN_API) {
    host::log("plugin: SHFFL is for another plugin version (%u, this game takes %u): not loaded", api ? *api : 0u, (unsigned)MU_PLUGIN_API);
    FreeLibrary(m);
    return;
  }
  g_host.api = MU_PLUGIN_API;
  g_host.size = sizeof g_host;
  g_host.game_version = MELEE_PORT_VERSION;
  g_host.imgui_version = IMGUI_VERSION;
  g_host.log = h_log;
  g_host.test_getenv = h_getenv;
  g_host.game_dir = h_game_dir;
  g_host.plugin_dir = h_plugin_dir;
  g_host.game_window = h_window;
  g_host.retrace_count = h_retrace;
  g_host.now_ms = h_now;
  g_host.hidden_run = h_hidden;
  g_host.imgui_context = h_context;
  g_host.imgui_allocators = h_allocators;
  g_host.game_volume = h_game_volume;
  g_host.set_game_volume = h_set_game_volume;
  g_host.music_volume = h_music_volume;
  g_host.set_music_volume = h_set_music_volume;
  g_host.set_music_duck = h_duck;
  g_host.link_up = h_link_up;
  g_host.link_send = h_link_send;
  g_host.link_name = h_link_name;
  g_host.ui_button = h_button;
  g_host.ui_slider = h_slider;
  g_host.ui_toggle = h_toggle;
  g_host.pad_buttons = h_pad_buttons;
  g_host.set_pad_action = h_set_pad_action;
  MuPlugin p{};
  if (!init(&g_host, &p) || p.api != MU_PLUGIN_API || p.size < sizeof(MuPlugin) || !p.tick || !p.panel_open || !p.panel_toggle ||
      !p.panel_back || !p.panel_open_at || !p.draw_overlay || !p.draw_mini || !p.take_settings_changed || !p.settings_section ||
      !p.media_key || !p.room_message || !p.shutdown) {
    host::log("plugin: SHFFL refused to start");
    FreeLibrary(m);
    return;
  }
  g_plugin = p;
  g_loaded = &g_plugin;
  host::log("plugin: %s loaded (plugin API %u)", p.name ? p.name : "SHFFL", (unsigned)MU_PLUGIN_API);
  // Its threads stop before the game's own statics go (the module itself stays loaded to the end).
  std::atexit([] { if (g_loaded) g_loaded->shutdown(); });
#endif
}

}  // namespace

const MuPlugin* media() {
  std::call_once(g_once, load);
  return g_loaded;
}

void set_link(int kind, LinkUp up, LinkSend send, LinkName name) {
  if (kind >= 1 && kind <= 2) g_links[kind] = Link{up, send, name};
}
void set_widgets(const Widgets& w) { g_widgets = w; }

void room_message(int kind, uint8_t from, const uint8_t* data, size_t size) {
  if (const MuPlugin* p = media()) p->room_message(kind, from, data, size);
}

void tick() {
  if (const MuPlugin* p = media()) p->tick();
}

}  // namespace mu_plugin

// Proximity voice on Linux: the microphone, the keyboard push to talk and the "hear yourself" output,
// all through SDL2 (the same library the game's sound uses here, audio_sdl.cpp).
// SPDX-License-Identifier: GPL-2.0-or-later
#include "voice_device.h"
#include "host.h"
#include <SDL.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <mutex>
#include <vector>

namespace host::voice::device {
namespace {
SDL_AudioDeviceID g_capture = 0;
std::mutex g_monitor_mutex;
SDL_AudioDeviceID g_monitor = 0;

bool audio_ready() { return SDL_WasInit(SDL_INIT_AUDIO) || SDL_InitSubSystem(SDL_INIT_AUDIO) == 0; }

void monitor_callback(void*, Uint8* stream, int bytes) {
  static thread_local std::vector<float> mixed;
  const size_t frames = (size_t)bytes / (2 * sizeof(float));
  mixed.assign(frames * 2, 0.0f);
  voice::mix(mixed.data(), frames, (uint32_t)kSampleRate, 1.0);
  float* out = (float*)stream;
  for (size_t i = 0; i < frames * 2; ++i) out[i] = std::clamp(mixed[i] / 32768.0f, -1.0f, 1.0f);
}
}  // namespace

bool capture_open(const std::string& id, std::string* error) {
  capture_close();
  if (!audio_ready()) { if (error) *error = "Sound is not available."; return false; }
  SDL_AudioSpec want{}, have{};
  want.freq = kSampleRate; want.format = AUDIO_F32SYS; want.channels = 1; want.samples = 480;   // SDL converts from the device's own format
  g_capture = SDL_OpenAudioDevice(id.empty() ? nullptr : id.c_str(), 1, &want, &have, 0);
  if (!g_capture && !id.empty()) g_capture = SDL_OpenAudioDevice(nullptr, 1, &want, &have, 0);   // that microphone is gone: the default one
  if (!g_capture) { if (error) *error = "No microphone found."; return false; }
  SDL_PauseAudioDevice(g_capture, 0);
  host::log("voice: capture open (SDL)");
  return true;
}

int capture_read(float* out, int max, int timeout_ms) {
  if (!g_capture || max <= 0) return -1;
  for (int waited = 0;; waited += 5) {
    if (SDL_GetAudioDeviceStatus(g_capture) == SDL_AUDIO_STOPPED) return -1;
    const Uint32 queued = SDL_GetQueuedAudioSize(g_capture);
    if (queued >= sizeof(float)) {
      const Uint32 take = std::min<Uint32>(queued - queued % sizeof(float), (Uint32)max * sizeof(float));
      return (int)(SDL_DequeueAudio(g_capture, out, take) / sizeof(float));
    }
    if (waited >= timeout_ms) return 0;
    SDL_Delay(5);
  }
}

void capture_close() {
  if (g_capture) { SDL_CloseAudioDevice(g_capture); g_capture = 0; }
}

std::vector<Device> capture_list() {
  std::vector<Device> out;
  if (!audio_ready()) return out;
  const int count = SDL_GetNumAudioDevices(1);
  for (int i = 0; i < count; ++i)
    if (const char* name = SDL_GetAudioDeviceName(i, 1)) out.push_back({name, name});
  return out;
}

// The setting holds a Windows virtual key: letters and digits are their own upper-case characters.
bool key_down(int key) {
  if (!SDL_GetKeyboardFocus()) return false;
  SDL_Scancode code = SDL_SCANCODE_UNKNOWN;
  if (key >= 0x70 && key <= 0x7B) code = (SDL_Scancode)(SDL_SCANCODE_F1 + (key - 0x70));   // VK_F1..VK_F12
  else if (key == 0x13) code = SDL_SCANCODE_PAUSE;
  else if (key == 0x91) code = SDL_SCANCODE_SCROLLLOCK;
  else if (std::isalnum(key) && key < 128) code = SDL_GetScancodeFromKey((SDL_Keycode)std::tolower(key));
  else return false;
  int count = 0;
  const Uint8* keys = SDL_GetKeyboardState(&count);
  return keys && code != SDL_SCANCODE_UNKNOWN && (int)code < count && keys[code];
}

bool monitor_start() {
  std::lock_guard<std::mutex> lock(g_monitor_mutex);
  if (g_monitor) return true;
  if (!audio_ready()) return false;
  SDL_AudioSpec want{}, have{};
  want.freq = kSampleRate; want.format = AUDIO_F32SYS; want.channels = 2; want.samples = 512; want.callback = monitor_callback;
  g_monitor = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
  if (!g_monitor) return false;
  SDL_PauseAudioDevice(g_monitor, 0);
  return true;
}
void monitor_stop() {
  std::lock_guard<std::mutex> lock(g_monitor_mutex);
  if (g_monitor) { SDL_CloseAudioDevice(g_monitor); g_monitor = 0; }
}
}  // namespace host::voice::device

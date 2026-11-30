// Proximity voice on Windows: the microphone through WASAPI shared capture (any device format, mixed
// down to mono and brought to 48 kHz here), the keyboard push to talk, and the small output that plays
// "hear yourself" where no game audio runs.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "voice_device.h"
#include "host.h"
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ksmedia.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <thread>

namespace host::voice::device {
namespace {
std::string to_utf8(const wchar_t* w) {
  if (!w) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
  std::string s(n > 0 ? n - 1 : 0, '\0');
  if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
  return s;
}
std::wstring to_wide(const std::string& s) {
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
  std::wstring w(n > 0 ? n - 1 : 0, L'\0');
  if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
  return w;
}
void com_on_this_thread() {
  thread_local bool done = false;
  if (!done) { CoInitializeEx(nullptr, COINIT_MULTITHREADED); done = true; }
}

// How one endpoint stores a sample.
struct Format {
  uint32_t rate = 0;
  uint16_t channels = 0, bytes = 0;   // bytes per sample
  bool floating = false;
  bool read(const WAVEFORMATEX* f) {
    if (!f) return false;
    rate = f->nSamplesPerSec; channels = f->nChannels; bytes = (uint16_t)(f->wBitsPerSample / 8);
    floating = f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    if (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE && f->cbSize >= 22)
      floating = IsEqualGUID(((const WAVEFORMATEXTENSIBLE*)f)->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) != 0;
    else if (f->wFormatTag != WAVE_FORMAT_PCM && f->wFormatTag != WAVE_FORMAT_IEEE_FLOAT) return false;
    if (!rate || !channels || channels > 32) return false;
    return floating ? bytes == 4 : (bytes == 2 || bytes == 3 || bytes == 4);
  }
  float sample(const uint8_t* p) const {
    if (floating) { float v; std::memcpy(&v, p, 4); return v; }
    if (bytes == 2) { int16_t v; std::memcpy(&v, p, 2); return v / 32768.0f; }
    if (bytes == 3) { const int32_t v = (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) >> 8; return v / 8388608.0f; }
    int32_t v; std::memcpy(&v, p, 4); return v / 2147483648.0f;
  }
};

struct Capture {
  IAudioClient* client = nullptr;
  IAudioCaptureClient* capture = nullptr;
  HANDLE event = nullptr;
  Format format;
  std::vector<float> ready;      // mono, 48 kHz, waiting to be read
  size_t ready_at = 0;
  float previous = 0;
  double phase = 0;              // position between `previous` and the next input sample
} g_capture;

void capture_release() {
  if (g_capture.client) g_capture.client->Stop();
  if (g_capture.capture) { g_capture.capture->Release(); g_capture.capture = nullptr; }
  if (g_capture.client) { g_capture.client->Release(); g_capture.client = nullptr; }
  if (g_capture.event) { CloseHandle(g_capture.event); g_capture.event = nullptr; }
  g_capture.ready.clear(); g_capture.ready_at = 0; g_capture.previous = 0; g_capture.phase = 0;
}

IMMDevice* find_device(EDataFlow flow, const std::string& id) {
  IMMDeviceEnumerator* enumerator = nullptr;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&enumerator))) return nullptr;
  IMMDevice* device = nullptr;
  if (!id.empty() && FAILED(enumerator->GetDevice(to_wide(id).c_str(), &device))) device = nullptr;
  if (!device && FAILED(enumerator->GetDefaultAudioEndpoint(flow, eConsole, &device))) device = nullptr;
  enumerator->Release();
  return device;
}
}  // namespace

bool capture_open(const std::string& id, std::string* error) {
  com_on_this_thread();
  capture_release();
  const auto fail = [&](const char* text) { if (error) *error = text; capture_release(); return false; };
  IMMDevice* device = find_device(eCapture, id);
  if (!device) return fail("No microphone found.");
  HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&g_capture.client);
  device->Release();
  if (FAILED(hr)) return fail(hr == E_ACCESSDENIED ? "Windows is blocking microphone access (Settings, Privacy, Microphone)." : "The microphone could not be opened.");
  WAVEFORMATEX* mix = nullptr;
  if (FAILED(g_capture.client->GetMixFormat(&mix)) || !g_capture.format.read(mix)) {
    if (mix) CoTaskMemFree(mix);
    return fail("The microphone's format is not supported.");
  }
  hr = g_capture.client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 2000000, 0, mix, nullptr);
  CoTaskMemFree(mix);
  if (FAILED(hr)) return fail(hr == E_ACCESSDENIED ? "Windows is blocking microphone access (Settings, Privacy, Microphone)." : "The microphone could not be started.");
  g_capture.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!g_capture.event || FAILED(g_capture.client->SetEventHandle(g_capture.event)) ||
      FAILED(g_capture.client->GetService(__uuidof(IAudioCaptureClient), (void**)&g_capture.capture)) ||
      FAILED(g_capture.client->Start()))
    return fail("The microphone could not be started.");
  host::log("voice: capture %u Hz, %u channels, %s%u", g_capture.format.rate, g_capture.format.channels,
            g_capture.format.floating ? "float" : "pcm", g_capture.format.bytes * 8);
  return true;
}

int capture_read(float* out, int max, int timeout_ms) {
  Capture& c = g_capture;
  if (!c.capture || max <= 0) return -1;
  if (c.ready_at >= c.ready.size()) {
    c.ready.clear(); c.ready_at = 0;
    WaitForSingleObject(c.event, (DWORD)std::max(0, timeout_ms));
    const double step = (double)c.format.rate / kSampleRate;   // input samples per output sample
    const size_t frame_bytes = (size_t)c.format.channels * c.format.bytes;
    for (;;) {
      UINT32 packet = 0;
      if (FAILED(c.capture->GetNextPacketSize(&packet))) return -1;
      if (!packet) break;
      BYTE* data = nullptr; UINT32 frames = 0; DWORD flags = 0;
      if (FAILED(c.capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) return -1;
      const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) || !data;
      for (UINT32 i = 0; i < frames; ++i) {
        float mono = 0;
        if (!silent) {
          const uint8_t* p = data + (size_t)i * frame_bytes;
          for (uint16_t ch = 0; ch < c.format.channels; ++ch) mono += c.format.sample(p + (size_t)ch * c.format.bytes);
          mono /= (float)c.format.channels;
        }
        while (c.phase < 1.0) {
          c.ready.push_back(c.previous + (mono - c.previous) * (float)c.phase);
          c.phase += step;
        }
        c.phase -= 1.0;
        c.previous = mono;
      }
      c.capture->ReleaseBuffer(frames);
      if (c.ready.size() > (size_t)kSampleRate) break;   // a second waiting: hand it over
    }
  }
  const int n = (int)std::min<size_t>((size_t)max, c.ready.size() - c.ready_at);
  if (n > 0) { std::memcpy(out, c.ready.data() + c.ready_at, (size_t)n * sizeof(float)); c.ready_at += (size_t)n; }
  return n;
}

void capture_close() { capture_release(); }

std::vector<Device> capture_list() {
  com_on_this_thread();
  std::vector<Device> out;
  IMMDeviceEnumerator* enumerator = nullptr;
  IMMDeviceCollection* devices = nullptr;
  if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&enumerator)) &&
      SUCCEEDED(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &devices))) {
    UINT count = 0;
    devices->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
      IMMDevice* d = nullptr;
      if (FAILED(devices->Item(i, &d))) continue;
      LPWSTR id = nullptr;
      IPropertyStore* props = nullptr;
      if (SUCCEEDED(d->GetId(&id)) && SUCCEEDED(d->OpenPropertyStore(STGM_READ, &props))) {
        PROPVARIANT name;
        PropVariantInit(&name);
        if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &name)) && name.vt == VT_LPWSTR)
          out.push_back({to_utf8(id), to_utf8(name.pwszVal)});
        PropVariantClear(&name);
      }
      if (props) props->Release();
      if (id) CoTaskMemFree(id);
      d->Release();
    }
  }
  if (devices) devices->Release();
  if (enumerator) enumerator->Release();
  return out;
}

bool key_down(int key) {
  if (key <= 0 || key > 255 || !(GetAsyncKeyState(key) & 0x8000)) return false;
  DWORD owner = 0;
  const HWND front = GetForegroundWindow();
  return front && GetWindowThreadProcessId(front, &owner) && owner == GetCurrentProcessId();
}

// ---- "hear yourself" without game audio
namespace {
std::atomic<bool> g_monitor_run{false}, g_monitor_alive{false};

// Detached, never joined: a thread object still joinable when the process exits ends it with an error.
void monitor_session() {
  com_on_this_thread();
  IMMDevice* device = find_device(eRender, "");
  IAudioClient* client = nullptr;
  IAudioRenderClient* render = nullptr;
  HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  WAVEFORMATEX* mix = nullptr;
  Format format;
  UINT32 buffer_frames = 0;
  bool ok = device && event && SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&client)) &&
            SUCCEEDED(client->GetMixFormat(&mix)) && format.read(mix) && format.channels >= 1 &&
            SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 400000, 0, mix, nullptr)) &&
            SUCCEEDED(client->SetEventHandle(event)) && SUCCEEDED(client->GetBufferSize(&buffer_frames)) &&
            SUCCEEDED(client->GetService(__uuidof(IAudioRenderClient), (void**)&render)) && SUCCEEDED(client->Start());
  if (!ok) host::log("voice: no output for the microphone test");
  std::vector<float> stereo;
  while (ok && g_monitor_run.load()) {
    WaitForSingleObject(event, 100);
    UINT32 padding = 0;
    if (FAILED(client->GetCurrentPadding(&padding))) break;
    const UINT32 want = buffer_frames - padding;
    if (!want) continue;
    BYTE* data = nullptr;
    if (FAILED(render->GetBuffer(want, &data))) break;
    stereo.assign((size_t)want * 2, 0.0f);
    voice::mix(stereo.data(), want, format.rate, 1.0);
    const size_t frame_bytes = (size_t)format.channels * format.bytes;
    std::memset(data, 0, (size_t)want * frame_bytes);
    for (UINT32 i = 0; i < want; ++i)
      for (uint16_t ch = 0; ch < format.channels && ch < 2; ++ch) {
        const float v = std::clamp(stereo[(size_t)i * 2 + (format.channels == 1 ? 0 : ch)] / 32768.0f, -1.0f, 1.0f);
        uint8_t* p = data + (size_t)i * frame_bytes + (size_t)ch * format.bytes;
        if (format.floating) std::memcpy(p, &v, 4);
        else if (format.bytes == 2) { const int16_t s = (int16_t)(v * 32767.0f); std::memcpy(p, &s, 2); }
        else if (format.bytes == 4) { const int32_t s = (int32_t)(v * 2147483000.0f); std::memcpy(p, &s, 4); }
        else { const int32_t s = (int32_t)(v * 8388607.0f); p[0] = (uint8_t)s; p[1] = (uint8_t)(s >> 8); p[2] = (uint8_t)(s >> 16); }
      }
    render->ReleaseBuffer(want, 0);
  }
  if (client) client->Stop();
  if (render) render->Release();
  if (client) client->Release();
  if (mix) CoTaskMemFree(mix);
  if (device) device->Release();
  if (event) CloseHandle(event);
}
}  // namespace

bool monitor_start() {
  g_monitor_run.store(true);
  if (!g_monitor_alive.exchange(true))
    std::thread([] {
      do {
        monitor_session();
        g_monitor_alive.store(false);
      } while (g_monitor_run.load() && !g_monitor_alive.exchange(true));   // asked again while it was closing
    }).detach();
  return true;
}
void monitor_stop() { g_monitor_run.store(false); }
}  // namespace host::voice::device
#endif

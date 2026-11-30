// Proximity voice, the listening side: each talker's packets through a jitter buffer and the Opus
// decoder, placed by the scene (voice_scene.h) and added to the game's output on the output thread.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "voice.h"
#include "voice_jitter.h"
#include <opus.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

namespace host::voice {
namespace {
constexpr int kStreams = kPlayers + 1;   // the four ports and "hear yourself"
constexpr float kPi = 3.14159265358979f;

std::mutex g_settings_mutex;
Settings g_settings;
std::atomic<bool> g_enabled{false}, g_monitor{false};
std::atomic<int> g_volume{100}, g_range{260}, g_placement{0};
std::atomic<bool> g_muted_all{false};
std::atomic<unsigned> g_mute_flips{0};

std::atomic<bool> g_in_match{false};
std::atomic<unsigned> g_present{0};
std::atomic<int> g_local{-1};
std::atomic<float> g_x[kPlayers], g_y[kPlayers];
std::atomic<bool> g_muted[kPlayers];
std::atomic<bool> g_talking[kStreams];
std::atomic<uint64_t> g_received{0};

struct Stream {
  // Packets: the network thread (or the capture thread, for the monitor) writes, the output thread reads.
  std::mutex mutex;
  Jitter jitter;
  std::atomic<bool> pending{false};
  // Everything below: output thread only.
  OpusDecoder* decoder = nullptr;
  std::vector<float> fifo;        // decoded mono at 48 kHz
  size_t read = 0;
  double position = 0;            // fractional read position past `read`
  bool active = false;
  float gain_left = 0, gain_right = 0;
  // 3D (beta)
  uint32_t rate = 0;
  float lp_distance = 0, lp_height = 0, lp_shadow = 0, itd = 0;
  std::vector<float> echo;
  size_t echo_at = 0;
  float history[64] = {};
  int history_at = 0;
};
Stream g_streams[kStreams];

float pole(float cutoff_hz, uint32_t rate) { return 1.0f - std::exp(-2.0f * kPi * cutoff_hz / (float)rate); }

// One more 20 ms frame into the stream's fifo. False: nothing to play.
bool decode_frame(Stream& s) {
  Jitter::Out out;
  Jitter::Pull kind = Jitter::Pull::Idle;
  {
    std::unique_lock<std::mutex> lock(s.mutex, std::try_to_lock);
    if (lock.owns_lock()) {
      kind = s.jitter.pull(out);
      if (kind == Jitter::Pull::Idle && s.jitter.queued() == 0) s.pending.store(false, std::memory_order_relaxed);
    } else if (s.active) {
      kind = Jitter::Pull::Conceal;   // a packet is landing this instant: bridge it, never wait on the output thread
    }
  }
  if (kind == Jitter::Pull::Idle) { s.active = false; return false; }
  if (!s.decoder) {
    int error = 0;
    s.decoder = opus_decoder_create(kSampleRate, 1, &error);
    if (!s.decoder) { s.active = false; return false; }
    s.fifo.reserve(kSampleRate);
  }
  if (out.restart) opus_decoder_ctl(s.decoder, OPUS_RESET_STATE);
  float pcm[kFrame];
  const int decoded = kind == Jitter::Pull::Frame ? opus_decode_float(s.decoder, out.data, (opus_int32)out.size, pcm, kFrame, 0)
                    : kind == Jitter::Pull::Fec   ? opus_decode_float(s.decoder, out.data, (opus_int32)out.size, pcm, kFrame, 1)
                                                  : opus_decode_float(s.decoder, nullptr, 0, pcm, kFrame, 0);
  // Anything but one 20 ms frame (a damaged packet, another frame length): silence for its slot.
  if (decoded != kFrame) std::fill(pcm, pcm + kFrame, 0.0f);
  if (s.read > 8192) { s.fifo.erase(s.fifo.begin(), s.fifo.begin() + (ptrdiff_t)s.read); s.read = 0; }
  s.fifo.insert(s.fifo.end(), pcm, pcm + kFrame);
  s.active = true;
  return true;
}

Placement placement_of(int index) {
  if (index == kMonitor) return {};
  if (g_muted[index].load(std::memory_order_relaxed)) return {0, 0, 0, 1};
  const int local = g_local.load(std::memory_order_relaxed);
  const unsigned present = g_present.load(std::memory_order_relaxed);
  if (!g_in_match.load(std::memory_order_relaxed) || local < 0 || local >= kPlayers || index == local ||
      !(present & (1u << local)) || !(present & (1u << index)))
    return {};   // menus, or no fighter to place: centred, full volume
  const float range = (float)std::clamp(g_range.load(std::memory_order_relaxed), 60, 1000);
  return place({g_x[local].load(std::memory_order_relaxed), g_y[local].load(std::memory_order_relaxed)},
               {g_x[index].load(std::memory_order_relaxed), g_y[index].load(std::memory_order_relaxed)}, range);
}

// Adds every playing voice to `acc` (stereo, full scale 1.0).
void mix_core(float* acc, size_t frames, uint32_t rate, double master) {
  if (!rate || !frames) return;
  const bool enabled = g_enabled.load(std::memory_order_relaxed), monitor = g_monitor.load(std::memory_order_relaxed);
  const bool three_d = g_placement.load(std::memory_order_relaxed) == 1;
  const double step = (double)kSampleRate / rate;
  const float glide = 1.0f - std::exp(-1.0f / (0.02f * rate));   // 20 ms
  for (int index = 0; index < kStreams; ++index) {
    Stream& s = g_streams[index];
    const bool is_monitor = index == kMonitor;
    if (!s.active && !s.pending.load(std::memory_order_relaxed)) { g_talking[index].store(false, std::memory_order_relaxed); continue; }
    const size_t need = (size_t)(s.position + frames * step) + 2;
    while (s.fifo.size() - s.read < need) if (!decode_frame(s)) break;
    const size_t available = s.fifo.size() - s.read;
    const bool heard = is_monitor ? monitor : enabled && !g_muted_all.load(std::memory_order_relaxed);
    g_talking[index].store(available > 1 && heard, std::memory_order_relaxed);
    if (available < 2) { s.gain_left = s.gain_right = 0; s.position = 0; continue; }
    const Placement p = placement_of(index);
    const float level = !heard ? 0.0f : is_monitor ? 1.0f
                      : p.volume * (float)master * (float)std::clamp(g_volume.load(std::memory_order_relaxed), 0, 200) / 100.0f;
    const Ears e = ears(p.pan);
    const float target_left = level * e.left, target_right = level * e.right;
    const bool shape = three_d && !is_monitor;
    float a_distance = 1, a_height = 1, a_shadow = 1, wet = 0, bright = 0, itd_target = 0;
    size_t echo_delay = 0;
    if (shape) {
      if (s.rate != rate || s.echo.empty()) {
        s.rate = rate;
        s.echo.assign((size_t)(rate * 0.085) + 1, 0.0f);
        s.echo_at = 0; s.lp_distance = s.lp_height = s.lp_shadow = 0; s.itd = 0;
        std::fill(std::begin(s.history), std::end(s.history), 0.0f);
      }
      echo_delay = s.echo.size();
      const float far = p.distance * std::sqrt(p.distance);
      a_distance = pole(16000.0f + (2500.0f - 16000.0f) * far, rate);       // far voices lose their top end
      a_height = pole(p.height < 0 ? 16000.0f + (4000.0f - 16000.0f) * -p.height : 16000.0f, rate);   // below: duller
      bright = p.height > 0 ? 0.35f * p.height : 0.0f;                       // above: a little more air
      const float side = std::fabs(p.pan) / kPanCap;
      a_shadow = pole(16000.0f + (3000.0f - 16000.0f) * side, rate);         // the far ear sits in the head's shadow
      itd_target = std::min(60.0f, side * 0.00065f * rate);                  // and hears it up to 0.65 ms later (history is 64)
      wet = 0.28f * p.distance;
    }
    const bool far_is_left = p.pan > 0;
    for (size_t i = 0; i < frames; ++i) {
      const size_t at = (size_t)s.position;
      float sample = 0;
      if (at + 1 < available) {
        const float t = (float)(s.position - (double)at);
        const float* f = s.fifo.data() + s.read + at;
        sample = f[0] + (f[1] - f[0]) * t;
      }
      s.position += step;
      float left = sample, right = sample;
      if (shape) {
        s.lp_distance += a_distance * (sample - s.lp_distance);
        float v = s.lp_distance;
        s.lp_height += a_height * (v - s.lp_height);
        v = s.lp_height + bright * (v - s.lp_height);
        const float echoed = s.echo[s.echo_at];
        s.echo[s.echo_at] = v + echoed * 0.25f;
        if (++s.echo_at >= echo_delay) s.echo_at = 0;
        v += echoed * wet;
        s.history[s.history_at] = v;
        s.itd += (itd_target - s.itd) * glide;
        const int whole = (int)s.itd;
        const float part = s.itd - (float)whole;
        const float d0 = s.history[(s.history_at - whole) & 63], d1 = s.history[(s.history_at - whole - 1) & 63];
        s.history_at = (s.history_at + 1) & 63;
        s.lp_shadow += a_shadow * ((d0 + (d1 - d0) * part) - s.lp_shadow);
        left = far_is_left ? s.lp_shadow : v;
        right = far_is_left ? v : s.lp_shadow;
      }
      s.gain_left += (target_left - s.gain_left) * glide;
      s.gain_right += (target_right - s.gain_right) * glide;
      acc[i * 2] += left * s.gain_left;
      acc[i * 2 + 1] += right * s.gain_right;
    }
    const size_t used = std::min((size_t)s.position, available);
    s.read += used;
    s.position -= (double)used;
    if (!s.active && s.fifo.size() - s.read < 2) { s.fifo.clear(); s.read = 0; s.position = 0; }
  }
}

std::vector<float>& scratch(size_t frames) {
  thread_local std::vector<float> acc;
  acc.assign(frames * 2, 0.0f);
  return acc;
}
// Nothing playing or waiting: the output skips the voice mix entirely. The talking marks are cleared here,
// since the mix that would clear them does not run (they stayed on from the end of a burst until the next one).
bool anything_to_mix() {
  for (const auto& s : g_streams) if (s.active || s.pending.load(std::memory_order_relaxed)) return true;
  for (auto& t : g_talking) t.store(false, std::memory_order_relaxed);
  return false;
}
}  // namespace

void configure(const Settings& in) {
  Settings s = in;
  s.mode = std::clamp(s.mode, 0, 1);
  s.gain = std::clamp(s.gain, 0, 400);
  s.threshold = std::clamp(s.threshold, 0, 100);
  s.volume = std::clamp(s.volume, 0, 200);
  s.range = std::clamp(s.range, 60, 1000);
  s.placement = std::clamp(s.placement, 0, 1);
  {
    std::lock_guard<std::mutex> lock(g_settings_mutex);
    g_settings = s;
  }
  g_enabled.store(s.enabled); g_volume.store(s.volume); g_range.store(s.range); g_placement.store(s.placement);
  g_muted_all.store(s.muted);
  detail::capture_wake();
}
Settings settings() {
  std::lock_guard<std::mutex> lock(g_settings_mutex);
  return g_settings;
}

bool load_setting(const std::string& key, const std::string& value) {
  if (key.compare(0, 6, "voice_") != 0) return false;
  Settings s = settings();
  const int n = std::atoi(value.c_str());
  if (key == "voice_enabled") s.enabled = n != 0;
  else if (key == "voice_mode") s.mode = n;
  else if (key == "voice_device") s.device = value;
  else if (key == "voice_gain") s.gain = n;
  else if (key == "voice_threshold") s.threshold = n;
  else if (key == "voice_volume") s.volume = n;
  else if (key == "voice_range") s.range = n;
  else if (key == "voice_placement") s.placement = n;
  else if (key == "voice_key") s.key = n;
  else if (key == "voice_dpad_down") s.dpad_down = n != 0;
  else if (key == "voice_muted") s.muted = n != 0;
  else if (key == "voice_mute_key") s.mute_key = n;
  else return true;   // a later build's key: ours, ignored
  configure(s);
  return true;
}
std::string saved_settings() {
  const Settings s = settings();
  return "\nvoice_enabled " + std::to_string(s.enabled ? 1 : 0) + "\nvoice_mode " + std::to_string(s.mode) +
         "\nvoice_device " + s.device + "\nvoice_gain " + std::to_string(s.gain) + "\nvoice_threshold " +
         std::to_string(s.threshold) + "\nvoice_volume " + std::to_string(s.volume) + "\nvoice_range " +
         std::to_string(s.range) + "\nvoice_placement " + std::to_string(s.placement) + "\nvoice_key " +
         std::to_string(s.key) + "\nvoice_dpad_down " + std::to_string(s.dpad_down ? 1 : 0) +
         "\nvoice_muted " + std::to_string(s.muted ? 1 : 0) + "\nvoice_mute_key " + std::to_string(s.mute_key);
}

void receive(int player, uint16_t sequence, uint8_t flags, const uint8_t* opus, size_t size) {
  if (player < 0 || player >= kStreams || !opus || size == 0 || size > wire::kMaxOpus) return;
  if (player == kMonitor ? !g_monitor.load() : !g_enabled.load()) return;
  if (player != kMonitor) g_received.fetch_add(1, std::memory_order_relaxed);
  Stream& s = g_streams[player];
  std::lock_guard<std::mutex> lock(s.mutex);
  s.jitter.push(sequence, flags, opus, size);
  s.pending.store(true, std::memory_order_relaxed);
}

void set_scene(bool in_match, const Vec2 positions[kPlayers], unsigned present, int local_player) {
  if (positions)
    for (int i = 0; i < kPlayers; ++i) {
      g_x[i].store(positions[i].x, std::memory_order_relaxed);
      g_y[i].store(positions[i].y, std::memory_order_relaxed);
    }
  g_present.store(positions ? present & 0xF : 0, std::memory_order_relaxed);
  g_local.store(local_player, std::memory_order_relaxed);
  g_in_match.store(in_match && positions, std::memory_order_relaxed);
}

namespace detail { uint64_t received_frames() { return g_received.load(std::memory_order_relaxed); } }

void toggle_mute() {
  Settings s = settings();
  s.muted = !s.muted;
  configure(s);
  g_mute_flips.fetch_add(1);
}
bool mute_changed_since(unsigned* seen) {
  const unsigned now = g_mute_flips.load();
  if (!seen || *seen == now) return false;
  *seen = now;
  return true;
}

void set_muted(int player, bool muted) { if (player >= 0 && player < kPlayers) g_muted[player].store(muted); }
bool muted(int player) { return player >= 0 && player < kPlayers && g_muted[player].load(); }
bool talking(int player) { return player >= 0 && player < kStreams && g_talking[player].load(std::memory_order_relaxed); }

void set_monitor(bool on) {
  if (g_monitor.exchange(on) == on) return;
  if (!on) {
    Stream& s = g_streams[kMonitor];
    std::lock_guard<std::mutex> lock(s.mutex);
    s.jitter.reset();
  }
  detail::capture_wake();
}
bool monitor() { return g_monitor.load(); }

void mix(float* out, size_t frames, uint32_t rate, double master) {
  if (!out || !anything_to_mix()) return;
  std::vector<float>& acc = scratch(frames);
  mix_core(acc.data(), frames, rate, master);
  for (size_t i = 0; i < frames * 2; ++i) out[i] += acc[i] * 32767.0f;
}
void mix(int16_t* out, size_t frames, uint32_t rate, double master) {
  if (!out || !anything_to_mix()) return;
  std::vector<float>& acc = scratch(frames);
  mix_core(acc.data(), frames, rate, master);
  for (size_t i = 0; i < frames * 2; ++i)
    out[i] = (int16_t)std::clamp((float)out[i] + acc[i] * 32767.0f, -32768.0f, 32767.0f);
}
}  // namespace host::voice

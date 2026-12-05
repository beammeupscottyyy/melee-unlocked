// Proximity voice, the listening side: each talker's packets through a jitter buffer and the Opus
// decoder, placed by the scene (voice_scene.h) and added to the game's output on the output thread.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "voice.h"
#include "voice_jitter.h"
#include <opus.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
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

std::atomic<bool> g_replay_play{false};   // a replay's saved voice is playing: heard with voice chat off too
std::atomic<int> g_replay_local{-1};      // whose ears the replay's voices are placed around: the recorder's own player

constexpr float kMenuLevel = 0.55f;   // voices off the stage: as loud as a player a little way off in a match
constexpr float kFarFloor = 0.12f;    // the quietest a player in the same match gets

std::atomic<unsigned> g_seen{0};   // fighters placed at least once this match

Placement placement_of(int index) {
  if (index == kMonitor) return {};
  if (g_muted[index].load(std::memory_order_relaxed)) return {0, 0, 0, 1};
  // A replay has no local player: its voices are placed around the recorder's own fighter, as they were heard
  // live (Bud 11-30: "the 3D thing seems to be gone from the replay").
  int local = g_local.load(std::memory_order_relaxed);
  if (local < 0 && g_replay_play.load(std::memory_order_relaxed)) local = g_replay_local.load(std::memory_order_relaxed);
  const unsigned seen = g_seen.load(std::memory_order_relaxed) | g_present.load(std::memory_order_relaxed);
  if (!g_in_match.load(std::memory_order_relaxed) || local < 0 || local >= kPlayers || index == local ||
      !(seen & (1u << local)) || !(seen & (1u << index))) {
    // Menus, or no fighter to place: centred, at a near player's level in a match, not full (owner 11-30: "audio
    // gets too loud after game ends for voice chat").
    Placement menu; menu.volume = kMenuLevel;
    return menu;
  }
  const float range = (float)std::clamp(g_range.load(std::memory_order_relaxed), 60, 1000);
  Placement p = place({g_x[local].load(std::memory_order_relaxed), g_y[local].load(std::memory_order_relaxed)},
                      {g_x[index].load(std::memory_order_relaxed), g_y[index].load(std::memory_order_relaxed)}, range);
  // Never silent in a match (owner 11-30: "my friend's audio cutting out sometimes"): past the hearing range a
  // voice stays quietly there instead of dropping out, so the proximity still reads without losing anyone.
  p.volume = std::max(p.volume, kFarFloor);
  return p;
}

// Adds every playing voice to `acc` (stereo, full scale 1.0).
void mix_core(float* acc, size_t frames, uint32_t rate, double master) {
  if (!rate || !frames) return;
  const bool enabled = g_enabled.load(std::memory_order_relaxed), monitor = g_monitor.load(std::memory_order_relaxed);
  const bool three_d = g_placement.load(std::memory_order_relaxed) == 1;
  const double step = (double)kSampleRate / rate;
  const float glide = 1.0f - std::exp(-1.0f / (0.02f * rate));   // 20 ms: a voice gets quieter at once
  const float rise = 1.0f - std::exp(-1.0f / (0.35f * rate));   // 0.35 s: it never jumps louder (owner 11-30)
  for (int index = 0; index < kStreams; ++index) {
    Stream& s = g_streams[index];
    const bool is_monitor = index == kMonitor;
    if (!s.active && !s.pending.load(std::memory_order_relaxed)) { g_talking[index].store(false, std::memory_order_relaxed); continue; }
    const size_t need = (size_t)(s.position + frames * step) + 2;
    while (s.fifo.size() - s.read < need) if (!decode_frame(s)) break;
    const size_t available = s.fifo.size() - s.read;
    const bool heard = is_monitor ? monitor : (enabled || g_replay_play.load(std::memory_order_relaxed)) && !g_muted_all.load(std::memory_order_relaxed);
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
      s.gain_left += (target_left - s.gain_left) * (target_left > s.gain_left ? rise : glide);
      s.gain_right += (target_right - s.gain_right) * (target_right > s.gain_right ? rise : glide);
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
  s.quality = std::clamp(s.quality, 16, 320);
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
  else if (key == "voice_record_replays") s.record_replays = n != 0;
  else if (key == "voice_quality") s.quality = n;
  else if (key == "voice_talk_icons") s.talk_icons = n != 0;
  else if (key == "voice_door_icons") s.door_icons = std::clamp(n, 0, 2);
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
         "\nvoice_muted " + std::to_string(s.muted ? 1 : 0) + "\nvoice_mute_key " + std::to_string(s.mute_key) +
         "\nvoice_record_replays " + std::to_string(s.record_replays ? 1 : 0) + "\nvoice_quality " + std::to_string(s.quality) +
         "\nvoice_talk_icons " + std::to_string(s.talk_icons ? 1 : 0) + "\nvoice_door_icons " + std::to_string(s.door_icons);
}

void receive(int player, uint16_t sequence, uint8_t flags, const uint8_t* opus, size_t size) {
  if (player < 0 || player >= kStreams || !opus || size == 0 || size > wire::kMaxOpus) return;
  if (player == kMonitor ? !g_monitor.load() : !(g_enabled.load() || g_replay_play.load())) return;
  if (player != kMonitor) g_received.fetch_add(1, std::memory_order_relaxed);
  Stream& s = g_streams[player];
  std::lock_guard<std::mutex> lock(s.mutex);
  s.jitter.push(sequence, flags, opus, size);
  s.pending.store(true, std::memory_order_relaxed);
}

void set_scene(bool in_match, const Vec2 positions[kPlayers], unsigned present, int local_player) {
  // A fighter that is gone for a moment (dead offstage, respawning) keeps its last real place (owner 11-30: the
  // voice jumped loud when they died offstage), and counts as seen for the rest of the match.
  if (positions)
    for (int i = 0; i < kPlayers; ++i) {
      if (!(present & (1u << i))) continue;
      g_x[i].store(positions[i].x, std::memory_order_relaxed);
      g_y[i].store(positions[i].y, std::memory_order_relaxed);
    }
  if (!(in_match && positions)) g_seen.store(0, std::memory_order_relaxed);
  else g_seen.fetch_or(present & 0xF, std::memory_order_relaxed);
  g_present.store(positions ? present & 0xF : 0, std::memory_order_relaxed);
  g_local.store(local_player, std::memory_order_relaxed);
  g_in_match.store(in_match && positions, std::memory_order_relaxed);
}

namespace { std::atomic<bool> g_big_frames{false}; }
void set_big_frames(bool on) { g_big_frames.store(on, std::memory_order_relaxed); }
bool big_frames() { return g_big_frames.load(std::memory_order_relaxed); }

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
std::atomic<bool> g_voice_on[kPlayers];
void set_voice_on(int player, bool on) { if (player >= 0 && player < kPlayers) g_voice_on[player].store(on, std::memory_order_relaxed); }
bool voice_on(int player) { return player >= 0 && player < kPlayers && g_voice_on[player].load(std::memory_order_relaxed); }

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

// ---- voice in replays (voice.h)
namespace host::voice::replay {
namespace {
// <replay>.voice: "MUVOICE1", then one record per voice frame: s32 replay frame, u8 player, u16 sequence, u8 flags,
// u16 size, the Opus bytes (little endian).
std::mutex g_rec_mutex;
bool g_rec_on = false;
std::string g_rec_path;                 // the replay's own file is known from the start (exi_slippi); else empty
std::vector<uint8_t> g_rec_data;        // "MUVOICE1" and the records, kept until the replay is saved
std::atomic<int32_t> g_rec_frame{0};
constexpr size_t kRecCap = 64u << 20;   // 64 MB (about 3 hours of talk): past it, the rest is not kept

struct Saved { int32_t frame; uint8_t player; uint16_t sequence; uint8_t flags; std::vector<uint8_t> opus; };
std::mutex g_play_mutex;
std::vector<Saved> g_play;
size_t g_play_at = 0;
int32_t g_play_last = INT32_MIN;

std::string voice_path(const std::string& slp) {
  const size_t dot = slp.find_last_of('.');
  return (dot == std::string::npos ? slp : slp.substr(0, dot)) + ".voice";
}
FILE* open_utf8(const std::string& path, bool write) {
#ifdef _WIN32
  return _wfopen(std::filesystem::u8path(path).wstring().c_str(), write ? L"wb" : L"rb");
#else
  return std::fopen(path.c_str(), write ? "wb" : "rb");
#endif
}
}  // namespace

void record_begin(const std::string& slp_path) {
  std::lock_guard<std::mutex> lock(g_rec_mutex);
  g_rec_data.clear(); g_rec_frame.store(0);
  g_rec_on = settings().record_replays;
  g_rec_path = g_rec_on ? slp_path : std::string();
}
void record_frame(int32_t frame) { g_rec_frame.store(frame, std::memory_order_relaxed); }
constexpr uint8_t kOwnVoice = 0x80;   // in the .voice file only: this frame was the recorder's own voice
void record(int player, uint16_t sequence, uint8_t flags, const uint8_t* opus, size_t size, bool own) {
  if (!opus || !size || size > 0xFFFF || player < 0 || player >= kPlayers) return;
  std::lock_guard<std::mutex> lock(g_rec_mutex);
  if (!g_rec_on || g_rec_data.size() + size + 10 > kRecCap) return;
  if (g_rec_data.empty()) g_rec_data.insert(g_rec_data.end(), {'M', 'U', 'V', 'O', 'I', 'C', 'E', '1'});
  uint8_t head[10];
  const int32_t f = g_rec_frame.load(std::memory_order_relaxed);
  const uint16_t n = (uint16_t)size;
  std::memcpy(head, &f, 4); head[4] = (uint8_t)player; std::memcpy(head + 5, &sequence, 2); head[7] = (uint8_t)(flags | (own ? kOwnVoice : 0));
  std::memcpy(head + 8, &n, 2);
  g_rec_data.insert(g_rec_data.end(), head, head + 10);
  g_rec_data.insert(g_rec_data.end(), opus, opus + size);
}
std::vector<uint8_t> record_take() {
  std::lock_guard<std::mutex> lock(g_rec_mutex);
  std::vector<uint8_t> out;
  out.swap(g_rec_data);
  g_rec_on = false; g_rec_path.clear();
  return out;
}
void save(const std::string& slp_path, const std::vector<uint8_t>& data) {
  if (data.empty() || slp_path.empty()) return;   // nobody talked, or recording was off
  const std::string path = voice_path(slp_path);
  if (FILE* f = open_utf8(path, true)) {
    const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    std::fclose(f);
    (void)ok;
  }
}
void record_end(bool keep) {
  std::string path;
  { std::lock_guard<std::mutex> lock(g_rec_mutex); path = g_rec_path; }
  const std::vector<uint8_t> data = record_take();
  if (keep) save(path, data);
}

void play_begin(const std::string& slp_path) {
  std::vector<Saved> loaded;
  if (FILE* f = slp_path.empty() ? nullptr : open_utf8(voice_path(slp_path), false)) {
    char magic[8] = {};
    if (std::fread(magic, 1, 8, f) == 8 && std::memcmp(magic, "MUVOICE1", 8) == 0) {
      uint8_t head[10];
      while (std::fread(head, 1, 10, f) == 10) {
        Saved v{};
        uint16_t n = 0;
        std::memcpy(&v.frame, head, 4); v.player = head[4]; std::memcpy(&v.sequence, head + 5, 2); v.flags = head[7];
        std::memcpy(&n, head + 8, 2);
        v.opus.resize(n);
        if (n == 0 || std::fread(v.opus.data(), 1, n, f) != n) break;
        loaded.push_back(std::move(v));
      }
    }
    std::fclose(f);
  }
  std::lock_guard<std::mutex> lock(g_play_mutex);
  int own = -1;
  for (auto& v : loaded) { if (v.flags & kOwnVoice) own = v.player; v.flags &= (uint8_t)~kOwnVoice; }
  g_play = std::move(loaded); g_play_at = 0; g_play_last = INT32_MIN;
  g_replay_local.store(own);
  g_replay_play.store(!g_play.empty());
}
void play_frame(int32_t frame) {
  std::lock_guard<std::mutex> lock(g_play_mutex);
  if (g_play.empty()) return;
  if (frame < g_play_last) {   // a jump back: on from that frame again
    g_play_at = 0;
    while (g_play_at < g_play.size() && g_play[g_play_at].frame < frame) ++g_play_at;
  }
  g_play_last = frame;
  for (; g_play_at < g_play.size() && g_play[g_play_at].frame <= frame; ++g_play_at) {
    const Saved& v = g_play[g_play_at];
    if (frame - v.frame <= 2) receive(v.player, v.sequence, v.flags, v.opus.data(), v.opus.size());   // a jump forward skips them
  }
}
void play_end() {
  std::lock_guard<std::mutex> lock(g_play_mutex);
  g_play.clear(); g_play_at = 0; g_play_last = INT32_MIN;
  g_replay_play.store(false);
  g_replay_local.store(-1);
}
bool playing() { return g_replay_play.load(); }
}  // namespace host::voice::replay

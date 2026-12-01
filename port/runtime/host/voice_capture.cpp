// Proximity voice, the talking side: the microphone through gain, the signal meter and the gate
// (push to talk or open mic), then Opus, then the session's sink (the match connection).
//
// One worker thread, started the first time it is needed. The microphone is open only while voice chat
// is on in a session, while the settings panel draws its meter, or while "hear yourself" is on.
//
// Tests (never a real device, never a sound): MELEE_TEST_VOICE_TONE=<Hz> is the microphone, a steady
// sine at -12 dB; MELEE_TEST_VOICE_TALK=1 holds push to talk.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "voice.h"
#include "voice_device.h"
#include "voice_wire.h"
#include "audio.h"
#include "host.h"
#include "test_env.h"
#include <opus.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>

namespace host::voice {
namespace {
constexpr int kHoldOpenMic = 13;      // frames the gate stays open after the signal drops (260 ms)
constexpr int kHoldPushToTalk = 8;    // frames after the button is released (160 ms): word ends are not cut
constexpr int kOldPeerKbps = 96;   // what a version 1 frame holds (255 bytes per 20 ms is 102 kbps)

uint64_t now_ms() {
  return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Never destroyed: the worker may still be running while the process exits.
struct State {
  std::mutex wake_mutex;
  std::condition_variable wake;
  std::once_flag started;
  std::atomic<uint64_t> meter_until{0};
  std::atomic<bool> session{false}, pad_talk{false}, sending{false}, open{false};
  std::atomic<float> level{0};
  std::atomic<int> local_player{-1};
  std::atomic<uint64_t> sent{0}, received_at_begin{0};
  std::mutex sink_mutex;
  Sink sink;
  const void* owner = nullptr;
  std::mutex error_mutex;
  std::string error;
};
State& state() { static State* s = new State; return *s; }

void set_error(const std::string& text) {
  State& st = state();
  std::lock_guard<std::mutex> lock(st.error_mutex);
  st.error = text;
}
bool wanted() {
  State& st = state();
  if (monitor() || now_ms() < st.meter_until.load(std::memory_order_relaxed)) return true;
  return st.session.load(std::memory_order_relaxed) && settings().enabled;
}

struct Talker {
  OpusEncoder* encoder = nullptr;
  int kbps = 0;                  // the bitrate the encoder was last given
  uint16_t sequence = 0, monitor_sequence = 0;
  int hold = 0, monitor_hold = 0;
  float meter = 0;
};

// One 20 ms frame from the microphone.
void process(Talker& t, float* frame, const Settings& cfg, bool test_talk) {
  State& st = state();
  const float gain = (float)cfg.gain / 100.0f;
  double energy = 0;
  for (int i = 0; i < kFrame; ++i) {
    frame[i] = std::clamp(frame[i] * gain, -1.0f, 1.0f);
    energy += (double)frame[i] * frame[i];
  }
  // The meter: RMS in dB over -60..0, quick up and slow down, so a threshold can be read off it.
  const double rms = std::sqrt(energy / kFrame);
  const float point = (float)std::clamp((20.0 * std::log10(rms + 1e-9) + 60.0) / 60.0, 0.0, 1.0);
  t.meter = std::max(point, t.meter * 0.86f);
  st.level.store(t.meter, std::memory_order_relaxed);

  const bool over = point * 100.0f >= (float)cfg.threshold;
  const bool pressed = test_talk || (cfg.dpad_down && st.pad_talk.load(std::memory_order_relaxed)) ||
                       (cfg.key && device::key_down(cfg.key));
  // What goes to the other players.
  if (cfg.mode == 1 ? over : pressed) t.hold = cfg.mode == 1 ? kHoldOpenMic : kHoldPushToTalk;
  const bool live = cfg.enabled && !cfg.muted && st.session.load(std::memory_order_relaxed);
  const bool send = live && t.hold > 0;
  // "Hear yourself": open mic through its gate, so the threshold can be set by ear; push to talk all the time
  // (no button to hold in the launcher's window).
  if (cfg.mode == 1 ? over : true) t.monitor_hold = kHoldOpenMic;
  const bool to_monitor = monitor() && t.monitor_hold > 0;
  if (t.hold > 0) --t.hold;
  if (t.monitor_hold > 0) --t.monitor_hold;
  st.sending.store(send, std::memory_order_relaxed);
  if (!send && !to_monitor) return;
  const int kbps = big_frames() ? cfg.quality : std::min(cfg.quality, kOldPeerKbps);
  if (!t.encoder) {
    int error = 0;
    t.encoder = opus_encoder_create(kSampleRate, 1, OPUS_APPLICATION_AUDIO, &error);
    if (!t.encoder) return;
    opus_encoder_ctl(t.encoder, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
    opus_encoder_ctl(t.encoder, OPUS_SET_COMPLEXITY(10));
    t.kbps = 0;
    opus_encoder_ctl(t.encoder, OPUS_SET_INBAND_FEC(1));
    opus_encoder_ctl(t.encoder, OPUS_SET_PACKET_LOSS_PERC(10));
    opus_encoder_ctl(t.encoder, OPUS_SET_DTX(0));
  }
  if (t.kbps != kbps) { t.kbps = kbps; opus_encoder_ctl(t.encoder, OPUS_SET_BITRATE(kbps * 1000)); opus_encoder_ctl(t.encoder, OPUS_SET_VBR(0)); }
  uint8_t packet[wire::kMaxOpus];
  const opus_int32 room = big_frames() ? (opus_int32)wire::kMaxOpus : (opus_int32)wire::kMaxOpusV1;
  const int size = opus_encode_float(t.encoder, frame, kFrame, packet, room);
  if (size <= 0) return;
  if (send) {
    std::lock_guard<std::mutex> lock(st.sink_mutex);   // session_end waits for this call (voice.h)
    if (st.sink) { st.sink(t.sequence++, t.hold == 0 ? wire::kFlagEnd : 0, packet, (size_t)size); st.sent.fetch_add(1); }
  }
  if (to_monitor) receive(kMonitor, t.monitor_sequence++, t.monitor_hold == 0 ? wire::kFlagEnd : 0, packet, (size_t)size);
}

void worker() {
  State& st = state();
  const char* tone_text = host::test_env::getenv("MELEE_TEST_VOICE_TONE");
  const double tone_hz = tone_text ? std::atof(tone_text) : 0.0;
  const bool test_talk = host::test_env::getenv("MELEE_TEST_VOICE_TALK") != nullptr;
  bool own_output = false;
  for (;;) {
    {
      std::unique_lock<std::mutex> lock(st.wake_mutex);
      st.wake.wait_for(lock, std::chrono::milliseconds(250), [] { return wanted(); });
    }
    const bool needs_output = detail::monitor_needs_own_output();
    if (needs_output != own_output) {
      if (needs_output) own_output = device::monitor_start(); else { device::monitor_stop(); own_output = false; }
    }
    if (!wanted()) continue;
    const std::string device_id = settings().device;
    if (tone_hz <= 0) {
      std::string error;
      if (!device::capture_open(device_id, &error)) {
        set_error(error.empty() ? "The microphone could not be opened." : error);
        std::unique_lock<std::mutex> lock(st.wake_mutex);
        st.wake.wait_for(lock, std::chrono::milliseconds(1000));
        continue;
      }
    }
    set_error("");
    st.open.store(true);
    host::log("voice: microphone open%s", tone_hz > 0 ? " (test tone)" : "");
    Talker talker;
    float frame[kFrame];
    int filled = 0;
    bool mute_key_was = false;
    double phase = 0;
    auto next_tick = std::chrono::steady_clock::now();
    for (;;) {
      const Settings cfg = settings();
      if (!wanted() || cfg.device != device_id) break;
      if (detail::monitor_needs_own_output() != own_output) break;   // the outer loop starts or stops it
      if (tone_hz > 0) {
        next_tick += std::chrono::milliseconds(20);
        std::this_thread::sleep_until(next_tick);
        for (int i = 0; i < kFrame; ++i) {
          frame[i] = (float)(0.25 * std::sin(phase));
          phase += 6.283185307179586 * tone_hz / kSampleRate;
        }
        filled = kFrame;
      } else {
        const int got = device::capture_read(frame + filled, kFrame - filled, 100);
        if (got < 0) { set_error("The microphone was disconnected."); break; }
        filled += got;
      }
      if (filled < kFrame) continue;
      filled = 0;
      // The easy mute's key, read every 20 ms while the microphone runs (it always does in a voice session).
      const bool mute_key = cfg.mute_key && device::key_down(cfg.mute_key);
      if (mute_key && !mute_key_was) { toggle_mute(); host::log("voice: %s by its key", settings().muted ? "muted" : "unmuted"); }
      mute_key_was = mute_key;
      process(talker, frame, settings(), test_talk);
    }
    if (talker.encoder) opus_encoder_destroy(talker.encoder);
    if (tone_hz <= 0) device::capture_close();
    st.open.store(false);
    st.sending.store(false);
    st.level.store(0);
    host::log("voice: microphone closed");
  }
}
}  // namespace

namespace detail {
void capture_wake() {
  State& st = state();
  if (!wanted() && !st.open.load()) return;   // nothing to start, nothing to stop
  std::call_once(st.started, [] { std::thread(worker).detach(); });
  st.wake.notify_all();
}
bool monitor_needs_own_output() { return monitor() && !host::audio_running(); }
}  // namespace detail

void session_begin(const void* owner, int local_player, Sink sink) {
  State& st = state();
  {
    std::lock_guard<std::mutex> lock(st.sink_mutex);
    st.sink = std::move(sink);
    st.owner = owner;
  }
  st.sent.store(0);
  st.received_at_begin.store(detail::received_frames());
  host::log("voice: session on (port %d)", local_player + 1);
  st.local_player.store(local_player);
  st.session.store(true);
  detail::capture_wake();
}
void session_end(const void* owner) {
  State& st = state();
  std::lock_guard<std::mutex> lock(st.sink_mutex);
  if (!owner || st.owner != owner) return;
  st.session.store(false);
  st.pad_talk.store(false);
  st.sink = nullptr;
  st.owner = nullptr;
  host::log("voice: session off (%llu frames sent, %llu received)", (unsigned long long)st.sent.load(),
            (unsigned long long)(detail::received_frames() - st.received_at_begin.load()));
}
bool session_active() { return state().session.load(std::memory_order_relaxed); }
void set_push_to_talk(bool held) { state().pad_talk.store(held, std::memory_order_relaxed); }
bool sending() { return state().sending.load(std::memory_order_relaxed); }
int local_player() { return state().session.load(std::memory_order_relaxed) ? state().local_player.load(std::memory_order_relaxed) : -1; }
float mic_level() { return state().level.load(std::memory_order_relaxed); }
void meter_keepalive() {
  state().meter_until.store(now_ms() + 1500, std::memory_order_relaxed);
  detail::capture_wake();
}
bool microphone_open() { return state().open.load(std::memory_order_relaxed); }
std::string microphone_error() {
  State& st = state();
  std::lock_guard<std::mutex> lock(st.error_mutex);
  return st.error;
}
std::vector<Device> list_microphones() { return device::capture_list(); }
}  // namespace host::voice

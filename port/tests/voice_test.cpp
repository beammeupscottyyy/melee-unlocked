// Voice chat without a device: placement against YouGame's proximity formula, the message's bytes, the
// jitter buffer, and a tone through Opus and the mixer (loudness and side follow the fighters).
// SPDX-License-Identifier: GPL-2.0-or-later
#include "voice.h"
#include "voice_jitter.h"
#include "voice_scene.h"
#include "voice_wire.h"
#include <opus.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

// voice_mix.cpp's neighbours, which the test leaves out (no microphone here).
namespace host {
void log(const char*, ...) {}
bool audio_running() { return true; }
}  // namespace host
namespace host::voice::detail {
void capture_wake() {}
bool monitor_needs_own_output() { return false; }
}  // namespace host::voice::detail

static int g_failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++g_failures; } } while (0)
static bool near_eq(double a, double b, double tolerance = 1e-4) { return std::fabs(a - b) <= tolerance; }

using namespace host::voice;

// YouGame's voiceProximity (sdk.js), written out again from its documentation.
static double yougame_volume(double d, double range, double near_distance) {
  const double v = d <= near_distance ? 1 : d >= range || range <= near_distance ? 0 : 1 - (d - near_distance) / (range - near_distance);
  return v * v;
}

static void test_scene() {
  const float range = 260, near_distance = range * kNearShare;   // full volume only up close (kNearShare, owner 11-30)
  for (float d : {0.f, 30.f, 65.f, 80.f, 130.f, 162.5f, 200.f, 259.f, 260.f, 400.f}) {
    const Placement p = place({0, 0}, {d, 0}, range);
    CHECK(near_eq(p.volume, yougame_volume(d, range, near_distance)));
  }
  CHECK(place({0, 0}, {0, 0}, range).volume == 1.0f);
  CHECK(place({0, 0}, {500, 0}, range).volume == 0.0f);
  CHECK(place({10, 0}, {-100, 0}, range).pan < 0);         // to my left
  CHECK(place({10, 0}, {100, 0}, range).pan > 0);          // to my right
  CHECK(near_eq(place({0, 0}, {2000, 0}, range).pan, kPanCap));
  CHECK(place({0, 0}, {0, 100}, range).height > 0);
  CHECK(place({0, 0}, {0, 100}, range).pan == 0.0f);
  CHECK(place({0, 0}, {NAN, 0}, range).volume == 0.0f);   // a damaged read: silent, never loud
  const Ears centre = ears(0), left = ears(-1);
  CHECK(near_eq(centre.left, 1.0, 1e-3) && near_eq(centre.right, 1.0, 1e-3));
  CHECK(left.right < 1e-3 && near_eq(left.left, 1.41421356, 1e-3));
}

static void test_wire() {
  uint8_t opus[40] = {1, 2, 3}, buffer[wire::kHeader + wire::kMaxOpus + 8];
  const size_t n = wire::encode(buffer, sizeof buffer, 2, 0xBEEF, wire::kFlagEnd, opus, sizeof opus);
  CHECK(n == wire::kHeader + sizeof opus);
  wire::Frame f;
  CHECK(wire::decode(buffer, n, f) && f.player == 2 && f.sequence == 0xBEEF && f.flags == wire::kFlagEnd && f.size == sizeof opus);
  CHECK(!wire::decode(buffer, wire::kHeader, f));             // no audio
  CHECK(!wire::decode(buffer, n - sizeof opus + wire::kMaxOpus + 1, f));
  buffer[4] = 4; CHECK(!wire::decode(buffer, n, f)); buffer[4] = 2;
  buffer[7] = 2; CHECK(!wire::decode(buffer, n, f)); buffer[7] = 0;
  buffer[3] = 3; CHECK(!wire::decode(buffer, n, f)); buffer[3] = 1;
  buffer[0] = 'X'; CHECK(!wire::decode(buffer, n, f));
  CHECK(wire::encode(buffer, sizeof buffer, 4, 0, 0, opus, 10) == 0);
  CHECK(wire::encode(buffer, sizeof buffer, 0, 0, 0, opus, 0) == 0);
  CHECK(wire::encode(buffer, sizeof buffer, 0, 0, 0, opus, wire::kMaxOpus + 1) == 0);
  CHECK(wire::encode(buffer, 10, 0, 0, 0, opus, 10) == 0);
  // Version 1 (what 1.0.48 takes) stays at 255 bytes and has no hello; version 2 carries 320 kbps frames (800 bytes).
  static uint8_t big[800], wide[wire::kHeader + 800];
  CHECK(wire::encode(wide, sizeof wide, 1, 7, 0, big, sizeof big) == 0);
  CHECK(wire::encode(buffer, sizeof buffer, 1, 7, wire::kFlagHello, opus, 1) == 0);
  const size_t m = wire::encode(wide, sizeof wide, 1, 7, 0, big, sizeof big, true);
  CHECK(m == sizeof wide && wire::decode(wide, m, f) && f.version == wire::kVersionBig && f.size == sizeof big);
  wide[3] = wire::kVersion; CHECK(!wire::decode(wide, m, f));   // a version 1 frame that big is refused
  const size_t h = wire::encode(buffer, sizeof buffer, 3, 0, wire::kFlagHello, opus, 1, true);
  CHECK(h && wire::decode(buffer, h, f) && (f.flags & wire::kFlagHello) && f.version == wire::kVersionBig);
  buffer[3] = wire::kVersion; CHECK(!wire::decode(buffer, h, f));   // the hello only in version 2
}

static void test_jitter() {
  Jitter j;
  Jitter::Out out;
  const uint8_t byte = 7;
  CHECK(j.pull(out) == Jitter::Pull::Idle);
  j.push(100, 0, &byte, 1);
  CHECK(j.pull(out) == Jitter::Pull::Idle);                  // waits for a little depth first
  j.push(102, 0, &byte, 1);                                  // arrives before 101
  j.push(101, 0, &byte, 1);
  CHECK(j.pull(out) == Jitter::Pull::Frame && out.restart);
  CHECK(j.pull(out) == Jitter::Pull::Frame && !out.restart);
  CHECK(j.pull(out) == Jitter::Pull::Frame);
  // 103 lost, 104 here: rebuilt from 104's copy, then 104 itself.
  j.push(104, 0, &byte, 1);
  CHECK(j.pull(out) == Jitter::Pull::Fec);
  CHECK(j.pull(out) == Jitter::Pull::Frame);
  // Dry: a few concealed frames, then idle.
  int concealed = 0;
  while (j.pull(out) == Jitter::Pull::Conceal) ++concealed;
  CHECK(concealed == Jitter::kConcealMax);
  CHECK(!j.playing());
  // A late packet whose turn passed is dropped, not played out of order.
  j.reset();
  for (uint16_t s = 0; s < 3; ++s) j.push(s, 0, &byte, 1);
  for (int i = 0; i < 3; ++i) j.pull(out);
  j.push(1, 0, &byte, 1);
  CHECK(j.queued() == 0);
  // A burst's last frame plays at once even when it is a single frame.
  j.reset();
  j.push(500, wire::kFlagEnd, &byte, 1);
  CHECK(j.pull(out) == Jitter::Pull::Frame && !j.playing());
  // A flood far ahead of real time is cut back to the start depth.
  j.reset();
  for (uint16_t s = 0; s < 20; ++s) j.push(s, 0, &byte, 1);
  CHECK(j.pull(out) == Jitter::Pull::Frame && j.queued() <= Jitter::kStart);
  // Sequence numbers wrap.
  j.reset();
  for (uint16_t s = 65534; s != 2; ++s) j.push(s, 0, &byte, 1);
  int played = 0;
  while (j.pull(out) == Jitter::Pull::Frame) ++played;
  CHECK(played == 4);
}

// Encode a 440 Hz tone, hand it to player `talker`, and measure what the mixer adds per ear.
struct Ear { double left = 0, right = 0; };
static Ear play_tone(int talker, Vec2 me, Vec2 them, bool in_match, bool talking = true, int frames_out = 25) {
  int error = 0;
  OpusEncoder* enc = opus_encoder_create(kSampleRate, 1, OPUS_APPLICATION_VOIP, &error);
  opus_encoder_ctl(enc, OPUS_SET_BITRATE(24000));
  Vec2 positions[kPlayers] = {};
  positions[0] = me; positions[talker] = them;
  set_scene(in_match, positions, 0x1u | (1u << talker), 0);
  static uint16_t sequence = 0;
  float pcm[kFrame];
  double phase = 0;
  Ear e;
  std::vector<float> out(kFrame * 2);
  for (int f = 0; f < frames_out; ++f) {
    if (talking) {
      for (float& s : pcm) { s = 0.25f * (float)std::sin(phase); phase += 2 * 3.14159265358979 * 440 / kSampleRate; }
      uint8_t packet[wire::kMaxOpus];
      const int n = opus_encode_float(enc, pcm, kFrame, packet, sizeof packet);
      receive(talker, sequence++, f == frames_out - 1 ? wire::kFlagEnd : 0, packet, (size_t)n);
    }
    std::fill(out.begin(), out.end(), 0.0f);
    mix(out.data(), kFrame, kSampleRate, 1.0);
    if (f >= 10)
      for (int i = 0; i < kFrame; ++i) { e.left += (double)out[i * 2] * out[i * 2]; e.right += (double)out[i * 2 + 1] * out[i * 2 + 1]; }
  }
  // Drain what is still queued so the next case starts clean.
  for (int f = 0; f < 10; ++f) { std::fill(out.begin(), out.end(), 0.0f); mix(out.data(), kFrame, kSampleRate, 1.0); }
  opus_encoder_destroy(enc);
  e.left = std::sqrt(e.left); e.right = std::sqrt(e.right);
  return e;
}

static void test_mix() {
  Settings s;
  s.enabled = true;
  configure(s);
  const Ear close = play_tone(1, {0, 0}, {20, 0}, true);
  const Ear middle = play_tone(1, {0, 0}, {160, 0}, true);
  const Ear far_away = play_tone(1, {0, 0}, {300, 0}, true);
  const Ear left = play_tone(1, {0, 0}, {-120, 0}, true);
  const Ear menus = play_tone(1, {0, 0}, {300, 0}, false);
  std::printf("close %.0f/%.0f middle %.0f/%.0f far %.0f/%.0f left %.0f/%.0f menus %.0f/%.0f\n", close.left, close.right,
              middle.left, middle.right, far_away.left, far_away.right, left.left, left.right, menus.left, menus.right);
  CHECK(close.left > 1000 && close.right > 1000);            // heard
  CHECK(middle.left + middle.right < (close.left + close.right) * 0.5);
  // Past the range: quietly audible (kFarFloor, owner 11-30: nobody drops out mid-sentence), quieter than the middle.
  CHECK(far_away.left + far_away.right > 0 && far_away.left + far_away.right < middle.left + middle.right);
  CHECK(left.left > left.right * 1.5);                       // on my left: louder in the left ear
  CHECK(menus.left > 1000 && std::fabs(menus.left - menus.right) < menus.left * 0.05);   // menus: centred, full
  set_muted(1, true);
  const Ear muted_voice = play_tone(1, {0, 0}, {20, 0}, true);
  CHECK(muted_voice.left + muted_voice.right < 1.0);
  set_muted(1, false);
  s.enabled = false;
  configure(s);
  const Ear off = play_tone(1, {0, 0}, {20, 0}, true);
  CHECK(off.left + off.right < 1.0);                         // voice chat off: nothing queued, nothing heard
  s.enabled = true; s.placement = 1;
  configure(s);
  const Ear three_d = play_tone(1, {0, 0}, {-120, 0}, true);
  std::printf("3d left %.0f/%.0f\n", three_d.left, three_d.right);
  CHECK(three_d.left > three_d.right && three_d.left > 500);
}

// A one-second burst then silence, as push to talk sends it, with the output pulled in 10 ms callbacks
// while the packets arrive in real time: the voice plays about as long as it was sent, then stops being
// "talking". (Overnight pair run: player 2 showed player 1 talking for 238 of every 240 frames.)
static void test_burst_ends() {
  Settings s;
  s.enabled = true;
  configure(s);
  Vec2 positions[kPlayers] = {};
  set_scene(false, positions, 0, 0);
  int error = 0;
  OpusEncoder* enc = opus_encoder_create(kSampleRate, 1, OPUS_APPLICATION_VOIP, &error);
  float pcm[kFrame];
  double phase = 0;
  std::vector<float> out(480 * 2);
  int talking_callbacks = 0, total = 0;
  static uint16_t sequence = 1000;
  for (int cb = 0; cb < 400; ++cb) {   // 4 s of 10 ms callbacks
    if (cb % 2 == 0 && cb / 2 < 50) {   // 50 frames = 1 s, one every 20 ms
      for (float& v : pcm) { v = 0.25f * (float)std::sin(phase); phase += 2 * 3.14159265358979 * 440 / kSampleRate; }
      uint8_t packet[wire::kMaxOpus];
      const int n = opus_encode_float(enc, pcm, kFrame, packet, sizeof packet);
      receive(2, sequence++, cb / 2 == 49 ? wire::kFlagEnd : 0, packet, (size_t)n);
    }
    std::fill(out.begin(), out.end(), 0.0f);
    mix(out.data(), 480, kSampleRate, 1.0);
    ++total;
    if (talking(2)) ++talking_callbacks;
  }
  opus_encoder_destroy(enc);
  std::printf("burst: talking in %d of %d callbacks (sent for 100)\n", talking_callbacks, total);
  CHECK(talking_callbacks >= 90 && talking_callbacks <= 130);
}

int main() {
  test_scene();
  test_wire();
  test_jitter();
  test_mix();
  test_burst_ends();
  if (g_failures) { std::printf("voice: %d failures\n", g_failures); return 1; }
  std::printf("voice: all passed\n");
  return 0;
}

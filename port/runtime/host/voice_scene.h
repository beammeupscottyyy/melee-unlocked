// Proximity voice: where a player's voice sits and how loud it is, from fighter positions alone.
// No I/O and no state: shared by the mixer and the tests.
//
// The curve is the one YouGame's own proximity chat uses (YouGame.voice.proximity): full volume within
// `near`, then a squared fade to silence at `range`, so the far half of the fade is a murmur and not
// half as loud. The pan is the horizontal offset over the range.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <cmath>

namespace host::voice {
struct Vec2 { float x = 0, y = 0; };
// volume 0..1; pan -1 (left) .. 1 (right); height -1 (below the listener) .. 1 (above); distance 0..1 of
// the range (1 = at the edge or past it). Height and distance only shape the 3D option's tone.
struct Placement { float volume = 1, pan = 0, height = 0, distance = 0; };

constexpr float kDefaultRange = 260.0f;   // stage units: opposite blast zones of a legal stage are silent
constexpr float kNearShare = 0.15f;       // full volume only up close (owner 11-30: near and far sounded alike); was range / 4
constexpr float kPanCap = 0.8f;           // a voice never sits in one ear only

inline float clamp_unit(float v) { return v < -1 ? -1 : v > 1 ? 1 : v; }

inline Placement place(Vec2 me, Vec2 other, float range, float near_distance) {
  Placement p;
  if (!(range > 0)) range = kDefaultRange;
  near_distance = std::clamp(near_distance, 0.0f, range);
  const float dx = other.x - me.x, dy = other.y - me.y;
  const float d = std::sqrt(dx * dx + dy * dy);
  if (!std::isfinite(d)) return {0, 0, 0, 1};
  const float v = d <= near_distance ? 1.0f : (d >= range || range <= near_distance) ? 0.0f
                : 1.0f - (d - near_distance) / (range - near_distance);
  p.volume = v * v;
  p.pan = clamp_unit(dx / range) * kPanCap;
  p.height = clamp_unit(dy / range);
  p.distance = std::min(1.0f, d / range);
  return p;
}
inline Placement place(Vec2 me, Vec2 other, float range) { return place(me, other, range, range * kNearShare); }

// Constant power: the centre plays at 1 in both ears, a full pan at sqrt(2) in one and 0 in the other.
struct Ears { float left = 1, right = 1; };
inline Ears ears(float pan) {
  const float a = (clamp_unit(pan) + 1.0f) * 0.78539816339744831f;   // 0 .. pi/2
  return {std::cos(a) * 1.41421356f, std::sin(a) * 1.41421356f};
}
}  // namespace host::voice

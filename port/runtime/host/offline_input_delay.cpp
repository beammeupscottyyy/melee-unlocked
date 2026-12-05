// Input delay changes the sampled controls, never the simulation clock.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "offline_input_delay.h"
#include "../gx/render_options.h"
#include "netplay_state.h"
#ifdef MELEE_NO_SLIPPI
#include "netplay_state.h"
#else
#include "slippi_online.h"
#include "slippi_playback.h"
#endif

namespace host::offline_delay {
namespace {
bool g_gameplay = false;
// The same test for both queues: the delay on, offline, not a replay, a match running.
bool active_now(bool gameplay, uint32_t* scene) {
#ifdef MELEE_NO_SLIPPI
  const bool offline = host::netplay::session_mode() < 0;
  const bool replay = false;
#else
  const bool offline = slippi::online::session_mode() < 0;
  const bool replay = slippi::playback::enabled();
#endif
  uint32_t major = 0, minor = 0, frame = 0;
  const bool active = gx::RenderOptions::live_offline_delay() && offline && !replay && gameplay;
  if (active) current_scene(&major, &minor, &frame);
  *scene = (major << 16) | minor;
  return active;
}
}  // namespace
void apply_extra(PadState pads[2]) {
  static QueueN<2> queue;
  uint32_t scene = 0;
  const bool active = active_now(g_gameplay, &scene);
  queue.apply(pads, active, gx::RenderOptions::live_offline_delay_frames(), retrace_count(), scene);
}
void apply(PadState pads[4], bool gameplay) {
  static Queue queue;
  g_gameplay = gameplay;
  uint32_t scene = 0;
  const bool active = active_now(gameplay, &scene);
  queue.apply(pads, active, gx::RenderOptions::live_offline_delay_frames(), retrace_count(), scene);
}
}  // namespace host::offline_delay

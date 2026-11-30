// The microphone and the keyboard, per platform (voice_device_win.cpp, the SDL one on Linux).
// The capture calls all run on the voice worker thread (voice_capture.cpp).
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "voice.h"
#include <string>
#include <vector>

namespace host::voice::device {
// id empty = the system default microphone. False: *error says why, in words for the settings panel.
bool capture_open(const std::string& id, std::string* error);
// Up to `max` mono samples at 48 kHz, full scale 1.0. 0 = nothing within the wait; below 0 = the device is gone.
int capture_read(float* out, int max, int timeout_ms);
void capture_close();
std::vector<Device> capture_list();
// The key is down and this program's own window has the keyboard (never while typing somewhere else).
bool key_down(int key);
// "Hear yourself" where no game audio runs (the launcher's settings window): a small output of its own
// that plays voice::mix. Any thread.
bool monitor_start();
void monitor_stop();
}  // namespace host::voice::device

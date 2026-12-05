// Proximity voice chat between the players of a YouGame match.
//
// Player to player over the match's own connection (slippi_net.cpp, NP_MSG_MU_VOICE), never through a
// server and never on a Slippi connection. Each game places the other players' voices from the fighter
// positions it simulates itself (voice_scene.h), so no position ever travels with the sound. Nothing is
// written to a replay. The microphone opens only while voice chat is on in a YouGame session, or while
// the settings panel shows its signal meter.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "voice_scene.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace host::voice {
constexpr int kPlayers = 4;          // in-game ports
constexpr int kMonitor = kPlayers;   // the stream slot of "hear yourself"
constexpr int kSampleRate = 48000;
constexpr int kFrame = 960;          // 20 ms

struct Settings {
  bool enabled = false;        // off until the player turns it on
  int mode = 0;                // 0 push to talk, 1 open mic
  std::string device;          // capture endpoint id (UTF-8); empty = the system default microphone
  int gain = 100;              // microphone gain, percent (0..400)
  int threshold = 35;          // open mic opens above this point of the signal meter (0..100)
  int volume = 100;            // the other players' voices, percent (0..200)
  int range = 260;             // hearing range in stage units: silent from here out
  int placement = 0;           // 0 = 2D (pan and distance), 1 = 3D (beta)
  int key = 0;                 // keyboard push to talk (virtual key), 0 = none (keyboard players may bind V and others)
  bool dpad_down = true;       // D-pad Down is push to talk
  bool muted = false;          // the easy mute: nobody heard and the microphone not sent (saved)
  int mute_key = 0x74;         // the key that flips `muted` while the game has focus (VK_F5), 0 = none
  bool record_replays = false; // save the match's voice chat beside its replay (<replay>.voice), played back with it
  int quality = 320;           // kbps sent (owner 11-30: near lossless by default): 320 256 192 128 96 64 32
  bool talk_icons = true;      // a voice icon over a talking player's fighter in a match (owner 12-04: always, unless off)
  int door_icons = 0;          // on the lobby's doors, players with voice on: 0 a badge at the door's top right (owner's
                               // pick VM1), 1 a mic chip on its bottom strip (VM2), 2 none
};
void configure(const Settings& settings);   // any thread
Settings settings();
// port-settings.ini: one "voice_<name> <value>" line each. load_setting takes a line's key and value and
// says whether it was one of these; saved_settings is every line, each starting with "\n".
bool load_setting(const std::string& key, const std::string& value);
std::string saved_settings();

// ---- voice in replays (owner 11-30, Bud's idea; Settings > Audio > Save voice chat in replays)
// Recording: while a replay file is written (exi_slippi), every voice frame heard or sent goes to <replay>.voice
// stamped with the replay frame. Playback: replay_control feeds them back at their frames, so the replay sounds as
// the match did. Any thread; nothing is written unless record_replays is on and a voice frame came.
// The quality actually sent: Settings::quality while every voice peer takes version 2 frames, else at most 96 kbps.
void set_big_frames(bool every_peer_takes_them);   // network thread
bool big_frames();

namespace replay {
void record_begin(const std::string& slp_path);
void record_frame(int32_t frame);
void record(int player, uint16_t sequence, uint8_t flags, const uint8_t* opus, size_t size, bool own = false);
void record_end(bool keep);   // exi_slippi: its own file
// The Source Port names its replay only when it writes it: the voice is taken at the match's end and saved beside it.
std::vector<uint8_t> record_take();
void save(const std::string& slp_path, const std::vector<uint8_t>& data);
void play_begin(const std::string& slp_path);   // no <replay>.voice: nothing happens
void play_frame(int32_t frame);
void play_end();
bool playing();
}  // namespace replay

// ---- the session (network thread)
// payload: sequence (2 bytes, big endian), flags, one Opus frame (voice_wire.h builds the message).
using Sink = std::function<void(uint16_t sequence, uint8_t flags, const uint8_t* opus, size_t size)>;
// owner: the match connection. Only its own session_end ends the session, so a connection torn down after
// the next one began leaves the new one alone. The sink is called with the session lock held: session_end
// returns only once no call into it is running, so the owner may be destroyed right after.
void session_begin(const void* owner, int local_player, Sink sink);
void session_end(const void* owner);
bool session_active();
// One frame from another player. player = their in-game port (0..3).
void receive(int player, uint16_t sequence, uint8_t flags, const uint8_t* opus, size_t size);

// ---- the scene (simulation thread)
// in_match false: menus, every voice centred at full volume. present: bit per port with a fighter.
void set_scene(bool in_match, const Vec2 positions[kPlayers], unsigned present, int local_player);
void set_push_to_talk(bool held);            // the pad the game is given

// ---- per player
void set_muted(int player, bool muted);
bool muted(int player);
bool talking(int player);                    // their voice is playing now
// The player at that in-game port said their voice chat is on (their build's voice bit): the lobby's doors show
// their voice icon (owner 12-04: none at all for a player without voice). Network thread sets; any thread reads.
void set_voice_on(int player, bool on);
bool voice_on(int player);
bool sending();                              // this player's microphone is going out now
int local_player();                          // this game's port in the voice session, -1 with none
void toggle_mute();                          // the easy mute (F5 by default): flips Settings::muted and saves through the panel
bool mute_changed_since(unsigned* seen);     // the panel's cue to save after the key flipped it

// ---- settings panel
struct Device { std::string id, name; };
std::vector<Device> list_microphones();
float mic_level();                           // 0..1 on the meter's scale (-60 dB .. 0 dB), after gain
void meter_keepalive();                      // call while the meter is drawn: keeps the microphone open
void set_monitor(bool on);                   // hear yourself (through the codec, as others hear it)
bool monitor();
bool microphone_open();                      // a capture device is running now
std::string microphone_error();              // why not, for the panel ("" when fine)

// ---- output thread: adds the voices to `frames` stereo frames at `rate`. 16-bit sample units.
// master 0..1 scales the other players (the game's mute and the YouGame page's volume); the monitor ignores it.
void mix(float* out, size_t frames, uint32_t rate, double master);
void mix(int16_t* out, size_t frames, uint32_t rate, double master);

// ---- internal, shared by voice_mix.cpp and voice_capture.cpp
namespace detail {
uint64_t received_frames();          // voice frames taken from other players (log)
void capture_wake();                         // settings or session changed
bool monitor_needs_own_output();
}
}  // namespace host::voice

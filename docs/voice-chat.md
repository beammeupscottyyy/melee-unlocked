# Proximity voice chat

Players of a YouGame match can talk to each other. A voice is loud when the two fighters are close and
fades to silence as they move apart, and it comes from the side of the screen the other fighter is on.
On the character select, the stage select and the results screen every voice plays centred at full
volume. Slippi matches never have voice chat: nothing is announced, sent or accepted on a Slippi
connection.

## Turning it on

Settings, Audio, Voice chat (the launcher's Settings button opens the same page). It is off until the
player turns it on, and two players hear each other only when both did. A change applies from the next
match.

| Setting | What it does |
|---|---|
| Mute voice chat | The easy mute: nobody is heard and your microphone is not sent. F5 flips it in game (the Mute key setting changes it); "Voice chat muted (F5)" shows bottom left while on. Saved |
| Microphone | The capture device (the system default unless one is picked) |
| Mode | Push to talk (default) or Open mic |
| D-pad Down is push to talk | Hold D-pad Down on any controller, in menus and matches |
| Push to talk key | A keyboard key or mouse side button that works too (none by default), only while the game has focus |
| Signal meter | The microphone's level after gain; in Open mic the yellow line is the threshold |
| Microphone gain | 0 to 400% |
| Open mic threshold | The signal must be over it to be sent; it stays open 260 ms after, so word ends are kept |
| Test microphone | Plays your microphone back through the same codec the others hear (use headphones) |
| Voices volume | The other players, 0 to 200%. Independent of the game's volume; muting the game mutes voices too |
| Hearing range | Distance (stage units) at which a voice reaches silence. Default 260 |
| Placement | 2D: left/right and distance. 3D (beta): adds height, a duller tone with distance, a small echo, and the far ear hearing it slightly later and duller |
| Players in this match | A mute switch per player |

While voice chat runs, D-pad Down does not add the "that sounded wrong" mark to the session trace
(F8 and the other D-pad marks still do).

## How loud, from where

Each game places the other players' voices from the fighters it simulates itself, so no position is
sent with the sound. The curve is the one YouGame's own proximity chat uses (`YouGame.voice.proximity`):

- full volume within a quarter of the range,
- then `(1 - (d - near) / (range - near))^2` down to silence at the range,
- pan = horizontal offset / range, at most 80% to one side.

With the default range, the far side of Final Destination is a murmur and blast zone to blast zone is
silent. Code: `port/runtime/host/voice_scene.h`.

## On the wire

`NP_MSG_MU_VOICE` (0xED) on the match connection, announced by `MU_BUILD_CAPS4_VOICE` (0x02 in the build
message's fourth capability byte), which a game sends only in a YouGame match while its player has voice
chat on. Payload (`port/runtime/host/voice_wire.h`): `M U V`, version 1, the sender's port, a 16-bit
sequence, flags (bit 0 = last frame of a burst), one 20 ms Opus frame (mono, 48 kHz, 24 kbit/s, in-band
FEC). Unreliable, on the pads' channel: a lost frame is rebuilt or concealed by the listener and never
holds up an input. About 3.5 KB/s per talking player, nothing while nobody talks. Voice is never written
to replays and goes through no server of ours.

The listener keeps about 60 ms of voice per talker (`voice_jitter.h`) and mixes it straight into the
output device beside the music, so the game's own sound latency is unchanged.

## Who can use it

Every player, in every YouGame match: Ranked, Unranked, Friends, Doubles, Squad Strike. It needs no extension and
no launcher: a copy started on its own that joins a YouGame match has it too. Opt-in for each player.

## Engines

Source Port: everything above. Static Recomp: voice chat works, but voices play centred at full volume
(no fighter position read there yet).

## Tests

- `port_voice_test`: placement against YouGame's formula, the message bytes, the jitter buffer, a tone
  through Opus and the mixer (loudness, side, menus, mute, off, 3D).
- `tools/yougame_fake/e2e.py --voice`: two hidden games over the local stand-in YouGame site; player 1's
  microphone is a test tone (`MELEE_TEST_VOICE_TONE=440`, `MELEE_TEST_VOICE_TALK=1`), player 2's output is
  recorded silently. `--voice-off 2` checks that nothing is sent when one player keeps it off.
- `MELEE_TEST_VOICE_TRACE=<csv>` writes each fighter's position, volume, pan and talking state per frame.

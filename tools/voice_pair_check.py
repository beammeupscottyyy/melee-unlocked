"""Proximity voice chat, local pair: two hidden games in a Direct pair on local peering, the pairing counted as
a YouGame match (MELEE_TEST_VOICE_PEER, local test peering only).

Nothing is ever heard and no real microphone is ever opened: both games' output goes to a file while the
device plays silence (MELEE_AUDIO_DEVICE_DUMP), and both microphones are test tones (MELEE_TEST_VOICE_TONE).
A run whose log shows a real capture device, or a game whose device did not play silence, fails.

Player 1's tone is 440 Hz; how it talks is --talk: env (held by MELEE_TEST_VOICE_TALK), dpad (the input script
holds D-pad Down for 60 of every 240 frames in matches: the real push to talk path), open (open mic over
--threshold; the tone sits at 75 on the meter). Player 2's tone is 880 Hz and never pushed: it must send nothing.
Player 2's recording keeps the game's own sound at 1% and voices at full.

    python tools/voice_pair_check.py --bin <Release folder>                 # both on: voice must work
    python tools/voice_pair_check.py --bin <...> --talk dpad                 # D-pad Down push to talk
    python tools/voice_pair_check.py --bin <...> --talk open --threshold 90  # under the threshold: nothing sent
    python tools/voice_pair_check.py --bin <...> --placement 1 --lag-ms 60 --jitter-ms 10 --loss-pct 5
    python tools/voice_pair_check.py --bin <...> --engines static            # Static Recomp: voices centred
    python tools/voice_pair_check.py --bin <...> --off 2                     # player 2 keeps it off
    python tools/voice_pair_check.py --bin <...> --slippi                    # a Slippi pairing: voice too (12-03)

Pass (voice expected): every game started cleanly (checksums compared, none mismatched), both voice sessions on,
frames sent by player 1 and received by player 2, nothing sent by player 2, the tone clearly in player 2's
recording, and (Source Port, lined up against player 2's position trace) loudness following voice_scene's volume
and left/right following the pan. --talk dpad: player 1 talked only part of the time. Silence expected (--off,
open under the threshold): no frame sent or received.
"""
import argparse
import math
import os
import re
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from warmup_pair_check import bot, parse   # noqa: E402  the same menus and log reading


def read_float_wav(path):
    try:
        data = path.read_bytes()
    except OSError:
        return 0, []
    if len(data) < 44 or data[:4] != b"RIFF":
        return 0, []
    channels, rate = struct.unpack_from("<HI", data, 22)
    at = 12
    while at + 8 <= len(data):
        tag, size = data[at:at + 4], struct.unpack_from("<I", data, at + 4)[0]
        if tag == b"data":
            body = data[at + 8:] if size == 0 else data[at + 8:at + 8 + size]
            n = len(body) // 4
            samples = struct.unpack(f"<{n}f", body[:n * 4])
            return rate, [samples[c::channels] for c in range(min(channels, 2))]
        at += 8 + size
    return 0, []


def goertzel(x, rate, freq):
    k = 2 * math.cos(2 * math.pi * freq / rate)
    s1 = s2 = 0.0
    for v in x:
        s1, s2 = v + k * s1 - s2, s1
    return math.sqrt(max(0.0, s1 * s1 + s2 * s2 - k * s1 * s2)) / max(1, len(x))


def corr(a, b):
    n = len(a)
    if n < 3:
        return 0.0
    ma, mb = sum(a) / n, sum(b) / n
    va = sum((x - ma) ** 2 for x in a)
    vb = sum((y - mb) ** 2 for y in b)
    if va <= 0 or vb <= 0:
        return 0.0
    return sum((x - ma) * (y - mb) for x, y in zip(a, b)) / math.sqrt(va * vb)


def sd(a):
    if len(a) < 2:
        return 0.0
    m = sum(a) / len(a)
    return math.sqrt(sum((x - m) ** 2 for x in a) / len(a))


def align(rate, ears, trace):
    """The recording in 50 ms steps (the tone's level per ear) against the trace in steps of three frames, at the
    offset where the tone's loudness best matches voice_scene's volume."""
    res = {'offset_s': 0.0, 'r_volume': 0.0, 'r_pan': 0.0, 'volume_sd': 0.0, 'pan_sd': 0.0, 'n_pan': 0}
    if not rate or len(ears) != 2 or not trace.exists():
        return res
    rows = [l.split(',') for l in trace.read_text().splitlines()[1:]]
    rows = [r for r in rows if len(r) == 10]
    vol = [float(r[7]) for r in rows]
    pan = [float(r[8]) for r in rows]
    v3 = [sum(vol[i:i + 3]) / 3 for i in range(0, len(vol) - 2, 3)]
    p3 = [sum(pan[i:i + 3]) / 3 for i in range(0, len(pan) - 2, 3)]
    step = rate // 20
    amp, bal = [], []
    for start in range(0, len(ears[0]) - step, step):
        l = goertzel(ears[0][start:start + step], rate, 440)
        r = goertzel(ears[1][start:start + step], rate, 440)
        amp.append(math.hypot(l, r))
        bal.append((r - l) / (r + l) if r + l > 1e-6 else 0.0)
    best = (-2.0, 0)
    for k in range(0, max(1, len(amp) - len(v3) // 2)):
        n = min(len(v3), len(amp) - k)
        if n < 40:
            break
        c = corr(amp[k:k + n], v3[:n])
        if c > best[0]:
            best = (c, k)
    c, k = best
    n = min(len(v3), len(amp) - k)
    pairs = [(bal[k + i], p3[i]) for i in range(n) if v3[i] > 0.05 and amp[k + i] > 0]
    res.update(offset_s=k * 0.05, r_volume=c, volume_sd=sd(v3[:n]), pan_sd=sd([p for _, p in pairs]), n_pan=len(pairs),
               r_pan=corr([b for b, _ in pairs], [p for _, p in pairs]))
    return res


def voice_log(path):
    try:
        text = open(path, errors="replace").read()
    except OSError:
        text = ""
    ends = re.findall(r"voice: session off \((\d+) frames sent, (\d+) received\)", text)
    return {"session_on": "voice: session on" in text, "mic_open": "voice: microphone open" in text,
            "real_mic": "voice: capture" in text or ("voice: microphone open" in text and "voice: microphone open (test tone)" not in text),
            "device_silent": "(the device plays silence)" in text,
            "sent": sum(int(e[0]) for e in ends), "received": sum(int(e[1]) for e in ends)}


def dpad_bot(index, static=False):
    """warmup_pair_check's bot, with D-pad Down held for 60 of every 240 match frames (while running)."""
    text = bot(index, static)
    run_from = 20 + 50 * index
    old = f"{run_from} sx=-127\n238\n"
    assert old in text, text[-80:]
    return text.replace(old, f"{run_from} sx=-127\n100 sx=-127 DD\n160 sx=-127\n238\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", type=Path, default=ROOT / "build-avx2/port/Release")
    ap.add_argument("--engines", default="native", choices=["native", "static"])
    ap.add_argument("--talk", default="env", choices=["env", "dpad", "open"])
    ap.add_argument("--threshold", type=int, default=40, help="--talk open: voice_threshold (the tone reads 75)")
    ap.add_argument("--placement", type=int, default=0, choices=[0, 1])
    ap.add_argument("--off", type=int, default=0, choices=[0, 1, 2], help="this player keeps voice chat off")
    ap.add_argument("--mute", type=int, default=0, choices=[0, 1, 2], help="this player starts with the easy mute on")
    ap.add_argument("--slippi", action="store_true", help="no MELEE_TEST_VOICE_PEER: the pairing stays a Slippi one")
    ap.add_argument("--range", type=int, default=0, help="voice_range for both (0: the default)")
    ap.add_argument("--lag-ms", type=int, default=0)
    ap.add_argument("--jitter-ms", type=int, default=0)
    ap.add_argument("--loss-pct", type=int, default=0)
    ap.add_argument("--games", type=int, default=1, help="games that must start (rematches keep the connection)")
    ap.add_argument("--base-port", type=int, default=41200)
    ap.add_argument("--frames", type=int, default=6000)
    ap.add_argument("--out", default="reports/voice-pair")
    ap.add_argument("--compare-only", action="store_true")
    args = ap.parse_args()
    out = (ROOT / args.out).resolve()
    static = args.engines == "static"
    exe = (args.bin / ("melee_port.exe" if static else "melee_source.exe")).resolve()
    if not args.compare_only:
        if not exe.is_file():
            sys.exit(f"missing {exe}")
        out.mkdir(parents=True, exist_ok=True)
        env = dict(os.environ)
        env.pop("MELEE_NET_LAG_MS", None)
        scripts = []
        for i in range(2):
            d = out / f"p{i + 1}"
            d.mkdir(parents=True, exist_ok=True)
            for old in (d / "heard.wav", d / "heard.wav.rate.csv", d / "voice.csv"):
                old.unlink(missing_ok=True)
            sc = out / f"bot{i}.txt"
            sc.write_text(dpad_bot(i, static) if (i == 0 and args.talk == "dpad") else bot(i, static))
            scripts.append(str(sc))
            settings = out / f"settings{i + 1}.ini"
            lines = "startup 0\nvolume 0\nslippi_spectator 0\n"
            if args.off != i + 1:
                lines += "voice_enabled 1\n"
            if args.range:
                lines += f"voice_range {args.range}\n"
            if args.mute == i + 1:
                lines += "voice_muted 1\n"
            if args.placement:
                lines += f"voice_placement {args.placement}\n"
            if i == 0 and args.talk == "open":
                lines += f"voice_mode 1\nvoice_threshold {args.threshold}\n"
            settings.write_text(lines)
            slot = [] if args.slippi else ["MELEE_TEST_VOICE_PEER=1"]
            slot.append(f"MELEE_TEST_VOICE_TRACE={(d / 'voice.csv').as_posix()}")
            # Both outputs to a file, the device silent; the game's own sound at 1% in it.
            slot += [f"MELEE_AUDIO_DEVICE_DUMP={(d / 'heard.wav').as_posix()}", "MELEE_AUDIO_DUMP_VOLUME=1"]
            if i == 0:
                slot.append("MELEE_TEST_VOICE_TONE=440")
                if args.talk == "env":
                    slot.append("MELEE_TEST_VOICE_TALK=1")
            else:
                slot.append("MELEE_TEST_VOICE_TONE=880")   # a microphone of its own that is never pushed
            if args.jitter_ms:
                slot.append(f"MELEE_NET_JITTER_MS={args.jitter_ms}")
            if args.loss_pct:
                slot.append(f"MELEE_NET_LOSS_PCT={args.loss_pct}")
            if args.games > 1:   # both lock in again after each game (warmup_pair_check's "wait" role), so rematches start
                slot.append("MELEE_TEST_WARMUP=wait:120:0:600")
            env[f"QUAD_SLOT{i}_ENV"] = " ".join(slot + ["MELEE_TEST_ARENA_AUTOLOCK=1"])
            env[f"QUAD_SLOT{i}_EXTRA"] = "" if static else f"--settings-path {settings.as_posix()} --load-settings"
            if static:   # the Static Recomp reads its settings beside a user folder; same file through the path option
                env[f"QUAD_SLOT{i}_EXTRA"] = f"--settings-path {settings.as_posix()} --load-settings"
        frames = args.frames if args.games <= 1 else max(args.frames, 2400 * args.games + 2400)
        cmd = [sys.executable, str(ROOT / "tools/online_quad.py"), "--players", "2", "--engines", f"{exe},{exe}",
               "--scripts", ",".join(scripts), "--frames", str(frames), "--out", str(out), "--base-port", str(args.base_port),
               "--timeout", str(frames / 50 + 120)]
        if args.lag_ms:
            cmd += ["--lag-ms", str(args.lag_ms)]
        print(" ".join(cmd), flush=True)
        subprocess.run(cmd, cwd=ROOT, env=env)

    problems = []
    logs = [parse(out / f"p{i + 1}" / "log.txt") for i in range(2)]
    voices = [voice_log(out / f"p{i + 1}" / "log.txt") for i in range(2)]
    for i, (r, v) in enumerate(zip(logs, voices)):
        games = ", ".join(f"game {k + 1}: {g['compared']} compared {g['mismatched']} mismatched" for k, g in enumerate(r["games"]))
        print(f"P{i + 1} connections {r['connected']} games {r['starts']} ({games})  voice {v}")
        # Safety first: never a real microphone, never sound on this PC's device.
        if v["real_mic"]:
            problems.append(f"P{i + 1} OPENED A REAL MICROPHONE")
        if not v["device_silent"]:
            problems.append(f"P{i + 1} did not send its device silence (no test dump line)")
        if r["crash"]:
            problems.append(f"P{i + 1} crashed: {r['crash']}")
        if r["desync"]:
            problems.append(f"P{i + 1} desync: {r['desync'][0]}")
        if r["starts"] < args.games or len(r["games"]) < args.games:
            problems.append(f"P{i + 1}: {r['starts']} games started (wanted {args.games})")
        for k, g in enumerate(r["games"][:args.games]):
            if g["compared"] == 0 or g["mismatched"]:
                problems.append(f"P{i + 1} game {k + 1}: {g['compared']} compared, {g['mismatched']} mismatched")
    # Voice in every mode (owner 12-03): a Slippi pairing of two Melee Unlocked builds carries it too.
    silent = args.off
    if silent:
        for i, v in enumerate(voices):
            if v["session_on"] or v["sent"] or v["received"]:
                problems.append(f"P{i + 1} had voice: {v}")
    elif (args.talk == "open" and args.threshold > 75) or args.mute == 1:
        for i, v in enumerate(voices):
            if not v["session_on"]:
                problems.append(f"P{i + 1} voice session never started")
            if v["sent"] or v["received"]:
                problems.append(f"P{i + 1} sent or received under the threshold: {v}")
    else:
        for i, v in enumerate(voices):
            if not v["session_on"]:
                problems.append(f"P{i + 1} voice session never started")
        if voices[0]["sent"] < 100:
            problems.append(f"P1 sent {voices[0]['sent']} frames")
        if voices[1]["received"] < 100 * (100 - args.loss_pct) // 100 - 20:
            problems.append(f"P2 received {voices[1]['received']} frames")
        if voices[1]["sent"] or voices[0]["received"]:
            problems.append(f"P2 never pushed to talk but sent {voices[1]['sent']} frames")
        rate, ears = read_float_wav(out / "p2" / "heard.wav")
        tone = side = 0.0
        if rate and len(ears) == 2:
            chunk = rate // 10
            left = right = other = 0.0
            for start in range(0, len(ears[0]) - chunk, chunk * 3):   # every third 100 ms: plenty, and quick
                l, r = ears[0][start:start + chunk], ears[1][start:start + chunk]
                left += goertzel(l, rate, 440)
                right += goertzel(r, rate, 440)
                other += goertzel(l, rate, 610) + goertzel(r, rate, 610)
            tone = (left + right) / max(other, 1e-9)
            side = (right - left) / max(left + right, 1e-9)
        print(f"P2 heard: tone {tone:.1f}x the neighbour band, balance {side:+.3f} (right positive)")
        if args.mute == 2:   # muted: the frames arrive, nothing is heard
            if tone >= 5:
                problems.append(f"P2 is muted but heard the tone ({tone:.2f}x)")
        elif tone < 5:
            problems.append(f"the tone is not in P2's recording ({tone:.2f}x)")
        rows = talking = 0
        trace = out / "p2" / "voice.csv"
        if trace.exists():
            for line in trace.read_text().splitlines()[1:]:
                f = line.split(",")
                if len(f) == 10:
                    rows += 1
                    talking += f[9] == "1"
        if args.talk == "dpad":
            share = talking / rows if rows else 0.0
            sent_share = voices[0]["sent"] / max(1, voices[1]["received"] + voices[0]["sent"]) * 2
            print(f"P2 heard P1 on {share:.0%} of {rows} traced match frames (D-pad Down held 25% of them)")
            if rows and not (0.10 <= share <= 0.60):
                problems.append(f"D-pad push to talk: heard on {share:.0%} of match frames (wanted about a quarter)")
        if not static:
            if rows == 0:
                problems.append("P2 traced no positions")
            aligned = align(rate, ears, trace)
            print(f"P2 lined up: offset {aligned['offset_s']:+.2f} s, loudness vs volume r={aligned['r_volume']:.3f} "
                  f"(volume spread {aligned['volume_sd']:.3f}), balance vs pan r={aligned['r_pan']:.3f} "
                  f"(pan spread {aligned['pan_sd']:.3f}, {aligned['n_pan']} moments)")
            # Steady talk over one game: the recording's envelope is the placement's (menus between games play centred).
            judged = args.talk == "env" and not args.loss_pct and not args.jitter_ms and args.games == 1 and not args.mute
            if judged and aligned['volume_sd'] > 0.05 and aligned['r_volume'] < 0.8:
                problems.append(f"loudness does not follow distance (r={aligned['r_volume']:.3f})")
            if judged and aligned['pan_sd'] > 0.1 and aligned['n_pan'] > 20 and aligned['r_pan'] < 0.8:
                problems.append(f"left/right does not follow the fighters (r={aligned['r_pan']:.3f})")
    for p in problems:
        print("  -", p)
    print("\nPASS" if not problems else "\nFAIL")
    return 0 if not problems else 1

if __name__ == "__main__":
    sys.exit(main())

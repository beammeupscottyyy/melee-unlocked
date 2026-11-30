"""Proximity voice chat with four players (a 2v2 teams match on local peering, counted as a YouGame match by
MELEE_TEST_VOICE_PEER). Player 1 talks (a 440 Hz test tone on push to talk); players 2-4 never push and record
their output silently (the device plays silence). Every game's microphone is a test tone; a real capture device
fails the run.

    python tools/voice_quad_check.py --bin <Release folder> [--out reports/voice-quad]

Pass: the game started for all four with checksums compared and none mismatched, every voice session on, player 1's
frames received by each of the other three, nobody else sent anything, and the tone in all three recordings.
"""
import argparse
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from warmup_pair_check import bot, parse   # noqa: E402
from voice_pair_check import goertzel, read_float_wav, voice_log   # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", type=Path, default=ROOT / "build-avx2/port/Release")
    ap.add_argument("--frames", type=int, default=6600)
    ap.add_argument("--base-port", type=int, default=41400)
    ap.add_argument("--out", default="reports/voice-quad")
    ap.add_argument("--compare-only", action="store_true")
    ap.add_argument("--scripts", default="bots", choices=["bots", "teams"])
    ap.add_argument("--no-voice", action="store_true", help="baseline: a plain 2v2 pairing, voice chat off everywhere")
    args = ap.parse_args()
    out = (ROOT / args.out).resolve()
    exe = (args.bin / "melee_source.exe").resolve()
    if not args.compare_only:
        out.mkdir(parents=True, exist_ok=True)
        env = dict(os.environ)
        env.pop("MELEE_NET_LAG_MS", None)
        scripts = []
        for i in range(4):
            d = out / f"p{i + 1}"
            d.mkdir(parents=True, exist_ok=True)
            (d / "heard.wav").unlink(missing_ok=True)
            sc = out / f"bot{i}.txt"
            if args.scripts == "teams":   # online_quad's own 2v2 scripts
                scripts.append(str(ROOT / ["port/scripts/online_teams.txt", "port/scripts/online_teams.txt", "port/scripts/online_teams_blue.txt", "port/scripts/online_teams_blue.txt"][i]))
            else:
                sc.write_text(bot(i, False, 17, True))
                scripts.append(str(sc))
            settings = out / f"settings{i + 1}.ini"
            settings.write_text("startup 0\nvolume 0\nslippi_spectator 0\n" + ("" if args.no_voice else "voice_enabled 1\n"))
            slot = ([] if args.no_voice else ["MELEE_TEST_VOICE_PEER=1"]) + [f"MELEE_AUDIO_DEVICE_DUMP={(d / 'heard.wav').as_posix()}", "MELEE_AUDIO_DUMP_VOLUME=1",
                    f"MELEE_TEST_VOICE_TONE={440 if i == 0 else 880 + 110 * i}", "MELEE_TEST_ARENA_AUTOLOCK=1"]
            if i == 0:
                slot.append("MELEE_TEST_VOICE_TALK=1")
            env[f"QUAD_SLOT{i}_ENV"] = " ".join(slot)
            env[f"QUAD_SLOT{i}_EXTRA"] = f"--settings-path {settings.as_posix()} --load-settings"
        cmd = [sys.executable, str(ROOT / "tools/online_quad.py"), "--players", "4", "--engines", ",".join([str(exe)] * 4),
               "--scripts", ",".join(scripts), "--frames", str(args.frames), "--out", str(out), "--base-port", str(args.base_port),
               "--timeout", str(args.frames / 50 + 150)]
        print(" ".join(cmd), flush=True)
        subprocess.run(cmd, cwd=ROOT, env=env)

    problems = []
    for i in range(4):
        r = parse(out / f"p{i + 1}" / "log.txt")
        v = voice_log(out / f"p{i + 1}" / "log.txt")
        g = r["games"][0] if r["games"] else None
        print(f"P{i + 1} games {r['starts']} ({g['compared'] if g else 0} compared, {g['mismatched'] if g else 0} mismatched)  voice {v}")
        if v["real_mic"]:
            problems.append(f"P{i + 1} OPENED A REAL MICROPHONE")
        if not v["device_silent"]:
            problems.append(f"P{i + 1} did not send its device silence")
        if r["crash"] or r["desync"]:
            problems.append(f"P{i + 1} crash/desync: {r['crash'] or r['desync'][0]}")
        if not g or g["compared"] == 0 or g["mismatched"]:
            problems.append(f"P{i + 1}: no clean game")
        if args.no_voice:
            continue
        if not v["session_on"]:
            problems.append(f"P{i + 1} voice session never started")
        if i == 0:
            if v["sent"] < 100:
                problems.append(f"P1 sent {v['sent']} frames")
            continue
        if v["sent"]:
            problems.append(f"P{i + 1} never pushed to talk but sent {v['sent']}")
        if v["received"] < 100:
            problems.append(f"P{i + 1} received {v['received']} frames")
        rate, ears = read_float_wav(out / f"p{i + 1}" / "heard.wav")
        tone = 0.0
        if rate and len(ears) == 2:
            chunk = rate // 10
            hit = other = 0.0
            for start in range(0, len(ears[0]) - chunk, chunk * 3):
                hit += goertzel(ears[0][start:start + chunk], rate, 440) + goertzel(ears[1][start:start + chunk], rate, 440)
                other += goertzel(ears[0][start:start + chunk], rate, 610) + goertzel(ears[1][start:start + chunk], rate, 610)
            tone = hit / max(other, 1e-9)
        print(f"P{i + 1} heard P1's tone {tone:.1f}x the neighbour band")
        if tone < 5:
            problems.append(f"P{i + 1} did not hear P1 ({tone:.2f}x)")
    for p in problems:
        print("  -", p)
    print("\nPASS" if not problems else "\nFAIL")
    return 0 if not problems else 1


if __name__ == "__main__":
    sys.exit(main())

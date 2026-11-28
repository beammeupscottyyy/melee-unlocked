"""Together (Music & Video), local pair: two hidden games in a Direct pair on local peering, each with a scripted
media sequence (MELEE_TEST_MEDIA, host/media_control.cpp). Every media window is hidden and muted (--hidden-test:
off screen, no sound), so nothing is ever seen or heard.

Slot 1 plays a YouTube video, shares it, seeks, pauses and plays; slot 2 accepts the invite and must follow: the
same video, the same play state, positions within 2.5 s of slot 1 at each check. --decline: slot 2 says Not now and
must load nothing. --off: slot 2 never answers (the invite stands, nothing loads).

    python tools/media_pair_check.py --bin <build>/port/Release
    python tools/media_pair_check.py --bin <...> --engines static,static
    python tools/media_pair_check.py --bin <...> --decline

Pass: both games connected and started, every game's checksums compared and none mismatched, slot 2 went
offered -> following (or stayed declined), its checks match slot 1's, no crash.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from warmup_pair_check import bot, parse   # noqa: E402  the same menus and log reading

VIDEO = "https://www.youtube.com/watch?v=jNQXAC9IVRw"   # 19 s, the oldest video on the site
EPISODE = "https://open.spotify.com/episode/5CI7dWMxgkJgvX6cGAs1EA"   # a 2 h 48 m podcast episode with video

NOW = re.compile(r'media test: now (\S*) (\S*) (\S*) "(.*)" pos (\d+)/(\d+) playing (\d) gain ([\d.]+) \| together linked (\d) role ([a-z ]+?) leader "(.*)" "(.*?)"(?: at (\d+))?')


def media_lines(path):
    rows, events = [], []
    try:
        lines = open(path, errors="replace").read().splitlines()
    except OSError:
        return rows, events
    for line in lines:
        m = NOW.search(line)
        if m:
            rows.append({"service": m.group(1), "kind": m.group(2), "id": m.group(3), "title": m.group(4), "pos": int(m.group(5)),
                         "dur": int(m.group(6)), "playing": m.group(7) == "1", "gain": float(m.group(8)), "linked": m.group(9) == "1",
                         "role": m.group(10).strip(), "leader": m.group(11), "shared": m.group(12),
                         "at": int(m.group(13)) if m.group(13) else 0})
        if "media: together" in line or "media: media window" in line or "media test: frame" in line:
            events.append(line.strip()[-160:])
    return rows, events


def same_moment(a, b):
    """b's position carried to the moment a was read (two games' checks fall at slightly different times)."""
    pos = b["pos"]
    if a["at"] and b["at"] and b["playing"]:
        pos -= b["at"] - a["at"]
    return pos


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", type=Path, required=True)
    ap.add_argument("--engines", default="native,native")
    ap.add_argument("--item", default="youtube", choices=["youtube", "spotify"])
    ap.add_argument("--decline", action="store_true")
    ap.add_argument("--off", action="store_true", help="slot 2 never answers the invite")
    ap.add_argument("--lag-ms", type=int, default=0)
    ap.add_argument("--out", default="reports/media-pair")
    ap.add_argument("--compare-only", action="store_true")
    args = ap.parse_args()

    out = (ROOT / args.out).resolve()
    engines = [e.strip() for e in args.engines.split(",")]
    exes = [(args.bin / ("melee_port.exe" if e == "static" else "melee_source.exe")).resolve() for e in engines]
    link = VIDEO if args.item == "youtube" else EPISODE
    seek_to = 12000 if args.item == "youtube" else 3600000
    # Frames from the game's first media tick. The pair is on the select by about 1300 and in game 1 by about 1700.
    a = [f"1500:link:{link}", "1800:share", "2100:log", "2400:log", f"2500:seek:{seek_to}", "2800:log", "2900:toggle", "3200:log",
         "3300:toggle", "3600:log", "3900:log", "3950:stop", "4250:log"]
    if args.decline:
        b = ["1950:log", "2000:decline", "2100:log", "2400:log", "2800:log", "3200:log", "3600:log", "3900:log", "4250:log"]
    elif args.off:
        b = ["2100:log", "2400:log", "2800:log", "3200:log", "3600:log", "3900:log", "4250:log"]
    else:
        b = ["1950:log", "2000:accept", "2100:log", "2400:log", "2800:log", "3200:log", "3600:log", "3900:log", "4250:log"]
    if not args.compare_only:
        for exe in exes:
            if not exe.is_file():
                sys.exit(f"missing {exe}")
        out.mkdir(parents=True, exist_ok=True)
        scripts = []
        for i in range(2):
            p = out / f"bot{i}.txt"
            p.write_text(bot(i, engines[i] == "static"))
            scripts.append(str(p))
        frames = 4600
        env = dict(os.environ)
        settings = Path(tempfile.gettempdir()) / "mu-media-pair-settings.ini"
        settings.write_text("startup 0\nvolume 0\nslippi_spectator 0\n")
        for i, script in enumerate((a, b)):
            # "decline" is a script verb only here: it maps to together_decline.
            # Each game its own browser profile, as on two players' PCs (no spaces: the harness splits on them).
            env[f"QUAD_SLOT{i}_ENV"] = "MELEE_TEST_MEDIA=" + ";".join(script) + " MELEE_TEST_MEDIA_DATA=" + (out / f"web{i}").as_posix()
            if engines[i] != "static":
                env[f"QUAD_SLOT{i}_EXTRA"] = f"--settings-path {settings.as_posix()} --load-settings"
        cmd = [sys.executable, str(ROOT / "tools/online_quad.py"), "--players", "2", "--engines", ",".join(str(e) for e in exes),
               "--scripts", ",".join(scripts), "--frames", str(frames), "--out", str(out), "--timeout", str(frames / 50 + 120)]
        if args.lag_ms:
            cmd += ["--lag-ms", str(args.lag_ms)]
        print(" ".join(cmd), flush=True)
        subprocess.run(cmd, cwd=ROOT, env=env)

    problems = []
    games = [parse(out / f"p{i + 1}" / "log.txt") for i in range(2)]
    media = [media_lines(out / f"p{i + 1}" / "log.txt") for i in range(2)]
    for i, g in enumerate(games):
        gl = ", ".join(f"game {k + 1}: {x['compared']} compared {x['mismatched']} mismatched" for k, x in enumerate(g["games"]))
        print(f"P{i + 1} connections {g['connected']} games {g['starts']} ({gl}) crash {g['crash']}")
        if not g["connected"] or not g["starts"]:
            problems.append(f"P{i + 1} never connected or started")
        if g["crash"]:
            problems.append(f"P{i + 1} crashed: {g['crash']}")
        if any(x["mismatched"] for x in g["games"]) or g["desync"]:
            problems.append(f"P{i + 1} checksums mismatched")
    for i, (rows, events) in enumerate(media):
        print(f"P{i + 1} media checks:")
        for r in rows:
            print(f"   {r['service']:8} {r['id']:12} pos {r['pos']:>8} playing {int(r['playing'])} gain {r['gain']:.2f} linked {int(r['linked'])} role {r['role']:10} leader '{r['leader']}' shared '{r['shared'][:30]}'")
        for e in events:
            if "together" in e or "window" in e:
                print("   ", e)
    a_rows, b_rows = media[0][0], media[1][0]
    if not a_rows or not b_rows:
        problems.append("no media checks in a log")
    else:
        if not any(r["linked"] for r in a_rows) or not any(r["linked"] for r in b_rows):
            problems.append("Together never linked")
        if not any(r["role"] == "leading" for r in a_rows):
            problems.append("P1 never led")
        a_by, b_by = a_rows, b_rows
        if args.decline or args.off:
            if any(r["id"] for r in b_rows):
                problems.append("P2 loaded something it never accepted")
            want = "declined" if args.decline else "offered"
            if not any(r["role"] == want for r in b_rows):
                problems.append(f"P2 never showed {want}")
        else:
            if not any(r["role"] == "following" for r in b_rows):
                problems.append("P2 never followed")
            # Checks after joining (P1's 2nd..7th against P2's 3rd..8th: same frames, scripts line up).
            pairs = list(zip(a_by[1:7], b_by[2:8]))
            close = 0
            for ra, rb in pairs:
                same = ra["id"] == rb["id"] and ra["playing"] == rb["playing"] and abs(ra["pos"] - same_moment(ra, rb)) <= 2500
                close += same
                print(f"   compare: P1 {ra['id']} {ra['pos']} {int(ra['playing'])} | P2 {rb['id']} {rb['pos']} (at P1's moment {same_moment(ra, rb)}) {int(rb['playing'])} -> {'same' if same else 'DIFFERENT'}")
            # The first check after joining can still be loading; every later one must match.
            if close < len(pairs) - 1:
                problems.append(f"P2 matched P1 in {close} of {len(pairs)} checks")
            if b_rows[-1]["role"] not in ("off", "on my own"):
                problems.append(f"P2 still '{b_rows[-1]['role']}' after P1 stopped sharing")
    print("PASS" if not problems else "FAIL: " + "; ".join(problems))
    return 0 if not problems else 1


if __name__ == "__main__":
    sys.exit(main())

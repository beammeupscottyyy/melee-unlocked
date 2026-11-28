"""The queue in a hidden Source Port game (no sound; its media window hidden and muted):

 1. a 19 s video plays and a second video is added to the queue: when the first ends, the second plays by itself;
 2. a YouTube playlist link replaces the queue (70 songs read from the site, no account), Next and Prev walk it;
 3. a Spotify playlist link is added to the end of the queue (50 more).
Pictures of the UP NEXT page are saved (--shots).

    python tools/media_queue_check.py --bin <build>/port/Release --out reports/media-queue
"""
import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from melee_iso import require_iso   # noqa: E402

NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)
ZOO = "https://www.youtube.com/watch?v=jNQXAC9IVRw"
OPENING = "https://www.youtube.com/watch?v=e_p6DDsVvk0"
YT_LIST = "https://www.youtube.com/playlist?list=PL62RmXgElQ1_zDpgj3DN_-s5FsLMOYKIX"
SP_LIST = "https://open.spotify.com/playlist/37i9dQZF1DXcBWIGoYBM5M"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", type=Path, required=True)
    ap.add_argument("--out", type=Path, default=ROOT / "reports/media-queue")
    ap.add_argument("--iso")
    args = ap.parse_args()
    iso = require_iso(args.iso)
    d = args.out.resolve()
    d.mkdir(parents=True, exist_ok=True)
    for old in d.glob("*.ppm"):
        old.unlink()
    script = [f"100:link:{ZOO}", f"200:add:{OPENING}", "300:queue", "700:log",
              "1700:queue", "1750:log",                       # 19 s video ended near frame ~1350: the second plays
              f"1800:link:{YT_LIST}", "2200:queue", "2250:log",
              "2300:next", "2500:queue", "2550:log",
              "2600:prev", "2800:queue",
              f"2850:add:{SP_LIST}", "3300:queue"]
    settings = d / "settings.ini"
    settings.write_text("startup 0\nvolume 0\nslippi_spectator 0\nbackend d3d11\n")
    env = dict(os.environ, MELEE_TEST_MEDIA=";".join(script), MELEE_TEST_MEDIA_PANEL="2400,page=1",
               MELEE_TEST_MEDIA_DATA=str(d / "web"), MELEE_NO_GC_ADAPTER="1")
    cmd = [str((args.bin / "melee_source.exe").resolve()), "--iso", str(iso), "--hidden", "--volume", "0", "--frames", "3400",
           "--log-file", str(d / "port.log"), "--settings-path", str(settings), "--load-settings", "--pc-settings",
           "--window", "1920x1080", "--capture", str(d / "shot.ppm"), "--capture-every", "300"]
    subprocess.run(cmd, cwd=ROOT, env=env, creationflags=NO_WINDOW, timeout=420, stdout=open(d / "log.txt", "w"), stderr=subprocess.STDOUT)
    lines = [l for l in open(d / "port.log", errors="replace") if "media test: queue" in l or "media test: now" in l or "media: song ended" in l or "media: list" in l]
    for l in lines:
        print("  ", l.strip()[-170:])
    q = [re.search(r'queue "(.*)" (\d+) item\(s\), current (-?\d+)', l) for l in lines if "media test: queue" in l]
    q = [(m.group(1), int(m.group(2)), int(m.group(3))) for m in q if m]
    problems = []
    if len(q) < 6:
        problems.append(f"only {len(q)} queue checks")
    else:
        if q[0][1] != 2 or q[0][2] != 0: problems.append(f"after play + add: {q[0]} (want 2 items, current 0)")
        if q[1][2] != 1: problems.append(f"the first video ended but current is {q[1][2]} (want 1: it moved on by itself)")
        if q[2][1] < 50 or q[2][2] != 0: problems.append(f"playlist: {q[2]} (want ~70 items, current 0)")
        if q[3][2] != 1: problems.append(f"Next: current {q[3][2]} (want 1)")
        if q[4][2] != 0 and q[4][2] != 1: problems.append(f"Prev: current {q[4][2]}")
        if q[5][1] < q[2][1] + 40: problems.append(f"Spotify playlist added: {q[5][1]} items (want {q[2][1]} + 50)")
    if not any("song ended" in l for l in lines):
        problems.append("no 'song ended' in the log")
    from PIL import Image
    shots = sorted(d.glob("*.ppm"))
    for p in shots:
        Image.open(p).save(p.with_suffix(".png"))
    print(f"   {len(shots)} pictures in {d}")
    print("PASS" if not problems else "FAIL: " + "; ".join(problems))
    return 0 if not problems else 1


if __name__ == "__main__":
    sys.exit(main())

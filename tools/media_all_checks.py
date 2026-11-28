"""Every Music & Video check, one after another (one game or pair at a time, hidden and muted), with a summary:
Together (Direct pair YouTube, Spotify episode, decline, Static Recomp pair; Arena 3 members), the queue, captions /
shuffle / repeat, the speed test, then the pictures.

    python tools/media_all_checks.py --bin <build>/port/Release --out reports/all
"""
import argparse
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", required=True)
    ap.add_argument("--out", type=Path, default=ROOT / "reports/all")
    ap.add_argument("--skip", default="")
    a = ap.parse_args()
    a.out.mkdir(parents=True, exist_ok=True)
    py = sys.executable
    o = str(a.out)
    checks = [
        ("unit_together", [str(Path(a.bin) / "port_media_sync_test.exe")]),
        ("pair_youtube", [py, "tools/media_pair_check.py", "--bin", a.bin, "--out", o + "/pair-youtube"]),
        ("pair_spotify_episode", [py, "tools/media_pair_check.py", "--bin", a.bin, "--item", "spotify", "--out", o + "/pair-spotify"]),
        ("pair_decline", [py, "tools/media_pair_check.py", "--bin", a.bin, "--decline", "--out", o + "/pair-decline"]),
        ("pair_static", [py, "tools/media_pair_check.py", "--bin", a.bin, "--engines", "static,static", "--out", o + "/pair-static"]),
        ("arena_three", [py, "tools/media_arena_check.py", "--bin", a.bin, "--out", o + "/arena"]),
        ("queue", [py, "tools/media_queue_check.py", "--bin", a.bin, "--out", o + "/queue"]),
        ("captions_shuffle_repeat", [py, "tools/media_captions_check.py", "--bin", a.bin, "--out", o + "/captions"]),
        ("speed", [py, "tools/media_perf_check.py", "--bin", a.bin, "--out", o + "/perf", "--frames", "6000", "--repeats", "2",
                   "--cases", "baseline,spotify_app,yt_sound,yt_small_720,yt_big_1080,sp_feed_sound,sp_episode_video"]),
        ("pictures", [py, "tools/media_showcase.py", "--bin", a.bin, "--out", o + "/showcase"]),
    ]
    rows = []
    for name, cmd in checks:
        if name in a.skip.split(","):
            continue
        t0 = time.time()
        with open(a.out / f"{name}.log", "w", encoding="utf-8", errors="replace") as f:
            r = subprocess.run(cmd, cwd=ROOT, stdout=f, stderr=subprocess.STDOUT)
        rows.append((name, r.returncode, round(time.time() - t0)))
        line = f"{name:26} {'PASS' if r.returncode == 0 else 'FAIL (exit %d)' % r.returncode}  {rows[-1][2]} s"
        print(line, flush=True)
        with open(a.out / "summary.txt", "a", encoding="utf-8") as s:
            s.write(line + "\n")


if __name__ == "__main__":
    main()

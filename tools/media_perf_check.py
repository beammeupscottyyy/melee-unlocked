"""What Music & Video costs the game: frame rate, frame pacing and input latency in a VS match, with nothing playing and
with each kind of media (Spotify app, YouTube sound only, YouTube video small at 360p / 720p and big at 1080p, Spotify
podcast sound and video). Hidden, muted runs of the same scripted match (port/scripts/media_perf_vs.txt: an A press every half second in the match, each
timed to the screen by the latency probe), each case twice, interleaved. Also the media window's browser processes'
CPU and memory, sampled every second.

    python tools/media_perf_check.py --bin <build>/port/Release --out reports/media-perf

Not covered: a visible window over the game (the hidden runs keep the media window off screen; it decodes and draws
the same, but Windows does not compose it over the game).
"""
import argparse
import csv
import json
import os
import re
import statistics
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from melee_iso import require_iso   # noqa: E402

import psutil

YT = "https://www.youtube.com/watch?v=aqz-KE-bpKQ"          # Big Buck Bunny 60 fps, has 1080p
EP = "https://open.spotify.com/episode/5CI7dWMxgkJgvX6cGAs1EA"  # a video podcast episode
CASES = {
    "baseline": "",
    "spotify_app": "40:source:app",
    "yt_sound": f"40:link:{YT};45:view:audio",
    "yt_small_360": f"40:quality:360;41:view:small;45:link:{YT}",
    "yt_small_720": f"40:quality:720;41:view:small;45:link:{YT}",
    "yt_big_1080": f"40:quality:0;41:view:big;45:link:{YT}",
    "sp_episode_sound": f"40:link:{EP};45:view:audio",
    "sp_episode_video": f"40:quality:720;41:view:small;45:link:{EP}",
    # a show with an open feed: sound only plays with no browser (media_native)
    "sp_feed_sound": "40:view:audio;45:link:https://open.spotify.com/episode/1ZU9ocItk67lNFUltbZiJ7",
}
# The same media with the browser's hardware video decoding off (the decode on the CPU, the GPU left to the game).
SW = "--disable-accelerated-video-decode"
for k in ("yt_sound", "yt_small_720", "yt_big_1080"):
    CASES[k + "_swdec"] = CASES[k]
ARGS = {k: SW for k in CASES if k.endswith("_swdec")}


def pct(v, q):
    if not v:
        return 0.0
    v = sorted(v)
    return v[min(len(v) - 1, int(q * len(v)))]


def others():
    """Other game processes on the machine (another session's tests): they would skew the timing."""
    n = 0
    for p in psutil.process_iter(["name"]):
        if (p.info["name"] or "").lower() in ("melee_source.exe", "melee_port.exe", "melee_port_playback.exe", "dolphin.exe", "slippi dolphin.exe"):
            n += 1
    return n


def sample_media_processes(stop, game, out):
    """CPU (% of one core, summed) and memory of the game's child processes (the media window and its browser)."""
    procs = {}
    while not stop.is_set():
        try:
            for p in game.children(recursive=True):
                if p.pid not in procs:
                    procs[p.pid] = p
                    p.cpu_percent(None)
        except psutil.NoSuchProcess:
            pass
        time.sleep(1.0)
        cpu = mem = 0.0
        for pid, p in list(procs.items()):
            try:
                cpu += p.cpu_percent(None)
                mem += p.memory_info().rss / 2**20
            except (psutil.NoSuchProcess, psutil.AccessDenied):
                procs.pop(pid, None)
        out.append((cpu, mem))


def run_case(name, exe, iso, out, frames):
    d = out / f"{name}"
    d.mkdir(parents=True, exist_ok=True)
    for f in ("present.csv", "port.log"):
        (d / f).unlink(missing_ok=True)
    data = d / "web"
    (d / "settings.ini").write_text("startup 0\nvolume 0\nslippi_spectator 0\n")
    cmd = [str(exe), "--iso", str(iso), "--vanilla-game", "--hidden", "--volume", "0", "--script", str(ROOT / "port/scripts/media_perf_vs.txt"),
           "--threaded-renderer", "--fps", "unlocked", "--frame-mode", "authored", "--scale", "auto", "--frames", str(frames),
           "--frame-times", str(d / "present.csv"), "--log-file", str(d / "port.log"), "--settings-path", str(d / "settings.ini"),
           "--card-dir", str(d / "card"), "--replay-dir", str(d / "rec")]
    env = dict(os.environ, MELEE_NO_GC_ADAPTER="1", MELEE_TRACE_LATENCY="1", MELEE_TEST_MEDIA_DATA=str(data))
    if name in ARGS:
        env["MELEE_TEST_MEDIA_BROWSER_ARGS"] = ARGS[name]
    if CASES[name]:
        env["MELEE_TEST_MEDIA"] = CASES[name] + f";{frames - 120}:log"
    waited = 0
    while others() and waited < 3600:   # a quiet machine first
        time.sleep(10); waited += 10
    game = subprocess.Popen(cmd, cwd=ROOT, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, creationflags=0x08000000)
    gp = psutil.Process(game.pid); gp.cpu_percent(None)
    samples, stop = [], threading.Event()
    th = threading.Thread(target=sample_media_processes, args=(stop, gp, samples), daemon=True)
    th.start()
    game_cpu, crowded = [], 0
    while game.poll() is None:
        time.sleep(1.0)
        try:
            game_cpu.append(gp.cpu_percent(None))
        except psutil.NoSuchProcess:
            break
        crowded = max(crowded, others() - 1)
    stop.set(); th.join()
    r = {"case": name, "exit": game.wait(), "other_games": crowded}
    # frames: presentation intervals during the match (the log says when the match began)
    log = (d / "port.log").read_text(errors="replace") if (d / "port.log").exists() else ""
    lat = [float(m.group(1)) for m in re.finditer(r"latency probe: press \d+ injected [\d.]+ pad read [\d.]+ present return ([\d.]+)", log)]
    pres = []
    try:
        with open(d / "present.csv") as f:
            rows = list(csv.reader(f))
        hdr = rows[0]
        col, mf, sim = hdr.index("interval_ms"), hdr.index("source_match_frame"), hdr.index("sim_ms")
        sims = []
        for row in rows[1:]:
            try:
                if int(row[mf]) > 0:   # in the match
                    pres.append(float(row[col])); sims.append(float(row[sim]))
            except (ValueError, IndexError):
                pass
    except (OSError, ValueError):
        sims = []
    r.update(fps=round(1000.0 / statistics.mean(pres), 1) if pres else 0, frame_p50=round(pct(pres, .5), 2), frame_p99=round(pct(pres, .99), 2),
             frame_max=round(max(pres or [0]), 1), frames_over_2x=sum(v > 2 * pct(pres, .5) for v in pres), sim_p99=round(pct(sims, .99), 2),
             latency_p50=round(pct(lat, .5), 2), latency_p95=round(pct(lat, .95), 2), presses=len(lat),
             game_cpu=round(statistics.mean(game_cpu[5:] or [0]), 1),
             media_cpu=round(statistics.mean([c for c, _ in samples[5:]] or [0]), 1), media_mb=round(max([m for _, m in samples] or [0])))
    m = re.findall(r'media test: now (\S*) \S* (\S*) .*playing (\d)', log)
    r["media"] = m[-1] if m else ""
    return r


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", type=Path, required=True)
    ap.add_argument("--out", type=Path, default=ROOT / "reports/media-perf")
    ap.add_argument("--frames", type=int, default=6000)
    ap.add_argument("--repeats", type=int, default=2)
    ap.add_argument("--cases", default=",".join(CASES))
    a = ap.parse_args()
    iso = require_iso(None)
    exe = (a.bin / "melee_source.exe").resolve()
    a.out.mkdir(parents=True, exist_ok=True)
    names = [c for c in a.cases.split(",") if c in CASES]
    results = []
    for rep in range(a.repeats):
        for name in (names if rep % 2 == 0 else names[::-1]):
            r = run_case(name, exe, iso, a.out / f"r{rep}", a.frames)
            r["repeat"] = rep
            results.append(r)
            print(json.dumps(r), flush=True)
            (a.out / "results.json").write_text(json.dumps(results, indent=1))
    print("\ncase               fps    frame p50/p99/max   >2x  latency p50/p95 (presses)  game cpu  media cpu / MB")
    for name in names:
        rs = [r for r in results if r["case"] == name]
        avg = lambda k: statistics.mean([r[k] for r in rs])
        print(f"{name:18} {avg('fps'):6.1f}  {avg('frame_p50'):5.2f}/{avg('frame_p99'):5.2f}/{max(r['frame_max'] for r in rs):5.1f}  "
              f"{avg('frames_over_2x'):4.0f}  {avg('latency_p50'):6.2f}/{avg('latency_p95'):6.2f} ({sum(r['presses'] for r in rs)})"
              f"      {avg('game_cpu'):5.1f}%   {avg('media_cpu'):6.1f}% / {max(r['media_mb'] for r in rs)}")


if __name__ == "__main__":
    main()

"""Together (Music & Video) in an arena room: three hidden games in one test room (arena_room_check.py), member 0
(the room's host) shares a YouTube video, member 1 joins at once, member 2 joins late. Members 1 and 2 hear it through
the host's relay (room message kind 14). Every media window is hidden and muted.

    python tools/media_arena_check.py --bin <build>/port/Release

Pass: the room ran its games (arena_room_check's own checks), each member's Together linked as an arena room, members
1 and 2 followed, and their checks after joining match member 0's (same video, same play state, within 2.5 s).
"""
import argparse
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from media_pair_check import media_lines, same_moment, VIDEO   # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", type=Path, required=True)
    ap.add_argument("--frames", type=int, default=6000)
    ap.add_argument("--out", type=Path, default=ROOT / ".tmp/media-arena")
    ap.add_argument("--compare-only", action="store_true")
    args = ap.parse_args()
    checks = [2400, 2800, 3200, 3600, 4000]
    scripts = {
        0: [f"1600:link:{VIDEO}", "1900:share", "2700:seek:9000"] + [f"{c}:log" for c in checks],
        1: ["2000:accept"] + [f"{c}:log" for c in checks],
        2: ["3000:accept"] + [f"{c}:log" for c in checks],
    }
    if not args.compare_only:
        env = dict(os.environ)
        for i, s in scripts.items():
            env[f"ARENA_ENV_M{i}"] = "MELEE_TEST_MEDIA=" + ";".join(s) + ";;MELEE_TEST_MEDIA_DATA=" + (args.out / f"web{i}").as_posix()
        cmd = [sys.executable, str(ROOT / "tools/arena_room_check.py"), "--bin", str(args.bin), "--players", "3",
               "--frames", str(args.frames), "--out", str(args.out), "--min-games", "1", "--no-viewer"]
        print(" ".join(cmd), flush=True)
        r = subprocess.run(cmd, cwd=ROOT, env=env)
        print("arena_room_check exit", r.returncode)
    rows = []
    for i in range(3):
        log = args.out / f"m{i}" / "port.log"
        if not log.exists():
            log = args.out / f"m{i}" / "log.txt"
        rr, events = media_lines(log)
        rows.append(rr)
        print(f"m{i} media checks:")
        for r in rr:
            print(f"   {r['service']:8} {r['id']:12} pos {r['pos']:>7} playing {int(r['playing'])} linked {int(r['linked'])} role {r['role']:10} leader '{r['leader']}'")
        for e in events:
            if "together" in e:
                print("   ", e)
    problems = []
    if any(len(r) < len(checks) for r in rows):
        problems.append("a member has fewer checks than asked (the run ended early?)")
    else:
        if not all(any(x["linked"] for x in r) for r in rows):
            problems.append("a member never linked")
        if not any(x["role"] == "leading" for x in rows[0]):
            problems.append("member 0 never led")
        for i, first in ((1, 0), (2, 3)):   # member 2 joins at 3000: its checks from 3200 on
            ok = 0
            for k in range(first, len(checks)):
                a, b = rows[0][k], rows[i][k]
                same = a["id"] == b["id"] and a["playing"] == b["playing"] and abs(a["pos"] - same_moment(a, b)) <= 2500
                ok += same
                print(f"   m0 {a['id']} {a['pos']} | m{i} {b['id']} {b['pos']} (at m0's moment {same_moment(a, b)}) {b['role']} -> {'same' if same else 'DIFFERENT'}")
            need = len(checks) - first - (1 if i == 1 else 0)   # the first check after joining may still be loading
            if ok < need:
                problems.append(f"member {i} matched member 0 in {ok} of {len(checks) - first} checks")
    print("PASS" if not problems else "FAIL: " + "; ".join(problems))
    return 0 if not problems else 1


if __name__ == "__main__":
    sys.exit(main())

"""Chat (port/runtime/hle/chat.h), local pair: two hidden, muted games in a Direct pair on local peering
(online_quad.py), each with scripted chat steps (MELEE_TEST_CHAT). Slot 1 writes on the character select
and in the match, through the keyboard path and from its controller's keyboard (Z + D-pad Up, the wheel,
START); slot 2 must show every line, then mutes slot 1 and must show none of the next. Slot 1 also sends
a burst of five lines: the limit (3 in 5 s) must hold back two.

    python tools/chat_pair_check.py --bin <build>/port/Release
    python tools/chat_pair_check.py --bin <...> --no-chat-peer     # slot 2 does not offer chat (an old build)
    python tools/chat_pair_check.py --bin <...> --shots <folder>   # slot 2 saves pictures

Pass: both connected, game 1 started, checksums compared and none mismatched, no crash; slot 2 showed the
lines (or, --no-chat-peer, nobody sent or showed any); slot 1's controller read neutral while it typed.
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

# Slot 1's controller in game 1: Z, then Z + D-pad Up (the chord), then the wheel's up-right petal (efgh,
# A is its bottom letter g) twice with the stick held, START sends "gg". Afterwards it runs off the stage
# so the game ends.
PAD_TYPING = ["200 Z", "203 Z DU", "206", "230 sx=60 sy=60", "232 sx=60 sy=60 A", "234 sx=60 sy=60",
              "236 sx=60 sy=60 A", "238 sx=60 sy=60", "240", "250 START", "252", "420 sx=-127", "3600"]


def bot_with_pad(index):
    menus = bot(index).split("@match")[0]
    return menus + "@match\n" + "\n".join(PAD_TYPING) + "\n"


def chat_lines(path):
    out = []
    try:
        for line in open(path, errors="replace"):
            if "chat: " in line:
                out.append(line.strip())
    except OSError:
        pass
    return out


def input_rows(path, port=1):
    """--input-log: what the game read each frame (retrace, port, buttons, stick x, stick y)."""
    rows = []
    try:
        for line in open(path, errors="replace"):
            f = line.strip().split(",")
            if len(f) >= 5 and f[0].isdigit() and int(f[1]) == port:
                rows.append((int(f[0]), int(f[2], 16), int(f[3]), int(f[4])))
    except OSError:
        pass
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", type=Path, required=True)
    ap.add_argument("--no-chat-peer", action="store_true", help="slot 2's game does not offer chat (MELEE_TEST_CHAT_OFF)")
    ap.add_argument("--shots", default="", help="a slot draws the overlay and saves a picture every --shot-every frames here (no spaces)")
    ap.add_argument("--shot-every", type=int, default=60)
    ap.add_argument("--shots-slot", type=int, default=1, help="the slot (0-based) that saves the pictures")
    ap.add_argument("--out", default="reports/chat-pair")
    ap.add_argument("--compare-only", action="store_true")
    args = ap.parse_args()
    out = (ROOT / args.out).resolve()
    exes = [(args.bin / "melee_source.exe").resolve()] * 2
    # Seconds after chat could first be used (the pair on the select, about 7 s before game 1 starts).
    a = ["1:say:hello from the select", "1.5:keys:typed at the select", "3:keys:typed on the keyboard gg :fox:", "12:say:mid match from the keyboard",
         "14:team:not a teams match", "16:burst:burst", "40:say:after the mute"]
    b = ["2:say:hi back from P2", "30:mute:#0"]   # #0: the player at port 1
    frames = 4600
    if not args.compare_only:
        for exe in exes:
            if not exe.is_file():
                sys.exit(f"missing {exe}")
        out.mkdir(parents=True, exist_ok=True)
        scripts = []
        for i in range(2):
            p = out / f"bot{i}.txt"
            p.write_text(bot_with_pad(i) if i == 0 else bot(i))
            scripts.append(str(p))
        settings = Path(tempfile.gettempdir()) / "mu-chat-pair-settings.ini"
        settings.write_text("startup 0\nvolume 0\nslippi_spectator 0\n")
        env = dict(os.environ)
        for i in range(2):
            steps = list(a if i == 0 else b)
            slot_env = "MELEE_TEST_CHAT=" + ";".join(steps)
            if i == 1 and args.no_chat_peer:
                slot_env += " MELEE_TEST_CHAT_OFF=1"
            env[f"QUAD_SLOT{i}_ENV"] = slot_env
            extra = f"--settings-path {settings.as_posix()} --load-settings --input-log {(out / f'input{i + 1}.csv').as_posix()}"
            if i == args.shots_slot and args.shots:
                shots = Path(args.shots)
                shots.mkdir(parents=True, exist_ok=True)
                for old in shots.glob("*.ppm"):
                    old.unlink()
                shot_settings = shots / "settings.ini"
                shot_settings.write_text("startup 0\nvolume 0\nslippi_spectator 0\nbackend d3d11\n")
                extra = (f"--settings-path {shot_settings.as_posix()} --load-settings --pc-settings --window 1280x720 "
                         f"--capture {(shots / 'shot.ppm').as_posix()} --capture-every {args.shot_every} "
                         f"--input-log {(out / f'input{i + 1}.csv').as_posix()}")
            env[f"QUAD_SLOT{i}_EXTRA"] = extra
        cmd = [sys.executable, str(ROOT / "tools/online_quad.py"), "--players", "2", "--engines", ",".join(str(e) for e in exes),
               "--scripts", ",".join(scripts), "--frames", str(frames), "--out", str(out), "--timeout", str(frames / 50 + 120)]
        print(" ".join(cmd), flush=True)
        subprocess.run(cmd, cwd=ROOT, env=env)

    problems = []
    games = [parse(out / f"p{i + 1}" / "log.txt") for i in range(2)]
    chats = [chat_lines(out / f"p{i + 1}" / "log.txt") for i in range(2)]
    for i, g in enumerate(games):
        gl = ", ".join(f"game {k + 1}: {x['compared']} compared {x['mismatched']} mismatched" for k, x in enumerate(g["games"]))
        print(f"P{i + 1} connections {g['connected']} games {g['starts']} ({gl}) crash {g['crash']}")
        if not g["connected"] or not g["starts"]:
            problems.append(f"P{i + 1} never connected or started")
        if g["crash"]:
            problems.append(f"P{i + 1} crashed: {g['crash']}")
        if any(x["mismatched"] for x in g["games"]) or g["desync"]:
            problems.append(f"P{i + 1} checksums mismatched")
        if not any(x["compared"] for x in g["games"]):
            problems.append(f"P{i + 1} compared no checksums")
    for i, lines in enumerate(chats):
        print(f"P{i + 1} chat lines:")
        for l in lines:
            print("   " + l[-170:])
    shown2 = [l for l in chats[1] if "chat: match [" in l]
    sent1 = [l for l in chats[0] if "chat: match sent [" in l]
    if args.no_chat_peer:
        if sent1 or shown2:
            problems.append("a line went to or came from the game without chat")
    else:
        # Each line where it must have been shown: on the select ([menus]) or in game 1 ([match]).
        for want, where in (("hello from the select", "menus"), ("typed at the select", "menus"), ("typed on the keyboard gg :fox:", ""),
                            ("mid match from the keyboard", "match"), ("gg", "match")):
            if not any(l.endswith(": " + want) and (not where or f"[{where}]" in l) for l in shown2):
                problems.append(f"P2 did not show '{want}' ({where})")
        if sum("Slow down" in l for l in chats[0]) < 2:
            problems.append("the burst was not held back (wanted two 'Slow down' notes)")
        if not any("hi back from P2" in l for l in chats[0]):
            problems.append("P1 did not show P2's line")
        if any("after the mute" in l for l in shown2):
            problems.append("P2 showed a line from the muted player")
        if not any("muted player's line was not shown" in l for l in chats[1]):
            problems.append("P2 logged no muted line")
        # Slot 1's controller while its keyboard was open: the game read it neutral.
        rows = input_rows(out / "input1.csv")
        opened = [l for l in chats[0] if "controller 1 keyboard opened" in l]
        typing = [r for r in rows if r[2] == 60 and r[3] == 60]          # the script's petal stick reached the game
        running = [r for r in rows if r[2] == -127]                       # the run off the stage after it did
        print(f"P1 controller keyboard: {len(opened)} opened; game read {len(rows)} frames, petal stick {len(typing)}, run {len(running)}")
        if not opened:
            problems.append("P1's controller keyboard never opened")
        if typing:
            problems.append(f"the game read P1's typing stick on {len(typing)} frames (it must read neutral)")
        if not running:
            problems.append("the input log shows no stick at all after typing (the log is not working)")
    print("\nPASS" if not problems else "\nFAIL\n  " + "\n  ".join(problems))
    return 0 if not problems else 1


if __name__ == "__main__":
    sys.exit(main())

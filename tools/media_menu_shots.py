"""Pictures of the ways into Music & Video: the FIND page with a search's results, the Esc menu with its MUSIC &
VIDEO button, and Settings > Audio's Music & Video section. Hidden Source Port runs, no sound.

    python tools/media_menu_shots.py --bin <build>/port/Release --out reports/media-menus
"""
import argparse
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from melee_iso import require_iso   # noqa: E402

NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", type=Path, required=True)
    ap.add_argument("--out", type=Path, default=ROOT / "reports/media-menus")
    ap.add_argument("--iso")
    args = ap.parse_args()
    iso = require_iso(args.iso)
    runs = {
        "find": ({"MELEE_TEST_MEDIA": "100:link:https://www.youtube.com/watch?v=jNQXAC9IVRw;200:search:melee fox combo",
                  "MELEE_TEST_MEDIA_PANEL": "500,page=2"}, []),
        "escmenu": ({"MELEE_TEST_ESC_MENU": "1"}, []),
        "audio": ({"MELEE_TEST_SETTINGS_TAB": "1"}, ["--pc-settings-open"]),
    }
    from PIL import Image
    for name, (extra_env, extra_args) in runs.items():
        d = (args.out / name).resolve()
        d.mkdir(parents=True, exist_ok=True)
        for old in d.glob("*.ppm"):
            old.unlink()
        settings = d / "settings.ini"
        settings.write_text("startup 0\nvolume 0\nslippi_spectator 0\nbackend d3d11\n")
        env = dict(os.environ, MELEE_TEST_MEDIA_DATA=str(d / "web"), MELEE_NO_GC_ADAPTER="1", **extra_env)
        cmd = [str((args.bin / "melee_source.exe").resolve()), "--iso", str(iso), "--hidden", "--volume", "0", "--frames", "720",
               "--log-file", str(d / "port.log"), "--settings-path", str(settings), "--load-settings", "--pc-settings",
               "--window", "1920x1080", "--capture", str(d / "shot.ppm"), "--capture-every", "120"] + extra_args
        subprocess.run(cmd, cwd=ROOT, env=env, creationflags=NO_WINDOW, timeout=240, stdout=open(d / "log.txt", "w"), stderr=subprocess.STDOUT)
        shots = sorted(d.glob("*.ppm"))
        if shots:
            Image.open(shots[-1]).save(shots[-1].with_suffix(".png"))
        print(name, shots[-1].with_suffix(".png") if shots else "no pictures")


if __name__ == "__main__":
    main()

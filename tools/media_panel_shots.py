"""Pictures of the Music & Video panel: one hidden Source Port game (no sound, its media window hidden and muted)
plays a YouTube video, then opens the panel (MELEE_TEST_MEDIA_PANEL) and saves pictures; a second run opens the
on-screen keyboard. Pictures land in --out as PNG.

    python tools/media_panel_shots.py --bin <build>/port/Release --out reports/media-shots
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


def ppm_to_png(src, dst):
    from PIL import Image
    Image.open(src).save(dst)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", type=Path, required=True)
    ap.add_argument("--out", type=Path, default=ROOT / "reports/media-shots")
    ap.add_argument("--iso")
    args = ap.parse_args()
    iso = require_iso(args.iso)
    exe = (args.bin / "melee_source.exe").resolve()
    for name, panel in (("panel", "700"), ("keyboard", "700,keyboard")):
        d = (args.out / name).resolve()
        d.mkdir(parents=True, exist_ok=True)
        for old in d.glob("*.ppm"):
            old.unlink()
        settings = d / "settings.ini"
        settings.write_text("startup 0\nvolume 0\nslippi_spectator 0\nbackend d3d11\n")
        env = dict(os.environ, MELEE_TEST_MEDIA="100:link:https://www.youtube.com/watch?v=jNQXAC9IVRw;160:volume:65;600:log",
                   MELEE_TEST_MEDIA_PANEL=panel, MELEE_TEST_MEDIA_DATA=str(d / "web"), MELEE_NO_GC_ADAPTER="1")
        cmd = [str(exe), "--iso", str(iso), "--hidden", "--volume", "0", "--frames", "960", "--log-file", str(d / "port.log"),
               "--settings-path", str(settings), "--load-settings", "--pc-settings", "--window", "1920x1080",
               "--capture", str(d / "shot.ppm"), "--capture-every", "60"]
        print(name, flush=True)
        subprocess.run(cmd, cwd=ROOT, env=env, creationflags=NO_WINDOW, timeout=240,
                       stdout=open(d / "log.txt", "w"), stderr=subprocess.STDOUT)
        shots = sorted(d.glob("*.ppm"))
        for p in shots[-3:]:
            ppm_to_png(p, p.with_suffix(".png"))
        print(f"  {len(shots)} pictures, last: {shots[-1].with_suffix('.png') if shots else 'none'}")


if __name__ == "__main__":
    main()

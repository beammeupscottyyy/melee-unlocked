"""Captions, shuffle and repeat, and pictures of the player: one hidden, muted Source Port game plays a YouTube video
with captions turned on (MELEE_TEST_MEDIA), logs the caption words it reads every second, flips shuffle and repeat,
and saves pictures of the screen with Settings and its mini player open, and with the panel open.

    python tools/media_captions_check.py --bin <build>/port/Release --out reports/media-captions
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
VIDEO = "https://www.youtube.com/watch?v=jNQXAC9IVRw"   # 19 s, English captions


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", type=Path, required=True)
    ap.add_argument("--out", type=Path, default=ROOT / "reports/media-captions")
    ap.add_argument("--video", default=VIDEO)
    a = ap.parse_args()
    iso = require_iso(None)
    exe = (a.bin / "melee_source.exe").resolve()
    ok = True
    for name, panel, extra in (("captions", "", []), ("panel", "900", []), ("settings", "", ["--pc-settings-open"])):
        d = (a.out / name).resolve()
        d.mkdir(parents=True, exist_ok=True)
        for old in list(d.glob("*.ppm")) + list(d.glob("*.png")):
            old.unlink()
        (d / "settings.ini").write_text("startup 0\nvolume 0\nslippi_spectator 0\nbackend d3d11\n")
        script = f"60:captions:1;61:view:small;100:link:{a.video}"
        script += "".join(f";{f}:log" for f in range(300, 1500, 60))
        script += ";700:shuffle;701:repeat;760:log;761:repeat;820:log;821:repeat;880:log"
        env = dict(os.environ, MELEE_TEST_MEDIA=script, MELEE_TEST_MEDIA_DATA=str(d / "web"), MELEE_NO_GC_ADAPTER="1")
        if panel:
            env["MELEE_TEST_MEDIA_PANEL"] = panel
        if extra:
            env["MELEE_TEST_SETTINGS_TAB"] = "1"
        cmd = [str(exe), "--iso", str(iso), "--hidden", "--volume", "0", "--frames", "1500", "--log-file", str(d / "port.log"),
               "--settings-path", str(d / "settings.ini"), "--load-settings", "--pc-settings", "--window", "1920x1080",
               "--capture", str(d / "shot.ppm"), "--capture-every", "120"] + extra
        subprocess.run(cmd, cwd=ROOT, env=env, creationflags=NO_WINDOW, timeout=400, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
        log = (d / "port.log").read_text(errors="replace") if (d / "port.log").exists() else ""
        words = [m.group(1) for m in re.finditer(r'captions 1 "([^"]*)"', log)]
        flips = re.findall(r"media test: shuffle (\d) repeat (\d)", log)
        print(f"{name}: caption lines seen {sorted(set(w for w in words if w))}")
        print(f"{name}: shuffle/repeat over time {flips}")
        if name == "captions" and not any(words):
            ok = False
        from PIL import Image
        for p in sorted(d.glob("*.ppm")):
            Image.open(p).save(p.with_suffix(".png"))
            p.unlink()
        print(f"{name}: pictures in {d}")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()

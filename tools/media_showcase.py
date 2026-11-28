"""Pictures of every Music & Video view (owner 11-27: "screenshots of everything, easy to zoom in on"): hidden, muted
1920x1080 Source Port runs, one per scene, each with its own media.ini (the panel's saved options), something
playing, and the screen saved when the scene is ready. Picture in picture: the media window's own picture (saved
by the window, MELEE_TEST_MEDIA_FRAME) laid over the game where the window sits, at its size.

    python tools/media_showcase.py --bin <build>/port/Release --out reports/showcase
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from melee_iso import require_iso   # noqa: E402

from PIL import Image

TRACK = "https://open.spotify.com/track/0VjIjW4GlUZAMYd2vXMi3b"          # Blinding Lights (album art)
YT = "https://www.youtube.com/watch?v=aqz-KE-bpKQ"                       # Big Buck Bunny
SONG = "https://www.youtube.com/watch?v=dQw4w9WgXcQ"                     # music video with lyrics
EP_VIDEO = "https://open.spotify.com/episode/5CI7dWMxgkJgvX6cGAs1EA"     # a Spotify video podcast
LIST = "https://www.youtube.com/playlist?list=PLFgquLnL59alCl_2TQvOiD5Vgm1hCaGSI"

BASE = {"volume": 60, "duck": 1, "view": 0, "source": 0, "toast": 0, "overlay": 0, "overlay_corner": 3, "settings_mini": 1,
        "animated": 1, "panel_size2": 2, "background": 2, "quality": 0, "captions": 0, "lyrics": 0, "caption_size": 1, "caption_top": 0}

# name: (description, media.ini changes, MELEE_TEST_MEDIA script, extra env, extra args, capture frame, pip)
SCENES = {
    "01_track_mini_player_bottom_right": ("A song with its album art: the on-screen mini player, bottom right",
        {"overlay": 1, "overlay_corner": 3}, f"60:link:{TRACK}", {}, [], 1100, False),
    "02_track_big_art_bottom_right": ("The same song: the big album-art card, bottom right",
        {"overlay": 2, "overlay_corner": 3}, f"60:link:{TRACK}", {}, [], 1100, False),
    "03_clean_no_overlay": ("Clean: music playing, nothing on screen (on-screen player off)",
        {"overlay": 0}, f"60:link:{TRACK}", {}, [], 1100, False),
    "04_f3_now_fluid_background": ("F3 panel, NOW page, Fluid background (Apple-style moving colours)",
        {"background": 2}, f"60:link:{TRACK}", {"MELEE_TEST_MEDIA_PANEL": "700,page=0"}, [], 1100, False),
    "05_f3_now_art_background": ("F3 panel, NOW page, Art background",
        {"background": 1}, f"60:link:{TRACK}", {"MELEE_TEST_MEDIA_PANEL": "700,page=0"}, [], 1100, False),
    "06_f3_now_no_background": ("F3 panel, NOW page, background Off (minimal)",
        {"background": 0}, f"60:link:{TRACK}", {"MELEE_TEST_MEDIA_PANEL": "700,page=0"}, [], 1100, False),
    "07_f3_now_small_size": ("F3 panel at the Small size",
        {"panel_size2": 0}, f"60:link:{TRACK}", {"MELEE_TEST_MEDIA_PANEL": "700,page=0"}, [], 1100, False),
    "08_f3_up_next_queue": ("F3 panel, UP NEXT: a playlist in the queue",
        {}, f"60:link:{LIST}", {"MELEE_TEST_MEDIA_PANEL": "900,page=1"}, [], 1300, False),
    "09_f3_find_search": ("F3 panel, FIND: search results",
        {}, "60:search:melee fox combo", {"MELEE_TEST_MEDIA_PANEL": "900,page=2"}, [], 1300, False),
    "10_f3_find_keyboard": ("F3 panel, FIND: the on-screen keyboard (controller typing)",
        {}, f"60:link:{TRACK}", {"MELEE_TEST_MEDIA_PANEL": "700,keyboard"}, [], 1000, False),
    "11_f3_together": ("F3 panel, TOGETHER page (listen with friends)",
        {}, f"60:link:{TRACK}", {"MELEE_TEST_MEDIA_PANEL": "700,page=3"}, [], 1000, False),
    "12_settings_audio_mini_player": ("Settings > Audio: the Music & Video options and the mini player",
        {}, f"60:link:{TRACK}", {"MELEE_TEST_SETTINGS_TAB": "1"}, ["--pc-settings-open"], 1100, False),
    "13_esc_menu_music_button": ("The Esc menu with the MUSIC & VIDEO button",
        {}, f"60:link:{TRACK}", {"MELEE_TEST_ESC_MENU": "1"}, [], 900, False),
    "14_youtube_pip_small_no_browser": ("YouTube picture in picture, small, played with no browser (Windows decodes it)",
        {"view": 1, "quality": 0}, f"40:view:small;60:link:{YT}", {}, [], 1300, True),
    "15_youtube_pip_big_no_browser": ("YouTube picture in picture, big",
        {"view": 2}, f"40:view:big;60:link:{YT}", {}, [], 1300, True),
    "16_spotify_video_podcast_pip": ("Spotify video podcast in picture in picture (Spotify's own player: DRM)",
        {"view": 1}, f"40:view:small;60:link:{EP_VIDEO}", {}, [], 1500, True),
    "17_captions": ("YouTube captions (optional, Medium, bottom)",
        {"captions": 1, "view": 0}, "40:captions:1;41:view:audio;60:link:https://www.youtube.com/watch?v=jNQXAC9IVRw", {}, [], 720, False),
    "18_lyrics": ("Synced lyrics (optional): the line sung now, the next one under it",
        {"lyrics": 1, "view": 0}, f"40:lyrics:1;41:view:audio;60:link:{SONG}", {}, [], 2100, False),
}


def ini_text(changes):
    d = dict(BASE); d.update(changes)
    return "".join(f"{k} {v}\n" for k, v in d.items())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", type=Path, required=True)
    ap.add_argument("--out", type=Path, default=ROOT / "reports/showcase")
    ap.add_argument("--only", default="")
    a = ap.parse_args()
    iso = require_iso(None)
    exe = (a.bin / "melee_source.exe").resolve()
    ini = a.bin / "User" / "media.ini"
    ini.parent.mkdir(exist_ok=True)
    saved = ini.read_text() if ini.exists() else None
    a.out.mkdir(parents=True, exist_ok=True)
    made = []
    try:
        for name, (desc, changes, script, extra_env, extra_args, frame, pip) in SCENES.items():
            if a.only and a.only not in name:
                continue
            d = (a.out / "runs" / name).resolve()
            shutil.rmtree(d, ignore_errors=True)
            d.mkdir(parents=True)
            ini.write_text(ini_text(changes))
            (d / "settings.ini").write_text("startup 0\nvolume 0\nslippi_spectator 0\nbackend d3d11\n")
            env = dict(os.environ, MELEE_NO_GC_ADAPTER="1", MELEE_TEST_MEDIA=script + f";{frame - 20}:log",
                       MELEE_TEST_MEDIA_DATA=str(d / "web"), MELEE_TEST_MEDIA_FRAME=str(d / "pip.bmp"), **extra_env)
            cmd = [str(exe), "--iso", str(iso), "--hidden", "--volume", "0", "--frames", str(frame + 5), "--log-file", str(d / "port.log"),
                   "--settings-path", str(d / "settings.ini"), "--load-settings", "--pc-settings", "--window", "1920x1080",
                   "--capture", str(d / "shot.ppm"), "--capture-every", str(frame)] + extra_args
            subprocess.run(cmd, cwd=ROOT, env=env, creationflags=0x08000000, timeout=600, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
            shots = sorted(d.glob("shot_*.ppm"))
            if not shots:
                print(name, "NO PICTURE"); continue
            img = Image.open(shots[-1]).convert("RGB")
            if pip:
                # the window's own picture (native: pip.bmp, browser: pip.bmp.web.png) where it sits, at its size
                log = (d / "web" / "media_window.log").read_text(errors="replace") if (d / "web" / "media_window.log").exists() else ""
                sizes = re.findall(r"mode (?:mini|big) at -?\d+,-?\d+ (\d+)x(\d+)", log)
                src = d / "pip.bmp" if (d / "pip.bmp").exists() else d / "pip.bmp.web.png"
                if src.exists() and sizes:
                    w, h = map(int, sizes[-1])
                    p = Image.open(src).convert("RGB").resize((w, h), Image.LANCZOS)
                    m = 24
                    img.paste(p, (img.width - w - m, img.height - h - m))
                else:
                    print(name, "no picture-in-picture frame", src.exists(), sizes)
            out = a.out / f"{name}.png"
            img.save(out, optimize=True)
            made.append((out, desc))
            print(name, "->", out, flush=True)
    finally:
        if saved is None: ini.unlink(missing_ok=True)
        else: ini.write_text(saved)
    (a.out / "index.txt").write_text("".join(f"{p.name}\t{dsc}\n" for p, dsc in made))


if __name__ == "__main__":
    main()

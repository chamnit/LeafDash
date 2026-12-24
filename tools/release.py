#!/usr/bin/env python3
"""Build LeafDash and make the files people flash.

    python3 tools/release.py                  # every board
    python3 tools/release.py crowpanel213     # one board

For each board this writes two files to release/:
  leafdash-<board>-full.bin    everything, written at 0x0. Use it the first time,
                               or from a web flasher. Clears settings, keeps trips.
  leafdash-<board>-update.bin  the app only, written at the app address (printed
                               below). Keeps settings and trips.

Needs PlatformIO (pio) and esptool (pip install esptool, or brew install esptool).
"""
import json
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "release")
BOARDS = ["crowpanel213", "esp32dev", "waveshare_c6"]
CHIP = {"crowpanel213": "esp32s3", "esp32dev": "esp32", "waveshare_c6": "esp32c6"}


def run(cmd, **kw):
    print("$ " + " ".join(cmd), flush=True)
    return subprocess.run(cmd, cwd=ROOT, check=True, **kw)


def esptool_cmd():
    """esptool on PATH, else as a Python module. Returns (command, major version)."""
    tries = [[shutil.which("esptool")], [shutil.which("esptool.py")],
             [sys.executable, "-m", "esptool"]]
    for cmd in tries:
        if not cmd[0]:
            continue
        try:
            out = subprocess.run(cmd + ["version"], capture_output=True, text=True)
        except OSError:
            continue
        lines = [l for l in out.stdout.split() if l[:1].isdigit()]
        if out.returncode == 0 and lines:
            return cmd, int(lines[-1].split(".")[0])
    sys.exit("esptool not found. Install it with: pip install esptool")


def metadata(env):
    out = subprocess.run(["pio", "project", "metadata", "-e", env, "--json-output"],
                         cwd=ROOT, check=True, capture_output=True, text=True).stdout
    return json.loads(out[out.index("{"):])[env]


def release(env, esptool, major):
    run(["pio", "run", "-e", env])
    extra = metadata(env)["extra"]
    app = os.path.join(ROOT, ".pio", "build", env, "firmware.bin")
    app_at = extra["application_offset"]
    parts = []
    for img in extra["flash_images"]:
        parts += [img["offset"], img["path"]]
    parts += [app_at, app]

    full = os.path.join(OUT, f"leafdash-{env}-full.bin")
    update = os.path.join(OUT, f"leafdash-{env}-update.bin")
    # esptool 5 renamed merge_bin/--flash_mode to merge-bin/--flash-mode.
    d = "-" if major >= 5 else "_"
    run(esptool + ["--chip", CHIP[env], f"merge{d}bin", "-o", full,
                   f"--flash{d}mode", "keep", f"--flash{d}freq", "keep",
                   f"--flash{d}size", "keep"] + parts, capture_output=True)
    shutil.copyfile(app, update)
    return full, update, app_at


def main():
    envs = sys.argv[1:] or BOARDS
    bad = [e for e in envs if e not in BOARDS]
    if bad:
        sys.exit(f"unknown board {bad[0]}; choose from {', '.join(BOARDS)}")
    esptool, major = esptool_cmd()
    os.makedirs(OUT, exist_ok=True)
    done = [(env,) + release(env, esptool, major) for env in envs]

    print("\nDone. Files in release/:")
    for env, full, update, app_at in done:
        kb = lambda p: f"{os.path.getsize(p) // 1024} KB"
        print(f"  {os.path.basename(full):34} {kb(full):>8}  write at 0x0 (first install, clears settings)")
        print(f"  {os.path.basename(update):34} {kb(update):>8}  write at {app_at} (update, keeps settings)")
    print("\nFlash from Chrome or Edge: https://espressif.github.io/esptool-js/")
    print("Change the address: that page fills in 0x1000, which is wrong for these files.")


if __name__ == "__main__":
    main()

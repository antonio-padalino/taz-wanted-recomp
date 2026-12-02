"""Sandboxed test run of build/taz.exe that never touches the player's save or settings.

The game's C: drive is replaced by build/testc: hard links to game/c_drive (made once), except
the files the game writes (TazWanted.sav, taz.dat), which are private copies, refreshed from the
real ones on every run unless --keep-save. settings.ini is replaced by build/test_settings.ini.

Usage: python tools/test_run.py SECONDS [--res 1920x1080] [--keep-save] [section.key=value ...] [ENV=value ...]
  e.g. tools/test_run.py 110 --res 1920x1080 graphics.msaa=8 RECOMP_SCREENSHOT=300 \\
           RECOMP_KEYS=1300:RETURN,1600:RETURN,1900:RETURN,2200:RETURN,2500:RETURN,2800:RETURN
The log goes to build/test_run.log; screenshots to build/shots (cleared first).
"""
import argparse
import os
import shutil
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# launcher/launcher.c CONTROLLER_MAP: [0x12] joystick input count, [0x14..0x21] = input + 1 for
# buttons (A B X Y LB RB Back Start LS RS LT RT ...), 0x21 + axis for axes (X Y Rx Ry)
PAD_MAP = [0x21, 0x21, 0x22, 0x22, 1, 3, 11, 2, 4, 12, 0x24, 0x24, 8, 7]
PAD_KEYS = [0xCB, 0xCD, 0xC8, 0xD0, 0x2E, 0x21, 0x2D, 0x13, 0x20, 0x2F, 0x12, 0x14, 0x19, 0x39]


def pad_block(n):
    """taz.dat player block for virtual controller n (runtime/xpad.c GUID)."""
    b = bytearray(0x90)
    struct.pack_into("<IHH8B", b, 0, 0x7A2D5450, 0x4144, 0x4D50, 0x58, 0x49, 0x4E, 0x50, 0x55, 0x54, 0, 1 + n)
    struct.pack_into("<I", b, 4 * 0x12, 0x27)
    for i, k in enumerate(PAD_KEYS):
        struct.pack_into("<I", b, 4 * (4 + i), 0x27 + k)
    for i, v in enumerate(PAD_MAP):
        struct.pack_into("<I", b, 4 * (0x14 + i), v)
    return bytes(b)


REAL_C = os.path.join(ROOT, "game", "c_drive")
TEST_C = os.path.join(ROOT, "build", "testc")
WRITTEN = ["TazWanted.sav", "taz.dat"]          # files under C:\TazWanted the game writes


def make_sandbox(keep_save):
    if not os.path.isdir(TEST_C):
        for d, _, files in os.walk(REAL_C):
            out = os.path.join(TEST_C, os.path.relpath(d, REAL_C))
            os.makedirs(out, exist_ok=True)
            for f in files:
                if f not in WRITTEN:
                    os.link(os.path.join(d, f), os.path.join(out, f))
    for f in WRITTEN:
        src, dst = os.path.join(REAL_C, "TazWanted", f), os.path.join(TEST_C, "TazWanted", f)
        if os.path.exists(dst) and os.stat(dst).st_nlink > 1:
            os.remove(dst)                      # never write through a hard link to the real file
        if os.path.exists(src) and not (keep_save and os.path.exists(dst)):
            shutil.copyfile(src, dst)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("seconds", type=int)
    ap.add_argument("--res", help="WIDTHxHEIGHT written into the sandbox taz.dat")
    ap.add_argument("--pad", action="store_true",
                    help="player 1 on virtual controller 1 (same mapping as the launcher; drive it with RECOMP_PAD)")
    ap.add_argument("--keep-save", action="store_true", help="keep the sandbox save from the last run")
    ap.add_argument("--exe", default=os.path.join(ROOT, "build", "taz.exe"), help="runtime to test (e.g. play/taz.exe)")
    ap.add_argument("assign", nargs="*", help="section.key=value (settings.ini) or ENV=value")
    a = ap.parse_args()

    make_sandbox(a.keep_save)
    env = dict(os.environ)
    settings = {"display": {"mode": "windowed", "fps": "60"}}
    for kv in a.assign:
        k, v = kv.split("=", 1)
        if "." in k:
            s, key = k.split(".", 1)
            settings.setdefault(s, {})[key] = v
        else:
            env[k] = v
    ini = os.path.join(ROOT, "build", "test_settings.ini")
    with open(ini, "w") as f:
        for s, kv in settings.items():
            f.write(f"[{s}]\n" + "".join(f"{k}={v}\n" for k, v in kv.items()))
    env["RECOMP_SETTINGS"] = ini
    env["RECOMP_C_ROOT"] = TEST_C

    if a.res:
        w, h = map(int, a.res.lower().split("x"))
        dat = os.path.join(TEST_C, "TazWanted", "taz.dat")
        d = bytearray(open(dat, "rb").read())
        struct.pack_into("<II", d, 0x24, w, h)
        open(dat, "wb").write(d)

    dat = os.path.join(TEST_C, "TazWanted", "taz.dat")
    d = bytearray(open(dat, "rb").read())
    if a.pad:
        d[0x48:0x48 + 0x90] = pad_block(0)
    else:
        d[0x48:0x58] = bytes([255]) * 16                    # default keyboard controls
    open(dat, "wb").write(d)

    shutil.rmtree(os.path.join(ROOT, "build", "shots"), ignore_errors=True)
    with open(os.path.join(ROOT, "build", "test_run.log"), "w") as log:
        p = subprocess.Popen([os.path.abspath(a.exe), os.path.join(ROOT, "game", "disc_files", "TAZ.EXE")],
                             cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT)
        try:
            p.wait(a.seconds)
            print("exited", p.returncode)
            sys.exit(0 if p.returncode == 0 else 1)
        except subprocess.TimeoutExpired:
            p.kill()
            print("still running after", a.seconds, "s (killed)")


if __name__ == "__main__":
    main()

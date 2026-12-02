"""Recreate the installed game layout (what setup.exe would produce) from unshield's output.

Files are hard-linked, so no extra disk space is used.

Usage: python tools/make_install.py [--src game/installed] [--dst game/c_drive/TazWanted]
"""

import argparse
import os
import shutil
import struct

# InstallShield file group -> folder inside the install directory
GROUPS = {
    "Executables": "",
    "Root_Files_(DLL's)": "",
    "Install_Extras": "",
    "Paks": "Paks",
    "Videos": "Videos",
}


def link(src, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    if os.path.exists(dst):
        return
    try:
        os.link(src, dst)
    except OSError:
        shutil.copy2(src, dst)


def default_taz_dat(draw_distance=300, language=0):
    """The settings file config.exe writes (0x16C bytes), as read by TAZ.EXE at 0x4A1970.

    Without it the game runs with a draw distance of 0, which makes fog cover everything.
    Field meanings come from the reader; unknown fields stay zero like a fresh config.
    """
    d = bytearray(0x16C)
    struct.pack_into("<f", d, 0x00, 18.0)            # version the game expects
    # 0x04 GUID: sound device (zero = default)
    # 0x14 GUID: display device. Must be non-zero or the game ignores the display settings
    #            (including draw distance); an unknown GUID makes it fall back to the default adapter.
    d[0x14:0x24] = bytes.fromhex("5441ba5a5a5d4e1f9b0e3c0de7a2d001")
    struct.pack_into("<4I", d, 0x24, 640, 480, 32, 32)  # width, height, depth bits, colour bits
    struct.pack_into("<I", d, 0x34, 0)               # 0 = use the resolution above (flag 0x20 clear)
    struct.pack_into("<I", d, 0x44, draw_distance)   # x250 = distance, clamped to 10000..75000
    # 0x48, 0xD8: player 1/2 controls, 0x90 bytes each, starting with an input-device GUID.
    # All-FF means "default controls" (TAZ.EXE 0x48AB10 compares with 0x63F9F0); a zero GUID
    # would select a custom keyboard mapping from the (empty) rest of the block: no keys at all.
    d[0x48:0x58] = b"\xff" * 16
    d[0xD8:0xE8] = b"\xff" * 16
    # 0x38 Cartoon Lighting, 0x3C Cartoon Outlines (non-zero = on; TAZ.EXE keeps the inverse in
    # bits 0/1 of 0x6F4B00), 0x40 Compatibility Mode for Voodoo cards (0 = off).
    struct.pack_into("<III", d, 0x38, 1, 1, 0)
    struct.pack_into("<I", d, 0x168, language)       # 0 UK English (sounds *_uk.pc), 1..4 others
    return bytes(d)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", default="game/installed")
    ap.add_argument("--dst", default="game/c_drive/TazWanted")
    ap.add_argument("--disc", default="game/disc_files")
    args = ap.parse_args()

    count = 0
    # TAZ.EXE is not in the cabinets: the installer copies it from the CD root
    link(os.path.join(args.disc, "TAZ.EXE"), os.path.join(args.dst, "TAZ.EXE"))
    count += 1
    for group, sub in GROUPS.items():
        root = os.path.join(args.src, group)
        for dirpath, _, files in os.walk(root):
            rel = os.path.relpath(dirpath, root)
            for f in files:
                link(os.path.join(dirpath, f), os.path.normpath(os.path.join(args.dst, sub, rel, f)))
                count += 1
    print(f"{count} files linked into {args.dst}")

    dat = os.path.join(args.dst, "taz.dat")
    if not os.path.exists(dat):
        with open(dat, "wb") as f:
            f.write(default_taz_dat())
        print(f"wrote default settings to {dat} (what config.exe would create)")


if __name__ == "__main__":
    main()

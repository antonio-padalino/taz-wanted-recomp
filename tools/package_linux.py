"""Assemble a self-contained Linux folder (e.g. for the Steam Deck) from a Linux build.

    python3 tools/package_linux.py --build BUILD_DIR --dxvk DXVK_NATIVE_PREFIX --out OUT_DIR [--with-game]
                                   [--deck] [--icon ICON]

OUT_DIR gets:
    taz              the runtime (RPATH $ORIGIN/lib)
    lib/             libdxvk_d3d8.so.0 + libdxvk_d3d9.so.0 (DXVK-native)
    launcher         controller-friendly menu: play, settings (launcher/deck_launcher.c)
    fonts/           the launcher's fonts (assets/fonts, Lilita One + Varela Round, OFL)
    taz.sh           opens the launcher from its own folder (--play skips it)
    add_to_steam.sh  adds the folder, wherever it is, to Steam as a non-Steam game
    settings.ini     your settings.ini with --settings (all the enhancements as on Windows),
                     else only if missing: borderless + vsync
    Taz Wanted.desktop  for Steam's "Add a Non-Steam Game" (steamos-add-to-steam) and app menus
    icon.bmp/.png    window and Steam icon (needs Pillow; ICON defaults to local/icon.ico,
                     then assets/taz_icon.ico)
    game/            with --with-game: your installed game (game/c_drive + game/disc_files),
                     without the save, which stays yours to copy if you want it there, and
                     game/launcher (the launcher's upscaled picture, tools/launcher_art.py)
    game/textures/hd with --hd-textures: the HD texture replacements
--deck sets taz.dat (the game's own settings, copied from game/c_drive) to 1280x800 and player 1
to the first controller, the same mapping the Windows launcher writes.
"""
import argparse
import os
import shutil
import stat
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))

RUN_SH = """#!/bin/sh
# Taz: ReWanted (Taz: Wanted, recompiled) - opens the launcher (play, settings), which starts the game;
# --play (e.g. as a Steam launch option) skips the menu.
# The game's log goes to last_run.log, the launcher's to launcher.log.
cd "$(dirname "$(readlink -f "$0")")" || exit 1
exec ./launcher "$@" 2> launcher.log
"""

DESKTOP = """[Desktop Entry]
Type=Application
Name=Taz: ReWanted
Comment=Taz: Wanted (2002), natively recompiled for Linux
Exec={dir}/taz.sh
Path={dir}
Icon={dir}/icon.png
Terminal=false
Categories=Game;
"""

ADD_TO_STEAM_SH = """#!/bin/sh
# Adds Taz: ReWanted to Steam as a non-Steam game, from wherever this folder is now.
# Run it once after copying the folder to its final place (Steam must be running).
cd "$(dirname "$(readlink -f "$0")")" || exit 1
D=$(pwd)
cat > "Taz Wanted.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=Taz: ReWanted
Comment=Taz: Wanted (2002), natively recompiled for Linux
Exec=$D/taz.sh
Path=$D
Icon=$D/icon.png
Terminal=false
Categories=Game;
EOF
chmod +x "Taz Wanted.desktop"
if command -v steamos-add-to-steam >/dev/null 2>&1; then
    steamos-add-to-steam "$D/Taz Wanted.desktop" && echo "Added to Steam: look for Taz: ReWanted in your library."
else
    echo "In Steam: Games > Add a Non-Steam Game to My Library > Browse, and pick:"
    echo "    $D/taz.sh"
fi
"""

DEFAULT_SETTINGS = """[display]
mode=borderless
fps=vsync
"""


def copy_tree(src, dst, skip=()):
    for d, _, files in os.walk(src):
        out = os.path.join(dst, os.path.relpath(d, src))
        os.makedirs(out, exist_ok=True)
        for f in files:
            if f in skip:
                continue
            s, t = os.path.join(d, f), os.path.join(out, f)
            if not os.path.exists(t) or os.path.getsize(t) != os.path.getsize(s) \
                    or os.path.getmtime(t) < os.path.getmtime(s):
                shutil.copy2(s, t)


def write_icons(icon, out):
    try:
        from PIL import Image
    except ImportError:
        print("Pillow not installed: no icon.bmp/icon.png")
        return
    im = Image.open(icon)
    if hasattr(im, "ico"):
        im = im.ico.getimage(max(im.ico.sizes()))
    im = im.convert("RGBA")
    im.resize((256, 256)).save(os.path.join(out, "icon.png"))
    im.resize((64, 64)).save(os.path.join(out, "icon.bmp"))       # SDL_LoadBMP: 32-bit with alpha


def deck_taz_dat(out):
    from test_run import pad_block
    dat = os.path.join(out, "game", "c_drive", "TazWanted", "taz.dat")
    if not os.path.exists(dat):
        print("no taz.dat in the package: --deck skipped")
        return
    d = bytearray(open(dat, "rb").read())
    struct.pack_into("<II", d, 0x24, 1280, 800)
    d[0x48:0x48 + 0x90] = pad_block(0)
    open(dat, "wb").write(d)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", required=True, help="Linux build directory (contains taz)")
    ap.add_argument("--dxvk", required=True, help="DXVK-native prefix (contains lib/libdxvk_d3d8.so.0)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--with-game", action="store_true", help="copy game/c_drive and game/disc_files")
    ap.add_argument("--deck", action="store_true", help="taz.dat for the Steam Deck (1280x800, controller)")
    ap.add_argument("--hd-textures", action="store_true", help="copy game/textures/hd")
    ap.add_argument("--settings", help="settings.ini to install (e.g. your own, with all the enhancements)")
    ap.add_argument("--install-dir", help="where the folder will live on the target (for the .desktop file; "
                    "default: OUT_DIR)")
    ap.add_argument("--icon", help="icon file (.ico/.png)")
    a = ap.parse_args()

    out = a.out
    os.makedirs(os.path.join(out, "lib"), exist_ok=True)
    shutil.copy2(os.path.join(a.build, "taz"), os.path.join(out, "taz"))
    shutil.copy2(os.path.join(a.build, "launcher"), os.path.join(out, "launcher"))
    for lib in ("libdxvk_d3d8.so.0", "libdxvk_d3d9.so.0"):
        shutil.copyfile(os.path.realpath(os.path.join(a.dxvk, "lib", lib)), os.path.join(out, "lib", lib))
    os.makedirs(os.path.join(out, "fonts"), exist_ok=True)
    for f in os.listdir(os.path.join(ROOT, "assets", "fonts")):
        if f.endswith((".otf", ".ttf", ".txt")):
            shutil.copy2(os.path.join(ROOT, "assets", "fonts", f), os.path.join(out, "fonts", f))
    with open(os.path.join(out, "taz.sh"), "w", newline="\n") as f:
        f.write(RUN_SH)
    with open(os.path.join(out, "add_to_steam.sh"), "w", newline="\n") as f:
        f.write(ADD_TO_STEAM_SH)
    for exe in ("taz", "launcher", "taz.sh", "add_to_steam.sh"):
        p = os.path.join(out, exe)
        os.chmod(p, os.stat(p).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    ini = os.path.join(out, "settings.ini")
    if a.settings:
        with open(a.settings) as f, open(ini, "w", newline="\n") as o:
            o.write(f.read())
    elif not os.path.exists(ini):
        with open(ini, "w", newline="\n") as f:
            f.write(DEFAULT_SETTINGS)
    desktop = os.path.join(out, "Taz Wanted.desktop")
    with open(desktop, "w", newline="\n") as f:
        f.write(DESKTOP.format(dir=(a.install_dir or os.path.abspath(out)).rstrip("/")))
    os.chmod(desktop, os.stat(desktop).st_mode | stat.S_IXUSR)

    icon = a.icon
    if not icon:
        for cand in (os.path.join(ROOT, "local", "icon.ico"), os.path.join(ROOT, "assets", "taz_icon.ico")):
            if os.path.exists(cand):
                icon = cand
                break
    if icon:
        write_icons(icon, out)

    if a.with_game:
        copy_tree(os.path.join(ROOT, "game", "disc_files"), os.path.join(out, "game", "disc_files"))
        copy_tree(os.path.join(ROOT, "game", "c_drive"), os.path.join(out, "game", "c_drive"),
                  skip=("TazWanted.sav",))
        if os.path.isdir(os.path.join(ROOT, "game", "launcher")):      # tools/launcher_art.py
            copy_tree(os.path.join(ROOT, "game", "launcher"), os.path.join(out, "game", "launcher"))
    if a.hd_textures:
        copy_tree(os.path.join(ROOT, "game", "textures", "hd"), os.path.join(out, "game", "textures", "hd"))
    if a.deck:
        deck_taz_dat(out)
    print("packaged", os.path.abspath(out))


if __name__ == "__main__":
    main()

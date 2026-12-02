"""One-command setup: from your own Taz: Wanted disc to a playable recompiled game.

    python setup_game.py --disc PATH [--shortcut]

PATH is your disc: a raw image (.bin or its .cue), a plain .iso, or a folder with the disc's
files (the mounted CD drive, e.g. E:\\). Nothing from the game is downloaded or shipped; the
disc is the only source of game code and data.

Steps (each one is skipped when its output already exists; --clean redoes them all):
  1. Python environment  .venv with requirements.txt
  2. disc files          game/disc_files              (tools/iso_list.py, or a copy)
  3. installer           game/installed               (unshield; built from source if missing)
  4. installed layout    game/c_drive/TazWanted       (tools/make_install.py; your save lives here,
                                                       --clean never touches it)
  5. analysis            analysis/cfg.json, analysis/binkw32/cfg.json   (tools/analyze.py)
  6. lifting             gen/*.c                      (tools/lift.py)
  7. build               build/taz.exe, build/launcher.exe   (CMake + Ninja, MSYS2 UCRT64)
  8. DXVK               third_party/dxvk              (Direct3D 8/9 on Vulkan)
  9. publish             play/                        (tools/publish_build.py)
Then start play/launcher.exe (--shortcut also puts it on the Desktop).

Needs Python 3.10+ and MSYS2 (https://www.msys2.org) with, from an MSYS2 shell:
    pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja \\
              mingw-w64-ucrt-x86_64-zlib mingw-w64-ucrt-x86_64-libiconv
Downloads (from GitHub, into third_party/dl): DXVK 3.1.1, and unshield 1.6.2's source if no
unshield is installed.

HD textures are a separate, optional step (tools/hd_textures.py, see the README).
"""

import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tarfile
import urllib.request

ROOT = os.path.dirname(os.path.abspath(__file__))
TAZ_EXE_SHA1 = "b457b871037b0132f3dbe6c714619f3819433c65"     # the version the seeds were made for
DXVK = ("dxvk-3.1.1", "https://github.com/doitsujin/dxvk/releases/download/v3.1.1/dxvk-3.1.1.tar.gz")
UNSHIELD = ("unshield-1.6.2", "https://github.com/twogood/unshield/archive/refs/tags/1.6.2.tar.gz")


def p(*parts):
    return os.path.join(ROOT, *parts)


def step(n, text):
    print(f"\n[{n}/9] {text}", flush=True)


def run(cmd, env=None, cwd=ROOT):
    print("  > " + " ".join(f'"{c}"' if " " in c else c for c in cmd), flush=True)
    # Windows looks programs up on this process's PATH, not env's: resolve against env's
    exe = shutil.which(cmd[0], path=(env or os.environ).get("PATH")) or cmd[0]
    r = subprocess.run([exe] + cmd[1:], cwd=cwd, env=env)
    if r.returncode:
        sys.exit(f"\nfailed (exit code {r.returncode}): {' '.join(cmd)}")


def download(url, name):
    path = p("third_party", "dl", name)
    if not os.path.exists(path):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        print(f"  downloading {url}", flush=True)
        req = urllib.request.Request(url, headers={"User-Agent": "taz-wanted-recomp-setup"})
        with urllib.request.urlopen(req) as r, open(path + ".part", "wb") as f:
            shutil.copyfileobj(r, f)
        os.replace(path + ".part", path)
    return path


def extract(archive, dest):
    with tarfile.open(archive) as t:
        t.extractall(dest, filter="data")


def sha1(path):
    h = hashlib.sha1()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def msys2():
    """MSYS2's UCRT64 bin folder (gcc, cmake, ninja); exits with instructions if missing."""
    roots = [os.environ.get("MSYS2_ROOT", ""), r"C:\msys64", r"C:\tools\msys64"]
    for r in roots:
        b = os.path.join(r, "ucrt64", "bin")
        if r and all(os.path.exists(os.path.join(b, t)) for t in ("gcc.exe", "cmake.exe", "ninja.exe")):
            return b
    sys.exit("MSYS2 UCRT64 with gcc, cmake and ninja was not found (looked in C:\\msys64; set MSYS2_ROOT\n"
             "if it is elsewhere). Install MSYS2 from https://www.msys2.org, then in an MSYS2 shell:\n"
             "  pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja "
             "mingw-w64-ucrt-x86_64-zlib mingw-w64-ucrt-x86_64-libiconv")


def disc_image(path):
    """A .cue names its .bin; anything else is used as given."""
    if path.lower().endswith(".cue"):
        with open(path, errors="replace") as f:
            for line in f:
                if line.strip().upper().startswith("FILE"):
                    name = line.split('"')[1] if '"' in line else line.split()[1]
                    return os.path.join(os.path.dirname(path), name)
    return path


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--disc", help="disc image (.bin/.cue/.iso) or folder with the disc's files")
    ap.add_argument("--shortcut", action="store_true", help="put a Taz Wanted shortcut on the Desktop")
    ap.add_argument("--clean", action="store_true", help="redo every step")
    ap.add_argument("--force", action="store_true", help="continue with an unknown TAZ.EXE version")
    args = ap.parse_args()
    if sys.version_info < (3, 10):
        sys.exit("Python 3.10 or newer is needed")
    ucrt = msys2()
    env = dict(os.environ, PATH=ucrt + os.pathsep + os.environ.get("PATH", ""))
    if args.clean:
        # never game/c_drive: the save game and taz.dat live there
        for d in ("game/disc_files", "game/installed", "analysis/cfg.json", "analysis/binkw32/cfg.json",
                  "gen", "build"):
            full = p(*d.split("/"))
            if os.path.isdir(full):
                shutil.rmtree(full)
            elif os.path.exists(full):
                os.remove(full)

    step(1, "Python environment")
    py = p(".venv", "Scripts", "python.exe")
    if not os.path.exists(py):
        run([sys.executable, "-m", "venv", p(".venv")])
    run([py, "-m", "pip", "install", "-q", "--disable-pip-version-check", "-r", p("requirements.txt")])

    step(2, "disc files")
    taz = p("game", "disc_files", "TAZ.EXE")
    if not os.path.exists(taz):
        if not args.disc:
            sys.exit("give your disc with --disc (image .bin/.cue/.iso, or a folder such as E:\\)")
        src = disc_image(args.disc)
        if os.path.isdir(src):
            shutil.copytree(src, p("game", "disc_files"), dirs_exist_ok=True)
        elif os.path.isfile(src):
            run([py, "-I", p("tools", "iso_list.py"), src, "--extract", p("game", "disc_files")])
        else:
            sys.exit(f"disc not found: {src}")
        if not os.path.exists(taz):
            sys.exit("TAZ.EXE is not on that disc: is it Taz: Wanted for PC?")
    else:
        print("  already extracted")
    if sha1(taz) != TAZ_EXE_SHA1:
        msg = ("this TAZ.EXE is a different version from the one this project was made with\n"
               f"(SHA-1 {sha1(taz)}, expected {TAZ_EXE_SHA1}); the analysis seeds may not fit it.")
        if not args.force:
            sys.exit(msg + "\nRerun with --force to try anyway.")
        print("  warning: " + msg)

    step(3, "installer files (unshield)")
    if not os.path.isdir(p("game", "installed")):
        unshield = shutil.which("unshield", path=env["PATH"])
        for cand in (p("third_party", "unshield", "bin", "unshield.exe"),
                     os.path.expandvars(r"%LOCALAPPDATA%\Programs\unshield\bin\unshield.exe")):
            if not unshield and os.path.exists(cand):
                unshield = cand
        if not unshield:
            name, url = UNSHIELD
            src = p("third_party", name)
            if not os.path.isdir(src):
                extract(download(url, name + ".tar.gz"), p("third_party"))
            bdir = p("third_party", name, "build")
            run(["cmake", "-S", src, "-B", bdir, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                 "-DCMAKE_C_FLAGS=-std=gnu17", "-DBUILD_STATIC=ON", "-DUSE_OUR_OWN_MD5=ON",
                 "-DCMAKE_INSTALL_PREFIX=" + p("third_party", "unshield")], env)
            run(["cmake", "--build", bdir, "--target", "install"], env)
            unshield = p("third_party", "unshield", "bin", "unshield.exe")
        run([unshield, "-d", p("game", "installed"), "x", p("game", "disc_files", "SETUP", "DATA1.HDR")], env)
    else:
        print("  already extracted")

    step(4, "installed game layout")
    run([py, "-I", p("tools", "make_install.py")])

    step(5, "analysis (control-flow recovery)")
    if not os.path.exists(p("analysis", "cfg.json")):
        os.makedirs(p("analysis", "binkw32"), exist_ok=True)
        run([py, "-I", p("tools", "analyze.py"), taz, "--seeds", p("config", "taz_seeds.txt"),
             "--out", p("analysis", "cfg.json")])
        run([py, "-I", p("tools", "analyze.py"), p("game", "c_drive", "TazWanted", "binkw32.dll"),
             "--seeds", "none", "--out", p("analysis", "binkw32", "cfg.json")])
    else:
        print("  already done")

    step(6, "lifting x86 to C")
    run([py, "-I", p("tools", "lift.py"), taz, "--all", "--module",
         "game/c_drive/TazWanted/binkw32.dll:analysis/binkw32/cfg.json"])

    step(7, "build")
    run(["cmake", "-S", ROOT, "-B", p("build"), "-G", "Ninja"], env)
    run(["cmake", "--build", p("build")], env)

    step(8, "DXVK")
    name, url = DXVK
    if not os.path.isdir(p("third_party", "dxvk", name)):
        extract(download(url, name + ".tar.gz"), p("third_party", "dxvk"))
    else:
        print("  already there")

    step(9, "publish to play/")
    run([py, "-I", p("tools", "publish_build.py"), "built by setup_game.py"])

    if args.shortcut:
        lnk = os.path.join(os.path.expanduser("~"), "Desktop", "Taz Wanted.lnk")
        ps = ("$s = (New-Object -ComObject WScript.Shell).CreateShortcut($env:LNK); "
              "$s.TargetPath = $env:TGT; $s.WorkingDirectory = $env:DIR; $s.IconLocation = $env:ICO; $s.Save()")
        run(["powershell", "-NoProfile", "-Command", ps],
            dict(os.environ, LNK=lnk, TGT=p("play", "launcher.exe"), DIR=p("play"), ICO=p("play", "taz_icon.ico")))
        print(f"  shortcut: {lnk}")

    print("\nDone. Start the game with play\\launcher.exe" + (" or the Desktop shortcut." if args.shortcut else "."))


if __name__ == "__main__":
    main()

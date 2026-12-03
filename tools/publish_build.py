"""Publish the current build as the playable snapshot used by "Play Taz Wanted.bat".

Run only after a build has been verified playable: the launcher (and its Desktop shortcut)
always starts play/taz.exe, so work-in-progress builds in build/ never break it.

Usage: python tools/publish_build.py "short description of what is new"
"""

import datetime
import os
import shutil
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main():
    note = " ".join(sys.argv[1:]) or "(no description)"
    src = os.path.join(ROOT, "build", "taz.exe")
    if not os.path.exists(src):
        sys.exit("build/taz.exe not found - build first")
    play = os.path.join(ROOT, "play")
    os.makedirs(play, exist_ok=True)
    shutil.copy2(src, os.path.join(play, "taz.exe"))
    launcher = os.path.join(ROOT, "build", "launcher.exe")
    if os.path.exists(launcher):
        shutil.copy2(launcher, os.path.join(play, "launcher.exe"))
    icon = os.path.join(ROOT, "local", "icon.ico")           # the Desktop shortcut's icon: your own
    if not os.path.exists(icon):                              # (git-ignored) or the project's
        icon = os.path.join(ROOT, "assets", "taz_icon.ico")
    if os.path.exists(icon):
        shutil.copy2(icon, os.path.join(play, "taz_icon.ico"))

    built = datetime.datetime.fromtimestamp(os.path.getmtime(src)).strftime("%Y-%m-%d %H:%M")
    stamp = f"{datetime.datetime.now():%Y-%m-%d %H:%M}  built {built}  -  {note}\n"
    history = os.path.join(play, "BUILDS.txt")
    old = open(history).read() if os.path.exists(history) else ""
    with open(history, "w") as f:
        f.write(stamp + old)                       # newest first
    print(f"published play/taz.exe: {stamp.strip()}")


if __name__ == "__main__":
    main()

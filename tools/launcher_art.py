"""AI-upscaled art for the Linux / Steam Deck launcher, made from your own game files.

    python tools/launcher_art.py [--model realesrgan-x4plus-anime]

The launcher's logo card shows the "TAZ WANTED" picture of the original 2002 launcher
(game/disc_files/LAUNCHER/FEBG.SAR, a 24-bit BMP). It is only 145x139 pixels there, so this tool
upscales it 4x with Real-ESRGAN (third_party/realesrgan, as tools/hd_textures.py) and writes
game/launcher/logo_card.bmp, which the launcher prefers over the original. Like everything under
game/, the result is yours and stays out of the repository; tools/package_linux.py --with-game
copies game/launcher along with the game.
"""
import argparse
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ESRGAN = os.path.join(ROOT, "third_party", "realesrgan", "realesrgan-ncnn-vulkan.exe")
FEBG = os.path.join(ROOT, "game", "disc_files", "LAUNCHER", "FEBG.SAR")
OUT = os.path.join(ROOT, "game", "launcher", "logo_card.bmp")
LOGO_BOX = (352, 29, 497, 168)          # the picture inside the original's logo card


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--model", default="realesrgan-x4plus-anime")
    a = ap.parse_args()
    from PIL import Image
    if not os.path.exists(FEBG):
        sys.exit(f"not found: {FEBG} (install the game first: tools/setup_game.py)")
    if not os.path.exists(ESRGAN):
        sys.exit(f"not found: {ESRGAN} (Real-ESRGAN, see tools/hd_textures.py)")
    with tempfile.TemporaryDirectory() as tmp:
        src, up = os.path.join(tmp, "logo.png"), os.path.join(tmp, "logo_x4.png")
        Image.open(FEBG).convert("RGB").crop(LOGO_BOX).save(src)
        subprocess.run([ESRGAN, "-i", src, "-o", up, "-n", a.model, "-s", "4"], check=True,
                       cwd=os.path.dirname(ESRGAN), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        os.makedirs(os.path.dirname(OUT), exist_ok=True)
        Image.open(up).convert("RGB").save(OUT)          # 24-bit BMP: SDL_LoadBMP reads it
    print("wrote", OUT)


if __name__ == "__main__":
    main()

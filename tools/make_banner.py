"""Make docs/banner.png for the README from one of the game's own sky panoramas: the canyon
under the ringed sun (texture 270771fc0734a904, its HD upscale in game/textures/up, made by
tools/hd_textures.py). The panorama is a 512x128 texture that tiles horizontally, the same 4:1
shape as the banner: it is shown whole, rolled so the sun sits in the middle.

Usage: python -I tools/make_banner.py
"""
import numpy as np
from PIL import Image, ImageDraw

W, H = 1280, 320
SKY, SUN_X = "270771fc0734a904", 265            # the sun's x in the 512-wide original

im = Image.open(f"game/textures/up/{SKY}.png").convert("RGB").resize((W, H), Image.LANCZOS)
a = np.roll(np.asarray(im), -int(SUN_X / 512 * W - W / 2), axis=1)
img = Image.fromarray(a)
mask = Image.new("L", (W, H), 0)
ImageDraw.Draw(mask).rounded_rectangle((0, 0, W - 1, H - 1), 18, fill=255)
img.putalpha(mask)
img.save("docs/banner.png")
print("docs/banner.png")

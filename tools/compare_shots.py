"""Side-by-side / cropped comparison of two 32-bit BMP screenshots (RECOMP_SCREENSHOT output).

usage: python tools/compare_shots.py a.bmp b.bmp out.png [--crop x y w h] [--zoom N] [--scale N] [--vertical]
"""
import argparse
import struct

import numpy as np
from PIL import Image


def read_bmp(path):
    d = open(path, "rb").read()
    off = struct.unpack_from("<I", d, 10)[0]
    w, h = struct.unpack_from("<ii", d, 18)
    a = np.frombuffer(d[off:off + w * abs(h) * 4], np.uint8).reshape(abs(h), w, 4)[..., [2, 1, 0]]
    if h > 0:
        a = a[::-1]
    return Image.fromarray(np.ascontiguousarray(a))


ap = argparse.ArgumentParser()
ap.add_argument("a")
ap.add_argument("b")
ap.add_argument("out")
ap.add_argument("--crop", type=int, nargs=4)
ap.add_argument("--zoom", type=int, default=1)
ap.add_argument("--scale", type=int, default=1)
ap.add_argument("--vertical", action="store_true")
a = ap.parse_args()
ims = []
for p in (a.a, a.b):
    im = read_bmp(p)
    if a.crop:
        x, y, w, h = a.crop
        im = im.crop((x, y, x + w, y + h))
    if a.zoom > 1:
        im = im.resize((im.width * a.zoom, im.height * a.zoom), Image.NEAREST)
    if a.scale > 1:
        im = im.resize((im.width // a.scale, im.height // a.scale), Image.LANCZOS)
    ims.append(im)
w, h = ims[0].size
out = Image.new("RGB", (w, h * 2 + 8) if a.vertical else (w * 2 + 8, h), "white")
out.paste(ims[0], (0, 0))
out.paste(ims[1], (0, h + 8) if a.vertical else (w + 8, 0))
out.save(a.out)
print("wrote", a.out)

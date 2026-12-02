"""Rasterize an icon SVG into a multi-size Windows .ico (16..256 px), anti-aliased by 8x
supersampling. Handles what tools/trace_icon.py and the tile icon use: a viewBox (any origin),
filled <rect> elements (rounded with rx), and <path> elements with absolute M/L/C/Z and even-odd
fill; a clip-path that references a rect clips the path to it. Colours come from fill="#rrggbb".

usage: python tools/svg_to_ico.py in.svg out.ico [--png preview.png]
"""
import argparse
import re

import numpy as np
from PIL import Image, ImageDraw

SIZES = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]
SS = 8                                     # supersampling factor


def subpaths(d):
    """Polylines of each closed subpath; cubic segments flattened."""
    toks = re.findall(r"[MLCZ]|-?\d+(?:\.\d+)?", d)
    out, cur, pos, i = [], [], (0.0, 0.0), 0
    num = lambda k: float(toks[k])
    while i < len(toks):
        t = toks[i]
        if t == "M":
            pos = (num(i + 1), num(i + 2)); cur = [pos]; i += 3
        elif t == "L":
            pos = (num(i + 1), num(i + 2)); cur.append(pos); i += 3
        elif t == "C":
            p0 = pos
            p1, p2, p3 = (num(i + 1), num(i + 2)), (num(i + 3), num(i + 4)), (num(i + 5), num(i + 6))
            for s in np.linspace(0, 1, 17)[1:]:
                u = 1 - s
                cur.append((u**3 * p0[0] + 3 * u * u * s * p1[0] + 3 * u * s * s * p2[0] + s**3 * p3[0],
                            u**3 * p0[1] + 3 * u * u * s * p1[1] + 3 * u * s * s * p2[1] + s**3 * p3[1]))
            pos = p3; i += 7
        elif t == "Z":
            out.append(cur); i += 1
        else:
            raise ValueError("unexpected token " + t)
    return out


def attr(tag, name, default=None):
    m = re.search(rf'\s{name}="([^"]*)"', tag)
    return m.group(1) if m else default


def rgb(fill):
    return tuple(int(fill[i:i + 2], 16) for i in (1, 3, 5))


def render(svg_text, size):
    vb = [float(v) for v in re.search(r'viewBox="([^"]+)"', svg_text).group(1).split()]
    n = size * SS
    k = n / vb[2]
    tx = lambda x, y: ((x - vb[0]) * k, (y - vb[1]) * k)

    def rect_mask(tag):
        x, y, w, h = (float(attr(tag, a)) for a in ("x", "y", "width", "height"))
        m = Image.new("1", (n, n), 0)
        (x0, y0), (x1, y1) = tx(x, y), tx(x + w, y + h)
        ImageDraw.Draw(m).rounded_rectangle((x0, y0, x1 - 1, y1 - 1), radius=float(attr(tag, "rx", 0)) * k, fill=1)
        return np.asarray(m, bool)

    clips = {cid: rect_mask(rect) for cid, rect in
             re.findall(r'<clipPath id="([^"]+)">\s*(<rect[^>]*>)', svg_text)}
    body = re.sub(r"<defs>.*?</defs>", "", svg_text, flags=re.S)
    color = np.zeros((n, n, 3), np.float32)
    cover = np.zeros((n, n), np.float32)
    for tag in re.findall(r"<(?:rect|path)\b[^>]*>", body):   # painter's order
        if tag.startswith("<rect"):
            cov = rect_mask(tag)
        else:
            cov = np.zeros((n, n), bool)
            for poly in subpaths(attr(tag, "d")):            # even-odd fill = XOR of the subpaths
                m = Image.new("1", (n, n), 0)
                ImageDraw.Draw(m).polygon([tx(x, y) for x, y in poly], fill=1)
                cov ^= np.asarray(m, bool)
            clip = re.search(r"url\(#([^)]+)\)", attr(tag, "clip-path", "") or "")
            if clip:
                cov &= clips[clip.group(1)]
        color[cov] = rgb(attr(tag, "fill", "#000000"))
        cover[cov] = 1
    # downsample: average colour weighted by coverage, alpha = coverage
    cs = cover.reshape(size, SS, size, SS).sum(axis=(1, 3))
    col = (color * cover[..., None]).reshape(size, SS, size, SS, 3).sum(axis=(1, 3))
    col = np.where(cs[..., None] > 0, col / np.maximum(cs[..., None], 1e-6), 0)
    rgba = np.dstack([col, cs / (SS * SS) * 255]).round().clip(0, 255).astype(np.uint8)
    return Image.fromarray(rgba, "RGBA")


ap = argparse.ArgumentParser()
ap.add_argument("svg")
ap.add_argument("ico")
ap.add_argument("--png", help="also save the 256 px image")
a = ap.parse_args()
text = open(a.svg).read()
images = {s: render(text, s) for s in SIZES}
images[256].save(a.ico, format="ICO", sizes=[(s, s) for s in SIZES],
                 append_images=[images[s] for s in SIZES if s != 256])
if a.png:
    images[256].save(a.png)
print(f"{a.ico}: sizes {SIZES}")

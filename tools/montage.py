"""Tile RECOMP_SCREENSHOT BMPs into one contact-sheet PNG (each frame scaled down by --scale).

Usage: python tools/montage.py build/shots out.png [--scale 4] [--cols 6] [--every 1]
"""

import argparse
import glob
import os
import struct
import zlib

# 3x5 digit glyphs for frame labels
DIGITS = ["111101101101111", "010110010010111", "111001111100111", "111001111001111", "101101111001001",
          "111100111001111", "111100111101111", "111001001001001", "111101111101111", "111101111001111"]


def read_bmp(path):
    data = open(path, "rb").read()
    off = struct.unpack_from("<I", data, 10)[0]
    w, h = struct.unpack_from("<ii", data, 18)
    return w, abs(h), data[off:]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("shots")
    ap.add_argument("out")
    ap.add_argument("--scale", type=int, default=4)
    ap.add_argument("--cols", type=int, default=6)
    ap.add_argument("--every", type=int, default=1, help="use every Nth screenshot")
    args = ap.parse_args()

    files = sorted(glob.glob(os.path.join(args.shots, "frame_*.bmp")))[::args.every]
    if not files:
        raise SystemExit("no screenshots")
    w, h, _ = read_bmp(files[0])
    tw, th, s = w // args.scale, h // args.scale, args.scale
    rows = (len(files) + args.cols - 1) // args.cols
    W, H = args.cols * (tw + 2), rows * (th + 2)
    canvas = bytearray(W * H * 3)

    for n, path in enumerate(files):
        _, _, px = read_bmp(path)
        ox, oy = (n % args.cols) * (tw + 2), (n // args.cols) * (th + 2)
        for y in range(th):
            src = px[(y * s) * w * 4:]
            row = (oy + y) * W + ox
            for x in range(tw):
                p = (x * s) * 4
                canvas[(row + x) * 3:(row + x) * 3 + 3] = bytes((src[p + 2], src[p + 1], src[p]))
        label = os.path.basename(path)[6:12].lstrip("0") or "0"
        for i, ch in enumerate(label):                    # white digits, 2x size, top-left
            for gy in range(5):
                for gx in range(3):
                    if DIGITS[int(ch)][gy * 3 + gx] == "1":
                        for dy in range(2):
                            for dx in range(2):
                                q = ((oy + 2 + gy * 2 + dy) * W + ox + 2 + i * 8 + gx * 2 + dx) * 3
                                canvas[q:q + 3] = b"\xff\xff\xff"

    raw = b"".join(b"\0" + bytes(canvas[y * W * 3:(y + 1) * W * 3]) for y in range(H))

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))

    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b"")
    open(args.out, "wb").write(png)
    print(f"{len(files)} frames -> {args.out} ({W}x{H})")


if __name__ == "__main__":
    main()

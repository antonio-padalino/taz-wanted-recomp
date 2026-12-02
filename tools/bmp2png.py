"""Convert 32-bit top-down BMPs (from RECOMP_SCREENSHOT) to PNG. Usage: bmp2png.py in.bmp... outdir"""
import os
import struct
import sys
import zlib


def convert(src, dst):
    data = open(src, "rb").read()
    off = struct.unpack_from("<I", data, 10)[0]
    w, h = struct.unpack_from("<ii", data, 18)
    h = abs(h)
    rows = []
    for y in range(h):
        row = data[off + y * w * 4: off + (y + 1) * w * 4]
        rgb = bytearray(w * 3)
        rgb[0::3], rgb[1::3], rgb[2::3] = row[2::4], row[1::4], row[0::4]
        rows.append(b"\0" + bytes(rgb))
    raw = zlib.compress(b"".join(rows), 6)

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))

    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", raw) + chunk(b"IEND", b"")
    open(dst, "wb").write(png)


if __name__ == "__main__":
    *srcs, outdir = sys.argv[1:]
    os.makedirs(outdir, exist_ok=True)
    for s in srcs:
        convert(s, os.path.join(outdir, os.path.basename(s).replace(".bmp", ".png")))

"""List (and optionally extract) the ISO 9660 file system of a CD image (raw MODE1/2352 .bin or
2048-byte-sector .iso).

Read-only on the image.

Usage:
  python tools/iso_list.py <image.bin>                 list all files
  python tools/iso_list.py <image.bin> --extract <dir> extract all files into <dir>
"""

import os
import struct
import sys

RAW_SECTOR = 2352
DATA_OFFSET = 16  # MODE1: 12 sync + 4 header bytes precede the 2048 user-data bytes
DATA_SIZE = 2048


class Image:
    def __init__(self, path):
        self.f = open(path, "rb")
        # raw MODE1/2352 (.bin) or plain 2048-byte sectors (.iso): find the volume descriptor
        self.sector, self.offset = RAW_SECTOR, DATA_OFFSET
        self.f.seek(16 * RAW_SECTOR + DATA_OFFSET + 1)
        if self.f.read(5) != b"CD001":
            self.sector, self.offset = DATA_SIZE, 0

    def read(self, lba, length):
        out = bytearray()
        while len(out) < length:
            self.f.seek(lba * self.sector + self.offset)
            out += self.f.read(DATA_SIZE)
            lba += 1
        return bytes(out[:length])


def walk(img, lba, size, prefix=""):
    data = img.read(lba, size)
    pos = 0
    while pos < len(data):
        rec_len = data[pos]
        if rec_len == 0:  # records never cross a sector boundary; skip padding
            pos = (pos // DATA_SIZE + 1) * DATA_SIZE
            continue
        ext_lba = struct.unpack_from("<I", data, pos + 2)[0]
        ext_size = struct.unpack_from("<I", data, pos + 10)[0]
        flags = data[pos + 25]
        name_len = data[pos + 32]
        name = data[pos + 33:pos + 33 + name_len]
        pos += rec_len
        if name in (b"\0", b"\1"):
            continue
        name = name.decode("ascii", "replace").split(";")[0]
        path = prefix + name
        if flags & 2:
            yield from walk(img, ext_lba, ext_size, path + "/")
        else:
            yield path, ext_lba, ext_size


def main():
    img = Image(sys.argv[1])
    pvd = img.read(16, DATA_SIZE)
    assert pvd[1:6] == b"CD001", "no ISO 9660 primary volume descriptor"
    volume = pvd[40:72].decode("ascii", "replace").strip()
    root = pvd[156:156 + 34]
    root_lba = struct.unpack_from("<I", root, 2)[0]
    root_size = struct.unpack_from("<I", root, 10)[0]
    print(f"volume: {volume}")

    out_dir = sys.argv[3] if len(sys.argv) > 3 and sys.argv[2] == "--extract" else None
    for path, lba, size in walk(img, root_lba, root_size):
        print(f"{size:>12}  lba={lba:<7} {path}")
        if out_dir:
            dest = os.path.join(out_dir, *path.split("/"))
            os.makedirs(os.path.dirname(dest), exist_ok=True)
            with open(dest, "wb") as out:
                remaining, cur = size, lba
                while remaining > 0:
                    chunk = min(remaining, DATA_SIZE * 512)
                    out.write(img.read(cur, chunk))
                    cur += chunk // DATA_SIZE
                    remaining -= chunk


if __name__ == "__main__":
    main()

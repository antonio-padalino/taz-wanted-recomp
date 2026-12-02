"""Minimal PE32 loader: maps sections at their virtual addresses and parses imports."""

import struct
from dataclasses import dataclass

IMAGE_SCN_MEM_EXECUTE = 0x20000000


@dataclass
class Section:
    name: str
    va: int          # absolute virtual address
    vsize: int
    raw_size: int
    flags: int

    @property
    def end(self):
        return self.va + max(self.vsize, self.raw_size)

    @property
    def executable(self):
        return bool(self.flags & IMAGE_SCN_MEM_EXECUTE)


@dataclass
class Import:
    iat_va: int
    dll: str
    name: str        # function name, or "#<ordinal>"


class PEImage:
    def __init__(self, path):
        with open(path, "rb") as f:
            raw = f.read()

        pe = struct.unpack_from("<I", raw, 0x3C)[0]
        if raw[pe:pe + 4] != b"PE\0\0":
            raise ValueError("not a PE file")
        machine, nsec, self.timestamp, _, _, opt_size, _ = struct.unpack_from("<HHIIIHH", raw, pe + 4)
        if machine != 0x14C:
            raise ValueError(f"not an i386 image (machine {machine:#x})")

        opt = pe + 24
        self.entry_rva = struct.unpack_from("<I", raw, opt + 16)[0]
        self.base = struct.unpack_from("<I", raw, opt + 28)[0]
        self.size_of_image = struct.unpack_from("<I", raw, opt + 56)[0]
        ndirs = struct.unpack_from("<I", raw, opt + 92)[0]
        self.dirs = [struct.unpack_from("<II", raw, opt + 96 + 8 * i) for i in range(ndirs)]

        self.image = bytearray(self.size_of_image)
        self.sections = []
        for i in range(nsec):
            name, vsize, rva, raw_size, raw_ptr = struct.unpack_from("<8sIIII", raw, opt + opt_size + 40 * i)
            flags = struct.unpack_from("<I", raw, opt + opt_size + 40 * i + 36)[0]
            n = min(raw_size, vsize) if vsize else raw_size
            self.image[rva:rva + n] = raw[raw_ptr:raw_ptr + n]
            self.sections.append(Section(name.rstrip(b"\0").decode(), self.base + rva, vsize, raw_size, flags))

        self.has_relocs = len(self.dirs) > 5 and self.dirs[5][1] != 0
        self.imports = self._parse_imports()
        self.exports = self._parse_exports()          # name -> address
        self.relocations = self._parse_relocations()  # addresses of absolute 32-bit fixups

    def _parse_exports(self):
        exports = {}
        rva, size = self.dirs[0] if self.dirs else (0, 0)
        if not size:
            return exports
        n_names, funcs, names, ords = struct.unpack_from("<IIII", self.image, rva + 24)
        for k in range(n_names):
            name = self._cstr(struct.unpack_from("<I", self.image, names + 4 * k)[0])
            ordinal = struct.unpack_from("<H", self.image, ords + 2 * k)[0]
            exports[name] = self.base + struct.unpack_from("<I", self.image, funcs + 4 * ordinal)[0]
        return exports

    def _parse_relocations(self):
        relocs = []
        if not self.has_relocs:
            return relocs
        rva, size = self.dirs[5]
        pos = rva
        while pos < rva + size:
            page, block = struct.unpack_from("<II", self.image, pos)
            if not block:
                break
            for k in range((block - 8) // 2):
                entry = struct.unpack_from("<H", self.image, pos + 8 + 2 * k)[0]
                if entry >> 12 == 3:                     # IMAGE_REL_BASED_HIGHLOW
                    relocs.append(self.base + page + (entry & 0xFFF))
            pos += block
        return relocs

    @property
    def entry(self):
        return self.base + self.entry_rva

    def section_of(self, va):
        for s in self.sections:
            if s.va <= va < s.end:
                return s
        return None

    def is_code(self, va):
        s = self.section_of(va)
        return s is not None and s.executable

    def read(self, va, n):
        off = va - self.base
        return bytes(self.image[off:off + n])

    def u32(self, va):
        return struct.unpack_from("<I", self.image, va - self.base)[0]

    def u8(self, va):
        return self.image[va - self.base]

    def _cstr(self, rva):
        end = self.image.index(b"\0", rva)
        return self.image[rva:end].decode("ascii", "replace")

    def _parse_imports(self):
        imports = {}
        rva, size = self.dirs[1]
        if not size:
            return imports
        while True:
            ilt, _, _, name_rva, iat = struct.unpack_from("<IIIII", self.image, rva)
            if not name_rva:
                break
            dll = self._cstr(name_rva)
            lookup = ilt or iat
            i = 0
            while True:
                entry = struct.unpack_from("<I", self.image, lookup + 4 * i)[0]
                if not entry:
                    break
                if entry & 0x80000000:
                    name = f"#{entry & 0xFFFF}"
                else:
                    name = self._cstr(entry + 2)
                iat_va = self.base + iat + 4 * i
                imports[iat_va] = Import(iat_va, dll, name)
                i += 1
            rva += 20
        return imports

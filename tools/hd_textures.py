"""HD texture pipeline: dumped game textures -> AI-upscaled replacements the runtime loads.

    1. dump      just play: the runtime writes every texture it has not seen before to
                 game/textures/dump/<hash>.bin ([graphics] dump_textures=0 turns it off)
    2. extract   python tools/hd_textures.py extract
                 -> game/textures/src/<hash>.png (colour, with colour bled into transparent texels so
                    the upscaler does not drag black into cut-out edges) and <hash>_a<bits>.png
                    (alpha as grey; pack scales it smoothly)
    3. upscale   python tools/hd_textures.py upscale [--model realesrgan-x4plus-anime] [--gpu N]
                 -> game/textures/up/ via Real-ESRGAN (third_party/realesrgan, Vulkan; picks a
                    discrete GPU unless --gpu)
    4. pack      python tools/hd_textures.py pack [--max 1024]
                 -> game/textures/hd/<hash>.dds: 32-bit BGRA with a full mip chain; gradients (no
                    hard edge) use a smooth upscale instead of the AI's
    update       all of the above for whatever is new (run after playing new areas)
    status       counts per stage

Lookup tables are skipped (see skip()): textures of 16 pixels or less on a side (the 16x16 cel-shading lookup on stage 1) or thinner than 1:8, and
ones whose rows or columns are all identical, like the cartoon-lighting ramps. All of game/ is git-ignored (derived from the game).
"""
import argparse
import glob
import os
import struct
import subprocess
import sys

import numpy as np
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TEX = os.path.join(ROOT, "game", "textures")
DUMP, SRC, UP, HD = (os.path.join(TEX, d) for d in ("dump", "src", "up", "hd"))
SMOOTH = 0.08       # largest neighbour difference (0..1) of a texture treated as a gradient
GREY = 8 / 255      # largest channel difference of a texture treated as a grey mask
ESRGAN = os.path.join(ROOT, "third_party", "realesrgan", "realesrgan-ncnn-vulkan.exe")

# D3DFORMAT -> decoder of little-endian pixels into float RGBA (0..1), plus "has alpha" bits
FORMATS = {21: "A8R8G8B8", 22: "X8R8G8B8", 23: "R5G6B5", 24: "X1R5G5B5", 25: "A1R5G5B5", 26: "A4R4G4B4"}


def read_dump(path):
    data = open(path, "rb").read()
    magic, w, h, fmt = struct.unpack_from("<4I", data)
    if magic != 0x58545A54:
        raise ValueError(path + ": not a texture dump")
    px = data[16:]
    if fmt in (21, 22):
        a = np.frombuffer(px, np.uint8).reshape(h, w, 4).astype(np.float32) / 255
        rgba = a[..., [2, 1, 0, 3]].copy()
        if fmt == 22:
            rgba[..., 3] = 1
        alpha_bits = 8 if fmt == 21 else 0
    else:
        v = np.frombuffer(px, "<u2").reshape(h, w).astype(np.uint32)
        if fmt == 23:
            r, g, b, al = (v >> 11) & 31, (v >> 5) & 63, v & 31, None
            rgba = np.stack([r / 31, g / 63, b / 31, np.ones_like(r, np.float64)], -1)
            alpha_bits = 0
        elif fmt in (24, 25):
            r, g, b = (v >> 10) & 31, (v >> 5) & 31, v & 31
            al = (v >> 15) & 1 if fmt == 25 else np.ones_like(v)
            rgba = np.stack([r / 31, g / 31, b / 31, al], -1)
            alpha_bits = 1 if fmt == 25 else 0
        elif fmt == 26:
            rgba = np.stack([((v >> s) & 15) / 15 for s in (8, 4, 0, 12)], -1)
            alpha_bits = 4
        else:
            raise ValueError(f"{path}: format {fmt} not supported")
        rgba = rgba.astype(np.float32)
    return w, h, fmt, rgba, alpha_bits


def bleed(rgb, alpha, steps=8):
    """Spread opaque colours into fully transparent texels (repeated 4-neighbour averaging)."""
    rgb = rgb.copy()
    known = alpha > 0
    if known.all() or not known.any():
        return rgb
    for _ in range(steps):
        acc = np.zeros_like(rgb)
        cnt = np.zeros(alpha.shape, np.float32)
        for dy, dx in ((0, 1), (0, -1), (1, 0), (-1, 0)):
            k = np.roll(known, (dy, dx), (0, 1))
            acc += np.roll(rgb, (dy, dx), (0, 1)) * k[..., None]
            cnt += k
        grow = ~known & (cnt > 0)
        rgb[grow] = acc[grow] / cnt[grow][:, None]
        known = known | grow
        if known.all():
            break
    return rgb


def skip(w, h, rgba):
    """Lookup tables, not pictures: tiny (<= 16, like the 16x16 cel-shading table on stage 1) or thin textures, and ones that vary along one axis only
    (all rows or all columns identical) - e.g. the cartoon-lighting ramps, whose hard light/shade
    step an upscaler would blur into a grainy gradient. Constant textures gain nothing either."""
    if min(w, h) <= 16 or max(w, h) > 8 * min(w, h):
        return True
    return np.array_equal(rgba, np.broadcast_to(rgba[:1], rgba.shape)) or         np.array_equal(rgba, np.broadcast_to(rgba[:, :1], rgba.shape))


def ui_textures():
    """Hashes the runtime saw drawn as 2D (menus, HUD, fonts, loading screens)."""
    path = os.path.join(DUMP, "ui.txt")
    return set(open(path).read().split()) if os.path.exists(path) else set()


def cmd_extract(a):
    os.makedirs(SRC, exist_ok=True)
    n = skipped = 0
    ui = ui_textures()
    for path in sorted(glob.glob(os.path.join(DUMP, "*.bin"))):
        name = os.path.basename(path)[:-4]
        try:
            w, h, fmt, rgba, alpha_bits = read_dump(path)
        except ValueError as e:
            print(e)
            continue
        if skip(w, h, rgba):
            skipped += 1
            for old in glob.glob(os.path.join(SRC, name + "*.png")) + glob.glob(os.path.join(UP, name + "*.png")) +                     glob.glob(os.path.join(HD, name + ".dds")):
                os.remove(old)              # made before the rule existed
            continue
        is_ui = name in ui
        if is_ui and glob.glob(os.path.join(SRC, name + "_a*.png")):
            # seen as 2D since it was extracted: redo it with an AI-upscaled alpha
            for old in glob.glob(os.path.join(SRC, name + "_a*.png")) + glob.glob(os.path.join(HD, name + ".dds")):
                os.remove(old)
        elif os.path.exists(os.path.join(SRC, name + ".png")) and not a.force:
            continue
        rgb = bleed(rgba[..., :3], rgba[..., 3]) if alpha_bits else rgba[..., :3]
        Image.fromarray((rgb * 255 + 0.5).astype(np.uint8), "RGB").save(os.path.join(SRC, name + ".png"))
        if alpha_bits and (rgba[..., 3] < 1).any():
            alpha = (rgba[..., 3] * 255 + 0.5).astype(np.uint8)
            # _u: 2D texture, alpha AI-upscaled (crisp letters, icons); _a: smooth upscale in pack
            tag = "u" if is_ui and alpha_bits > 1 else "a"   # 1-bit icons look right smooth (rounded corners)
            Image.fromarray(np.stack([alpha] * 3, -1), "RGB").save(os.path.join(SRC, name + f"_{tag}{alpha_bits}.png"))
        n += 1
    print(f"extracted {n} textures to {SRC} ({skipped} lookup-table-like ones skipped)")


def cmd_upscale(a):
    os.makedirs(UP, exist_ok=True)
    # 3D textures' alpha (_a) is scaled smoothly in pack, not by the AI (see cmd_pack); 2D ones' (_u) is
    todo = [p for p in glob.glob(os.path.join(SRC, "*.png")) if "_a" not in os.path.basename(p)
            and (a.force or not os.path.exists(os.path.join(UP, os.path.basename(p))))]
    if not todo:
        print("nothing to upscale")
        return
    # Real-ESRGAN works on a folder; give it only what is missing
    batch = os.path.join(TEX, "batch")
    os.makedirs(batch, exist_ok=True)
    for f in glob.glob(os.path.join(batch, "*")):
        os.remove(f)
    for p in todo:
        os.link(p, os.path.join(batch, os.path.basename(p)))
    cmd = [ESRGAN, "-i", batch, "-o", UP, "-n", a.model, "-s", "4", "-f", "png"]
    gpu = a.gpu if a.gpu is not None else pick_gpu()
    if gpu is not None:
        cmd += ["-g", str(gpu)]
    print(f"upscaling {len(todo)} images with {a.model} ...")
    subprocess.run(cmd, check=True, cwd=os.path.dirname(ESRGAN), stdout=subprocess.DEVNULL)
    for f in glob.glob(os.path.join(batch, "*")):
        os.remove(f)
    print(f"done: {len(glob.glob(os.path.join(UP, '*.png')))} images in {UP}")


def pick_gpu():
    """Real-ESRGAN defaults to device 0, often the integrated GPU: prefer a discrete one."""
    probe = os.path.join(TEX, "probe.png")
    Image.new("RGB", (4, 4)).save(probe)
    r = subprocess.run([ESRGAN, "-i", probe, "-o", probe + ".out.png"], capture_output=True, text=True,
                       cwd=os.path.dirname(ESRGAN))
    for f in (probe, probe + ".out.png"):
        if os.path.exists(f):
            os.remove(f)
    names = {}
    for line in r.stderr.splitlines():
        if line.startswith("[") and "]" in line:
            idx, _, name = line[1:line.index("]")].partition(" ")
            if idx.isdigit():
                names[int(idx)] = name
    for idx, name in sorted(names.items()):
        if any(k in name for k in ("NVIDIA", "GeForce", "Radeon", "AMD")):
            print(f"using GPU {idx}: {name}")
            return idx
    return None


def write_dds(path, levels):
    h, w = levels[0].shape[:2]
    hdr = bytearray(128)
    struct.pack_into("<4s7I", hdr, 0, b"DDS ", 124, 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000, h, w, w * 4, 0, len(levels))
    struct.pack_into("<8I", hdr, 76, 32, 0x41, 0, 32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000)
    struct.pack_into("<I", hdr, 108, 0x1000 | 0x8 | 0x400000)   # texture, complex, mipmap
    with open(path, "wb") as f:
        f.write(hdr)
        for lv in levels:
            f.write(np.ascontiguousarray(lv[..., [2, 1, 0, 3]]).tobytes())


def smooth_alpha(path, w, h):
    """Lanczos-upscaled alpha with its ringing removed: Lanczos leaves small positive values just
    outside cut-out edges, and the game's alpha test passes anything above 0, so those scattered
    noisy coverage (and depth) around alpha-tested shapes - which the ink pass then outlined as
    dotted lines (the grass rims on the title screen)."""
    a = np.clip(np.asarray(Image.open(path).convert("L").resize((w, h), Image.LANCZOS), np.float32) / 255, 0, 1)
    a = np.where(a < 0.08, 0.0, a)
    if path.endswith("_a1.png"):            # 1-bit cut-outs: no ringing below full opacity either
        a = np.where(a > 0.92, 1.0, a)
    return a


def mixed_alpha(src_path, ai_path, w, h):
    """2D textures: the AI's alpha for crisp edges, the smooth upscale inside soft ramps.

    A 1-pixel anti-aliased edge (letters, icon outlines) has, next to each partly transparent
    pixel, a fully opaque or fully clear one; a soft ramp (drop shadows behind the button icons,
    glows) is several partly transparent pixels in a row, which the AI would harden into a box."""
    a = np.asarray(Image.open(src_path).convert("L"), np.float32) / 255
    mid = (a > 0.04) & (a < 0.96)
    pad = np.pad(mid, 1, mode="edge")
    neighbours = pad[:-2, 1:-1].astype(int) + pad[2:, 1:-1] + pad[1:-1, :-2] + pad[1:-1, 2:]
    soft = (mid & (neighbours >= 3)).astype(np.float32)
    weight = np.clip(np.asarray(Image.fromarray((soft * 255).astype(np.uint8)).resize((w, h), Image.BILINEAR),
                                np.float32) / 255 * 1.5, 0, 1)
    ai = np.clip(np.asarray(Image.open(ai_path).convert("L").resize((w, h), Image.LANCZOS), np.float32) / 255, 0, 1)
    # the AI leaves a faint floor (alpha 7..28) where the original is fully clear; the game draws
    # icons with an alpha test that passes anything above 0, so that floor showed as a dark box
    ai = np.where(ai < 0.15, 0.0, np.where(ai > 0.9, 1.0, ai))
    return weight * smooth_alpha(src_path, w, h) + (1 - weight) * ai


def cmd_pack(a):
    os.makedirs(HD, exist_ok=True)
    n = 0
    for path in sorted(glob.glob(os.path.join(UP, "*.png"))):
        name = os.path.basename(path)[:-4]
        if "_a" in name or "_u" in name:
            continue
        out = os.path.join(HD, name + ".dds")
        if os.path.exists(out) and not a.force:
            continue
        rgb = np.asarray(Image.open(path).convert("RGB"), np.float32) / 255
        h, w = rgb.shape[:2]
        src = Image.open(os.path.join(SRC, name + ".png")).convert("RGB")
        s = np.asarray(src, np.float32) / 255
        gradient = max(np.abs(np.diff(s, axis=0)).max(), np.abs(np.diff(s, axis=1)).max()) < SMOOTH
        grey = np.abs(s[..., 0] - s[..., 1]).max() <= GREY and np.abs(s[..., 1] - s[..., 2]).max() <= GREY
        is_ui = os.path.exists(os.path.join(SRC, name + ".png")) and bool(glob.glob(os.path.join(UP, name + "_u*.png")))
        if gradient or (grey and not is_ui):
            # No hard edge anywhere (gradients), or a grey mask (glows, soft shadows - the shadow
            # under Taz is a white blob on black that modulates the ground - clouds, light
            # patterns): the AI would harden soft falloffs into edges. Plain smooth upscale.
            rgb = np.asarray(src.resize((w, h), Image.LANCZOS), np.float32) / 255
        # Alpha is scaled smoothly, never by the AI: in the original, a small 1-bit cut-out
        # magnified with bilinear filtering is what gives soft shadows their soft edge, and what
        # alpha-tested foliage is cut from; a smooth upscale keeps both looks (only finer).
        # 2D textures (menus, HUD, fonts) are the exception: their alpha is the letter or icon
        # shape, and the AI's crisp edges are what makes text sharp.
        alpha = np.ones((h, w), np.float32)
        for ap in glob.glob(os.path.join(SRC, name + "_a*.png")):
            alpha = smooth_alpha(ap, w, h)
        for ap in glob.glob(os.path.join(UP, name + "_u*.png")):
            alpha = mixed_alpha(os.path.join(SRC, os.path.basename(ap)), ap, w, h)
        img = np.dstack([rgb, alpha])
        scale = min(1.0, a.max / max(w, h))
        if scale < 1:
            img = np.asarray(Image.fromarray((img * 255 + 0.5).astype(np.uint8), "RGBA").resize(
                (int(w * scale), int(h * scale)), Image.LANCZOS), np.float32) / 255
        levels = [img]
        # 2D textures stop at the original size: their smaller mips blend the clear 1-texel
        # border of icons into a translucent dark box around them (the button icons)
        smallest = max(src.size) if is_ui else 1
        while max(levels[-1].shape[:2]) > smallest:
            lv = levels[-1]
            hh, ww = max(lv.shape[0] // 2, 1), max(lv.shape[1] // 2, 1)
            levels.append(np.asarray(Image.fromarray((lv * 255 + 0.5).astype(np.uint8), "RGBA").resize(
                (ww, hh), Image.BOX), np.float32) / 255)
        write_dds(out, [(lv * 255 + 0.5).astype(np.uint8) for lv in levels])
        n += 1
    print(f"packed {n} textures into {HD}")


def cmd_status(a):
    count = lambda d, pat: len(glob.glob(os.path.join(d, pat)))
    print(f"dumped {count(DUMP, '*.bin')}, extracted {count(SRC, '*.png')} images, "
          f"upscaled {count(UP, '*.png')}, packed {count(HD, '*.dds')}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("extract")
    p.add_argument("--force", action="store_true")
    p = sub.add_parser("upscale")
    p.add_argument("--model", default="realesrgan-x4plus-anime")
    p.add_argument("--gpu", type=int)
    p.add_argument("--force", action="store_true")
    p = sub.add_parser("pack")
    p.add_argument("--max", type=int, default=1024, help="largest side of a replacement")
    p.add_argument("--force", action="store_true")
    sub.add_parser("status")
    p = sub.add_parser("update", help="extract + upscale + pack whatever is new")
    p.add_argument("--model", default="realesrgan-x4plus-anime")
    p.add_argument("--gpu", type=int)
    p.add_argument("--max", type=int, default=1024)
    p.set_defaults(force=False)
    a = ap.parse_args()
    if a.cmd == "update":
        for step in (cmd_extract, cmd_upscale, cmd_pack, cmd_status):
            step(a)
        return
    {"extract": cmd_extract, "upscale": cmd_upscale, "pack": cmd_pack, "status": cmd_status}[a.cmd](a)


if __name__ == "__main__":
    main()

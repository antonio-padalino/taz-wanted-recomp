"""Draw the project icon: a cartoon whirlwind (stacked, alternately tilted crescents swaying into a
funnel), centred on a yellow rounded tile. Original artwork, generated here; tools/svg_to_ico.py
turns it into the .ico.

usage: python tools/make_icon.py assets/taz_icon.svg
"""
import math
import sys

SIZE = 1024
YELLOW, INK = "#F7C21A", "#1A1A1A"
BOX = (150, 150, 874, 874)          # the drawing is scaled to fit this square, centred


def ellipse(cx, cy, rx, ry, rot, n=96):
    c, s = math.cos(rot), math.sin(rot)
    pts = []
    for k in range(n):
        a = 2 * math.pi * k / n
        x, y = rx * math.cos(a), ry * math.sin(a)
        pts.append((cx + x * c - y * s, cy + x * s + y * c))
    return pts


def whirlwind(bands=6, sway=45, top_rx=320, tip_rx=60, height=560, thick_k=1.0, tilt=0.07):
    """Each band is an ellipse with a slightly smaller one cut out above it (even-odd fill),
    leaving a crescent: the swirl's front edge. Bands narrow downward, sway and tilt in turn."""
    groups = []
    for i in range(bands):
        t = i / (bands - 1)
        cx = sway * math.sin(t * 2.6 + 0.4)
        cy = t * height
        rx = top_rx * (1 - t) ** 1.2 + tip_rx
        ry = rx * 0.34
        rot = tilt if i % 2 else -tilt
        groups.append([ellipse(cx, cy, rx, ry, rot),
                       ellipse(cx + rx * 0.05, cy - ry * thick_k, rx * 0.98, ry * 0.85, rot)])
    return groups


def centre(groups):
    pts = [p for g in groups for poly in g for p in poly]
    xs, ys = [x for x, _ in pts], [y for _, y in pts]
    w, h = max(xs) - min(xs), max(ys) - min(ys)
    k = min((BOX[2] - BOX[0]) / w, (BOX[3] - BOX[1]) / h)
    ox = (SIZE - w * k) / 2 - min(xs) * k
    oy = (SIZE - h * k) / 2 - min(ys) * k
    return [[[(x * k + ox, y * k + oy) for x, y in poly] for poly in g] for g in groups]


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "assets/taz_icon.svg"
    paths = "".join(
        f'<path fill="{INK}" fill-rule="evenodd" d="'
        + "".join("M" + "L".join(f"{x:.1f},{y:.1f}" for x, y in poly) + "Z" for poly in g) + '"/>\n'
        for g in centre(whirlwind()))
    svg = (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {SIZE} {SIZE}" width="{SIZE}" height="{SIZE}">\n'
           f'<!-- taz-wanted-recomp icon: a whirlwind on a yellow tile (tools/make_icon.py) -->\n'
           f'<rect x="0" y="0" width="{SIZE}" height="{SIZE}" rx="192" fill="{YELLOW}"/>\n'
           + paths + "</svg>\n")
    with open(out, "w") as f:
        f.write(svg)


if __name__ == "__main__":
    main()

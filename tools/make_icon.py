"""Draw the project icon: a cartoon whirlwind (stacked crescents narrowing into a funnel) on a
yellow rounded tile. Original artwork, generated here; tools/svg_to_ico.py turns it into the .ico.

usage: python tools/make_icon.py assets/taz_icon.svg
"""
import math
import sys

SIZE = 1024
YELLOW, INK = "#F7C21A", "#1A1A1A"


def ellipse(cx, cy, rx, ry, n=96):
    return [(cx + rx * math.cos(2 * math.pi * k / n), cy + ry * math.sin(2 * math.pi * k / n)) for k in range(n)]


def path(points):
    return "M" + "L".join(f"{x:.1f},{y:.1f}" for x, y in points) + "Z"


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "assets/taz_icon.svg"
    parts = []
    # bands from the wide top to the narrow tip; each is an ellipse with a smaller one cut out
    # above it (even-odd fill), leaving a crescent: the swirl's front edge
    bands = 6
    for i in range(bands):
        t = i / (bands - 1)
        cx = 512 + 70 * math.sin(t * 2.6 + 0.4) - 20 * t       # the funnel sways
        cy = 270 + t * 560
        rx = 320 * (1 - t) ** 1.2 + 70
        ry = rx * 0.34
        thick = ry * 1.05
        outer = ellipse(cx, cy, rx, ry)
        inner = ellipse(cx + rx * 0.05, cy - thick, rx * 0.98, ry * 0.85)
        parts.append(path(outer) + path(inner))
    # speed streaks beside the funnel
    for x, y, w in ((70, 300, 110), (60, 450, 120), (850, 560, 110), (820, 720, 90)):
        parts.append(path([(x, y - 11), (x + w, y - 6), (x + w, y + 6), (x, y + 11)]))
    svg = (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {SIZE} {SIZE}" width="{SIZE}" height="{SIZE}">\n'
           f'<!-- taz-wanted-recomp icon: a whirlwind on a yellow tile (tools/make_icon.py) -->\n'
           f'<rect x="0" y="0" width="{SIZE}" height="{SIZE}" rx="192" fill="{YELLOW}"/>\n'
           + "".join(f'<path fill="{INK}" fill-rule="evenodd" d="{d}"/>\n' for d in parts)
           + "</svg>\n")
    with open(out, "w") as f:
        f.write(svg)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
# CleanCAD's logo, drawn from its geometry: the app's canonical isometric cube (ui/src/Icons.cpp's style) in the steel
# body's tones with a corner cut out of it, the cut's faces in the blue accent's ramp, a dark outline round the
# silhouette and along every crease. Writes app/logo/: cleancad.svg (the master), cleancad-<n>.png and cleancad.ico.
# Each size is drawn on its own (8x supersampled), its outline a whole number of pixels, so 16 and 24 stay crisp.
#   python3 scripts/make_logo.py        (Pillow)
import math
import os

from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "..", "app", "logo")
SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256, 512]
ICO_SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256]

# Steel and blue (ui/src/Theme.cpp), lifted a little for a logo that stands alone.
TOP, LEFT, RIGHT = "#E4EAF1", "#A7B4C6", "#7887A0"
CUT_TOP, CUT_LEFT, CUT_RIGHT = "#9CC7FA", "#3D8EF0", "#0B6BCB"
OUTLINE = "#25303D"

A = 0.5   # where the cut starts along each edge (the cube 0..1)


def faces():
    """The visible faces, far to near: (fill, [(x, y, z), ...]). x runs to the lower right, y the lower left, z up."""
    a = A
    return [
        (TOP, [(0, 0, 1), (1, 0, 1), (1, a, 1), (a, a, 1), (a, 1, 1), (0, 1, 1)]),
        (RIGHT, [(1, 0, 0), (1, 1, 0), (1, 1, a), (1, a, a), (1, a, 1), (1, 0, 1)]),
        (LEFT, [(0, 1, 0), (1, 1, 0), (1, 1, a), (a, 1, a), (a, 1, 1), (0, 1, 1)]),
        (CUT_TOP, [(a, a, a), (1, a, a), (1, 1, a), (a, 1, a)]),
        (CUT_RIGHT, [(a, a, a), (a, 1, a), (a, 1, 1), (a, a, 1)]),
        (CUT_LEFT, [(a, a, a), (1, a, a), (1, a, 1), (a, a, 1)]),
    ]


def project(p, size, line):
    """(x, y, z) to pixels: the cube's hexagon fitted into the square, the outline's half width clear of the edge."""
    x, y, z = p
    c30 = math.cos(math.pi / 6)
    pad = line / 2 + size * 0.02
    k = (size - 2 * pad) / 2   # the hexagon is 2k high and 2k cos30 wide
    u = size / 2 + (x - y) * k * c30
    v = size / 2 + ((x + y) * 0.5 - z) * k   # (the middle: (x + y) / 2 - z = 0)
    return u, v


def line_width(size):
    return max(1, round(1.25 * size / 32))


def render(size):
    ss = 8
    big = size * ss
    w = line_width(size)
    img = Image.new("RGBA", (big, big), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    polys = [(fill, [project(p, size, w) for p in pts]) for fill, pts in faces()]
    for fill, pts in polys:
        d.polygon([(u * ss, v * ss) for u, v in pts], fill=fill)
    for _, pts in polys:
        ring = [(u * ss, v * ss) for u, v in pts]
        d.line(ring + [ring[0]], fill=OUTLINE, width=w * ss, joint="curve")
        r = w * ss / 2   # (round caps at the corners)
        for u, v in ring:
            d.ellipse([u - r, v - r, u + r, v + r], fill=OUTLINE)
    return img.resize((size, size), Image.LANCZOS)


def svg():
    size = 512
    w = 1.25 * size / 32
    out = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {size} {size}" width="{size}" height="{size}">',
           "  <title>CleanCAD</title>"]
    polys = [(fill, [project(p, size, w) for p in pts]) for fill, pts in faces()]
    for fill, pts in polys:
        out.append(f'  <polygon fill="{fill}" points="' + " ".join(f"{u:.2f},{v:.2f}" for u, v in pts) + '"/>')
    out.append(f'  <g fill="none" stroke="{OUTLINE}" stroke-width="{w:.2f}" stroke-linejoin="round" stroke-linecap="round">')
    for _, pts in polys:
        out.append('    <polygon points="' + " ".join(f"{u:.2f},{v:.2f}" for u, v in pts) + '"/>')
    out.append("  </g>")
    out.append("</svg>")
    return "\n".join(out) + "\n"


def main():
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, "cleancad.svg"), "w") as f:
        f.write(svg())
    images = {}
    for s in SIZES:
        images[s] = render(s)
        images[s].save(os.path.join(OUT, f"cleancad-{s}.png"))
    ico = [images[s] for s in ICO_SIZES]
    ico[-1].save(os.path.join(OUT, "cleancad.ico"), sizes=[(s, s) for s in ICO_SIZES], append_images=ico[:-1])
    print("wrote", OUT)


if __name__ == "__main__":
    main()

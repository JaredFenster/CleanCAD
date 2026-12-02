"""The highlight look (SolidCraft's), on screenshots: hover quiet (a face its body's own colour lightened, outlined; an edge
a black core in a grey halo), only selection blue (a face filled, an edge a blue core in a light rim), and a selected edge
the model hides drawn faint through it. Light and dark themes.

cleancad --no-recover --size 1400x900 --python tests/app/highlight_ui.py
(HIGHLIGHT_SHOTS=<dir> keeps the pictures there; else the temp folder.)
"""
import json
import math
import os
import tempfile
import traceback

import cleancad as cc

checks = []
SHOTS = os.environ.get("HIGHLIGHT_SHOTS") or tempfile.gettempdir()
os.makedirs(SHOTS, exist_ok=True)


def check(name, ok, info=""):
    checks.append((name, bool(ok), info))
    print(("ok   " if ok else "FAILED ") + name + ("  " + str(info) if info and not ok else ""), flush=True)


def at(p, dx=0, dy=0):
    x, y = cc.app.project(p)
    return x + dx, y + dy


def shot(name):
    path = os.path.join(SHOTS, "highlight_%s.png" % name)
    cc.app.wait(80)
    cc.app.screenshot(path)
    return path


def pixel(path, x, y):
    w, h = cc.app.view_size()
    return cc.app.image_pixel(path, x / w, y / h)


def lum(c):
    return 0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2]


def blueness(c):
    return c[2] - (c[0] + c[1]) / 2


def across(path, a, b, reach=7):
    """Pixels across the edge a-b (world) at its middle, from -reach to +reach px."""
    pa, pb = cc.app.project(a), cc.app.project(b)
    mx, my = (pa[0] + pb[0]) / 2, (pa[1] + pb[1]) / 2
    dx, dy = pb[0] - pa[0], pb[1] - pa[1]
    n = math.hypot(dx, dy) or 1
    nx, ny = -dy / n, dx / n
    return [(k, pixel(path, mx + nx * k, my + ny * k)) for k in range(-reach, reach + 1)]


def run(theme):
    cc.app.theme(theme)
    d = cc.Design("highlight_" + theme)
    d.box("A", 40, 40, 10)
    assert not d.errors, d.errors
    hi = d.bodies[0]["bbox"][1]
    lo = d.bodies[0]["bbox"][0]
    z = hi[2]
    cc.app.view("iso", zoom=1.6)
    cc.app.select([])
    cc.app.mouse("move", 5, 5)
    face = at((4, 4, z))
    front = ((lo[0] + 4, lo[1], z), (hi[0] - 4, lo[1], z))   # the top face's front edge
    base = shot(theme + "_plain")
    c0 = pixel(base, *face)

    # ---- A face hovered: its own colour lightened (not blue), outlined.
    cc.app.mouse("move", *face)
    h = cc.app.hover()["model"]
    check(theme + ": the top face hovered", h and h["kind"] == "face", h)
    p = shot(theme + "_hover_face")
    c1 = pixel(p, *face)
    check(theme + ": a hovered face is lighter", lum(c1) > lum(c0) + 15, (c0, c1))
    check(theme + ": and not blue", blueness(c1) - blueness(c0) < 12, (c0, c1))
    row = across(p, *front)
    darkest = min(row, key=lambda kv: lum(kv[1]))
    check(theme + ": its outline is dark", lum(darkest[1]) < 90, row)

    # ---- An edge hovered: a black core in a grey halo.
    ex, ey = at(((front[0][0] + front[1][0]) / 2, lo[1], z), 0, -2)
    cc.app.mouse("move", ex, ey)
    h = cc.app.hover()["model"]
    check(theme + ": the edge hovered", h and h["kind"] == "edge", h)
    p = shot(theme + "_hover_edge")
    row = across(p, *front)
    k0, core = min(row, key=lambda kv: lum(kv[1]))
    check(theme + ": a hovered edge's core is black", lum(core) < 60 and blueness(core) < 20, row)
    halo = [c for k, c in row if 2 <= abs(k - k0) <= 3]
    check(theme + ": in a light grey halo", any(lum(c) > 150 and max(c) - min(c) < 40 for c in halo), row)

    # ---- Selected: the edge a blue core in a light rim.
    cc.app.mouse("click", ex, ey)
    cc.app.mouse("move", 5, 5)
    p = shot(theme + "_select_edge")
    row = across(p, *front)
    k0, core = max(row, key=lambda kv: blueness(kv[1]))
    check(theme + ": a selected edge's core is blue", blueness(core) > 90, row)
    rim = [c for k, c in row if 2 <= abs(k - k0) <= 3]
    check(theme + ": in a lighter rim", any(blueness(c) > 30 and lum(c) > lum(core) + 25 for c in rim), row)

    # ---- Selected face: filled blue.
    cc.app.mouse("click", *face)
    cc.app.mouse("move", 5, 5)
    p = shot(theme + "_select_face")
    c2 = pixel(p, *face)
    check(theme + ": a selected face is blue", blueness(c2) > blueness(c0) + 40, (c0, c2))

    # ---- A selected edge the model hides: faint through the face in front.
    bx, by = at((0, hi[1], lo[2]))
    hidden = [x for x in cc.app.pick_list(bx, by) if x["hit"] == "edge" and x["hidden"]]
    check(theme + ": the back bottom edge is there, hidden", hidden, cc.app.pick_list(bx, by))
    if hidden:
        cc.app.select([])
        cc.app.mouse("move", 5, 5)
        before = pixel(shot(theme + "_plain2"), bx, by)
        cc.app.select([hidden[0]])
        p = shot(theme + "_select_hidden")
        after = pixel(p, bx, by)
        gain = blueness(after) - blueness(before)
        check(theme + ": a hidden selected edge shows faint through the model", 8 < gain < 120, (before, after))
    cc.app.select([])


def scenario():
    for theme in ("light", "dark"):
        run(theme)
    cc.app.theme("light")
    print("shots in", SHOTS, flush=True)


try:
    scenario()
except Exception:
    traceback.print_exc()
    checks.append(("scenario ran", False, "exception"))
bad = [c for c in checks if not c[1]]
print("RESULT " + json.dumps({"ok": not bad, "passed": len(checks) - len(bad), "failed": [c[0] for c in bad]}), flush=True)
cc.app.quit()

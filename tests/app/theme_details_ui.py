# The theme's small details (docs/solidcraft/theme.md 5.3 and 7), on screenshots, light and dark:
#  - picking a plane (Create Sketch), "X", "Y" and "Z" by the origin's axis tips, in the axis colours on a knockout chip;
#  - two dimension values that would land on each other: the later stepped along its own line till it's clear, the same place
#    frame after frame, and cc.app.dimension_label() saying where it's drawn (a double-click there edits that dimension);
#  - a parameter-driven value: "fx:" in the secondary ink, the value in the dimension's own;
#  - a selected dimension: text and lines in sketchSelected, its chip tinted 12% with it.
# Run with
#   cleancad --no-recover --size 1400x900 --python tests/app/theme_details_ui.py
# Pictures go to CLEANCAD_SHOTS (else a temporary folder). Prints RESULT {..., "ok": ...}.
import json
import math
import os
import re
import tempfile
import traceback

import numpy as np

import cleancad as cc

checks = {}
info = {}
out = os.environ.get("CLEANCAD_SHOTS") or tempfile.mkdtemp(prefix="theme_details_")

# The palette's tokens (ui/src/Theme.cpp), as the spec has them.
TOK = {
    "light": {"axisX": (0xD9, 0x3A, 0x32), "axisY": (0x23, 0x87, 0x3A), "axisZ": (0x2F, 0x6B, 0xD8),
              "selected": (0x02, 0x84, 0xC7), "dimText": (0x1D, 0x22, 0x28), "dimLine": (0x5B, 0x63, 0x6D),
              "text2": (0x4B, 0x53, 0x5D), "datum": (0xB0, 0x64, 0x00)},
    "dark": {"axisX": (0xF0, 0x62, 0x5A), "axisY": (0x56, 0xC2, 0x6A), "axisZ": (0x5B, 0x8F, 0xF2),
             "selected": (0x38, 0xD0, 0xFF), "dimText": (0xE7, 0xEA, 0xEE), "dimLine": (0xA3, 0xAC, 0xB7),
             "text2": (0xB4, 0xBB, 0xC4), "datum": (0xF0, 0xA8, 0x47)},
}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def dist(a, b):
    return float(np.linalg.norm(np.asarray(a, float) - np.asarray(b, float)))


def grab(name):
    """The view as a numpy array (rows, columns, rgb), and a PNG beside it for a person."""
    cc.app.wait(150)
    cc.app.screenshot(os.path.join(out, name + ".png"))
    path = os.path.join(out, name + ".ppm")
    cc.app.screenshot(path)
    data = open(path, "rb").read()
    m = re.match(rb"P6\s+(\d+)\s+(\d+)\s+(\d+)\s", data)
    w, h = int(m.group(1)), int(m.group(2))
    img = np.frombuffer(data[m.end():m.end() + w * h * 3], np.uint8).reshape(h, w, 3).astype(float)
    os.remove(path)
    return img


def region(img, cx, cy, rx, ry):
    x0, y0 = int(round(cx - rx)), int(round(cy - ry))
    return img[max(0, y0):y0 + 2 * ry + 1, max(0, x0):x0 + 2 * rx + 1]


def leans(px, bg, a, b):
    """Is px, a pixel over bg, nearer colour a's way from bg than b's? (By direction: how much ink an antialiased pixel
    holds doesn't matter.)"""
    v = np.asarray(px, float) - bg
    cos = [float(np.dot(v, np.asarray(c, float) - bg) / max(np.linalg.norm(v) * np.linalg.norm(np.asarray(c, float) - bg), 1e-9))
           for c in (a, b)]
    return cos[0] > cos[1]


def background(reg):
    return np.median(reg.reshape(-1, 3), axis=0)


def strongest(reg, bg):
    """The pixel furthest from the background: the ink's colour."""
    flat = reg.reshape(-1, 3)
    k = int(np.argmax(np.linalg.norm(flat - bg, axis=1)))
    return flat[k], float(np.linalg.norm(flat[k] - bg))


def label(dim):
    at = cc.app.dimension_label(dim)
    return (float(at[0]), float(at[1])) if at else None


def length(s, line):
    p, q = s.points[line.p0], s.points[line.p1]
    return math.hypot(q[0] - p[0], q[1] - p[1])


def dim_id(s):
    return s.dimensions[-1]["id"]


def run():
    d = cc.Design("theme_details")
    d.param("w", "40 mm")
    s = d.sketch("s", "XY")
    # Two lines 0.4 mm apart, each with its length: their values land on each other.
    a = s.line((0, 0), (40, 0))
    s.length(a, "40 mm")
    ida = dim_id(s)
    b = s.line((2, 0.4), (38, 0.4))
    s.length(b, "36 mm")
    idb = dim_id(s)
    # A parameter-driven one: fx: 30.00.
    c = s.line((0, -22), (30, -22))
    s.length(c, "w * 0.75")
    idc = dim_id(s)
    # One to select.
    e = s.line((0, 22), (30, 22))
    s.length(e, "30 mm")
    ide = dim_id(s)
    empty = cc.Design("theme_details_axes")
    cc.app.show(d)
    for mode in ("light", "dark"):
        tk = TOK[mode]
        cc.app.theme(mode)
        cc.app.edit_sketch(s)
        cc.app.view("top", zoom=0.8)
        cc.app.mouse("move", 5, 5)
        img = grab(f"sketch_{mode}")

        # ---- Stacking
        la, lb = label(ida), label(idb)
        info[f"{mode}_labels"] = [la, lb]
        check(f"{mode}: both stacked values are drawn", la is not None and lb is not None, [la, lb])
        if la and lb:
            check(f"{mode}: the later value stepped clear of the first (along its line: the same height)",
                  abs(la[0] - lb[0]) >= 40 and abs(la[1] - lb[1]) < 25, [la, lb])
            # Stable: the same view again, and a zoom in and back, give the same places.
            cc.app.view("top", zoom=0.85)
            cc.app.view("top", zoom=0.8)
            la2, lb2 = label(ida), label(idb)
            # (Along the line exactly; across it a default place, 10 px off the line, may round a pixel either way.)
            check(f"{mode}: the stacked places are the same frame after frame",
                  la2 and lb2 and abs(la[0] - la2[0]) < 0.6 and abs(lb[0] - lb2[0]) < 0.6 and abs(la[1] - la2[1]) < 1.5 and
                  abs(lb[1] - lb2[1]) < 1.5, [la, lb, la2, lb2])
            # The moved one's place is where it's drawn: a double-click there edits it (and not the other).
            cc.app.mouse("move", *lb)
            cc.app.wait(50)
            cc.app.mouse("double", *lb)
            cc.app.wait(150)
            cc.app.type("34")
            cc.app.key("Return")
            cc.app.wait(250)
            got_b, got_a = length(s, b), length(s, a)
            check(f"{mode}: a double-click on the moved value's reported place edits that dimension",
                  abs(got_b - 34) < 1e-3 and abs(got_a - 40) < 1e-3, [got_a, got_b])
            s.set_dimension(idb, "36 mm")
            cc.app.mouse("move", 5, 5)
            cc.app.wait(100)

        # ---- fx: in two tones
        lc = label(idc)
        if lc:
            img = grab(f"fx_{mode}")
            reg = region(img, lc[0], lc[1], 50, 6)
            bg = background(reg)
            # (Not the rows the dimension line runs along, beside the chip: the text's own columns.)
            rows = [k for k in range(reg.shape[0]) if abs(k - 6) > 1]
            ink = np.linalg.norm(reg[rows] - bg, axis=2).max(axis=0)
            cols = np.where(ink > 40)[0]
            x0, x1 = int(cols.min()), int(cols.max())
            wdt = x1 - x0
            fx_col, fx_ink = strongest(reg[rows, x0:x0 + max(2, int(0.2 * wdt))], bg)
            val_col, val_ink = strongest(reg[rows, x0 + int(0.5 * wdt):x1 + 1], bg)
            # The inks are all greys on a grey: what tells them apart is how far each gets from the chip. text2 is
            # (light) 0.78, (dark) 0.75 of the way dimText is; antialiasing takes the same share off both.
            tone = dist(tk["text2"], bg) / dist(tk["dimText"], bg)
            ratio = fx_ink / max(val_ink, 1e-9)
            info[f"{mode}_fx"] = {"fx": fx_col.tolist(), "value": val_col.tolist(), "bg": bg.tolist(), "width": wdt,
                                  "ratio": ratio, "tone": tone}
            check(f"{mode}: 'fx:' is in the secondary ink (as far from the chip as text2 is, not as the value)",
                  ratio < (1 + tone) / 2 and abs(ratio - tone) < 0.12, info[f"{mode}_fx"])
            check(f"{mode}: the value after 'fx:' is in the dimension's ink",
                  val_ink > 0.7 * dist(tk["dimText"], bg), info[f"{mode}_fx"])
        else:
            check(f"{mode}: the fx value is drawn", False)

        # ---- Selected dimension
        le = label(ide)
        if le:
            before = grab(f"unselected_{mode}")
            cc.app.mouse("move", *le)
            cc.app.wait(30)
            cc.app.mouse("click", *le)
            cc.app.wait(50)
            cc.app.mouse("move", 5, 5)
            after = grab(f"selected_{mode}")
            le2 = label(ide) or le
            r0, r1 = region(before, le[0], le[1], 22, 8), region(after, le2[0], le2[1], 22, 8)
            bg0, bg1 = background(r0), background(r1)
            ink1, _ = strongest(r1, bg1)
            want = bg0 + (np.asarray(tk["selected"], float) - bg0) * 0.12
            # The dimension line, a third of the way along (left of the value): the line's row near the value's.
            p0, p1 = cc.app.project((0, 22, 0)), cc.app.project((30, 22, 0))
            xs = p0[0] + (p1[0] - p0[0]) * 0.18
            col0 = region(before, xs, le[1], 0, 4)
            col1 = region(after, xs, le2[1], 0, 4)
            under0, under1 = background(region(before, xs + 6, le[1] - 6, 2, 1)), background(region(after, xs + 6, le2[1] - 6, 2, 1))
            line0, _ = strongest(col0, under0)
            line1, _ = strongest(col1, under1)
            info[f"{mode}_selected"] = {"bg0": bg0.tolist(), "bg1": bg1.tolist(), "want": want.tolist(), "ink": ink1.tolist(),
                                        "line0": line0.tolist(), "line1": line1.tolist()}
            # A compact toolbar changes the viewport's height and hence the glyph's subpixel placement.
            # Verify its ink colour after antialiasing, rather than requiring one almost-opaque pixel.
            selected_ray = np.asarray(tk["selected"], float) - bg1
            coverage = float(np.dot(ink1 - bg1, selected_ray) / np.dot(selected_ray, selected_ray))
            residual = dist(ink1, bg1 + coverage * selected_ray)
            check(f"{mode}: a selected dimension's text is in sketchSelected",
                  0.5 < coverage <= 1.03 and residual < 4,
                  dict(info[f"{mode}_selected"], coverage=coverage, residual=residual))
            check(f"{mode}: its chip is tinted 12% with sketchSelected",
                  dist(bg1, want) < 12 and dist(bg1, bg0) > 8, info[f"{mode}_selected"])
            check(f"{mode}: its lines are in sketchSelected (unselected: dimLine)",
                  leans(line1, under1, tk["selected"], tk["dimLine"]) and leans(line0, under0, tk["dimLine"], tk["selected"]),
                  info[f"{mode}_selected"])
            cc.app.key("Escape")
            cc.app.wait(50)
        else:
            check(f"{mode}: the selectable value is drawn", False)
        cc.app.finish_sketch()

        # ---- Axis labels while a plane is picked (an empty design: nothing on the axes but the origin's own)
        cc.app.show(empty)
        cc.app.view("iso")
        cc.app.mouse("move", 5, 5)
        idle = grab(f"origin_idle_{mode}")
        cc.app.command("create_sketch")
        cc.app.wait(200)
        picking = grab(f"origin_picking_{mode}")
        o = np.asarray(cc.app.project((0, 0, 0)), float)
        counts = {}
        frames = {}
        for k, name in enumerate(("X", "Y", "Z")):
            unit = [0.0, 0.0, 0.0]
            unit[k] = 1.0
            q = np.asarray(cc.app.project(tuple(unit)), float)
            frames[name] = (q - o) / max(np.linalg.norm(q - o), 1e-9), np.linalg.norm(q - o)   # its way on screen, px a mm

        def at(img, dvec, along, across):
            x = o[0] + dvec[0] * along - dvec[1] * across
            y = o[1] + dvec[1] * along + dvec[0] * across
            xi, yi = int(round(x)), int(round(y))
            return img[yi, xi] if 0 <= yi < img.shape[0] and 0 <= xi < img.shape[1] else None

        # Where the Z axis ends on screen (nothing crosses it in the iso view): its colour along its centre line from the
        # origin's dot to the first gap. The axes are all as long in the model, so the others' tips follow from it.
        zdir, zscale = frames["Z"]
        ztip = 0
        for along in range(6, 260):
            p = at(picking, zdir, along, 0)
            if p is not None and dist(p, tk["axisZ"]) < 60:
                ztip = along
            elif ztip:
                break
        for name in ("X", "Y", "Z"):
            dvec, scale = frames[name]
            colour = np.asarray(tk["axis" + name], float)
            tip = int(round(ztip * scale / zscale))
            # Past the tip, off the centre line (where the planes' edges run on, 1 px): pixels that turned the axis'
            # way (not the planes' amber) while picking, against the same view not picking.
            n_pick = n_idle = 0
            for along in range(tip + 2, tip + 24):
                for across in [k for k in range(-8, 9) if abs(k) >= 2]:
                    p, q = at(picking, dvec, along, across), at(idle, dvec, along, across)
                    if p is None:
                        continue
                    if dist(p, q) > 40 and leans(p, q, colour, TOK[mode]["datum"]):
                        n_pick += 1
                    if dist(q, colour) < 60:
                        n_idle += 1
            counts[name] = [n_pick, n_idle, tip]
            check(f"{mode}: '{name}' by its axis tip while a plane is picked (none otherwise)", n_pick >= 6 and n_idle <= 2,
                  [n_pick, n_idle, tip])
        info[f"{mode}_axis_labels"] = counts
        cc.app.key("Escape")
        cc.app.wait(100)
        cc.app.show(d)
    cc.app.theme("light")


try:
    run()
except Exception:
    traceback.print_exc()
    checks["no exception"] = False

ok = bool(checks) and all(checks.values())
print("RESULT " + json.dumps({"ok": ok, "checks": checks, "info": info, "shots": out}, default=str), flush=True)
cc.app.quit()

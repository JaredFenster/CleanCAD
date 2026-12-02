"""The origin a command shows (a plane to pick: Offset Plane's; a sketch's plane) keeps its size on screen as the view zooms,
at once (it was resized only when the browser showed it), and its axes are drawn whenever any of it is, for every command.

    cleancad --no-recover --size 1400x900 --python tests/app/origin_zoom_ui.py

Prints RESULT {..., "ok": true|false}."""
import json
import math
import os
import tempfile

import cleancad as cc

checks = {}
shots = os.environ.get("CLEANCAD_SHOTS", tempfile.gettempdir())


def red(px):
    r, g, b = px[:3]
    return r > 170 and g < 120 and b < 110


def x_axis_length(tag):
    """How far the red X axis runs on screen from the origin (logical px): walked along its direction in a screenshot."""
    path = os.path.join(shots, "origin_zoom_%s.png" % tag)
    cc.app.screenshot(path)
    ox, oy = cc.app.project((0, 0, 0))
    tx, ty = cc.app.project((1, 0, 0))
    dx, dy = tx - ox, ty - oy
    n = math.hypot(dx, dy) or 1
    dx, dy = dx / n, dy / n
    w, h = cc.app.view_size()
    last = 0
    for s in range(6, 320, 2):
        hit = False
        for off in (-1, 0, 1):
            x, y = ox + dx * s - dy * off, oy + dy * s + dx * off
            try:
                if red(cc.app.image_pixel(path, x / w, y / h)):
                    hit = True
            except Exception:
                pass
        if hit:
            last = s
    return last


try:
    d = cc.Design("origin zoom")
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), 40, 30)
    d.extrude("E", s, 10)
    cc.app.view("iso")
    cc.app.wait(200)
    cc.app.command("offset_plane")   # its first field takes a plane: the origin's planes come up, the axes with them
    cc.app.wait(200)
    lengths = {}
    for z in (1.0, 3.0, 0.5):
        cc.app.view("iso", zoom=z)
        cc.app.wait(120)
        lengths[z] = x_axis_length("%g" % z)
    print("LENGTHS", lengths)
    checks["the axes drawn with a plane field"] = all(v > 20 for v in lengths.values())
    checks["the same size on screen at every zoom"] = max(lengths.values()) - min(lengths.values()) <= 12
    cc.app.key("Escape")
    cc.app.wait(100)
    cc.app.command("create_sketch")
    cc.app.wait(100)
    lengths2 = {}
    for z in (1.0, 2.5):
        cc.app.view("iso", zoom=z)
        cc.app.wait(120)
        lengths2[z] = x_axis_length("sketch_%g" % z)
    print("LENGTHS2", lengths2)
    checks["picking a sketch plane: the axes drawn, the same size"] = all(v > 20 for v in lengths2.values()) and \
        max(lengths2.values()) - min(lengths2.values()) <= 12
    cc.app.key("Escape")
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT", json.dumps({"checks": checks, "ok": all(checks.values())}))
cc.app.quit()

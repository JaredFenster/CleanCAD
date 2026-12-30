"""Exercise the displayed sketch solution through release, undo and a blocked drag."""
import json
import math
import os
from pathlib import Path
import traceback

import cleancad as cc


checks = {}
shots = Path(os.environ["CLEANCAD_SHOTS"])


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, bool(ok), "" if ok else detail, flush=True)


def state():
    return cc.app.ui_state().get("sketch_editor") or {}


def capture(name, full=False):
    path = str(shots/(name+".png"))
    cc.app.wait(110)
    cc.app.screenshot(path, -1 if full else 0)
    return path


def begin(p):
    x, y = cc.app.project((*p, 0))
    cc.app.mouse("move", x, y)
    cc.app.mouse("press", x, y)


def drag(p, snapping=False):
    cc.app.mouse("drag", *cc.app.project((*p, 0)), modifiers="" if snapping else "alt")
    cc.app.wait(35)
    st = state()
    if "drag_points" not in st:
        print("NO DRAG", st, flush=True)
    return st["drag_points"]


def release(s, p, preview, name):
    cc.app.mouse("release", *cc.app.project((*p, 0)))
    cc.app.wait(240)
    now = s.points
    differences = {k: (xy, now.get(k)) for k, xy in preview.items()
                   if k in now and math.dist(xy, now[k]) > 1e-6}
    check(name+" holds on release", not differences and bool(preview.keys() & now.keys()), differences)


def edit(s):
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.wait(550)


def frame_check():
    w, h = cc.app.view_size()

    def green(path, x, y):
        r, g, b = cc.app.image_pixel(path, x/w, y/h)
        return g > r+45 and g > b+20

    bw = cc.app.widget_rect("browser:panel")[2]
    expanded = capture("browser-expanded")
    capture("browser-window", True)
    check("frame at browser edge", green(expanded, bw+1, h/2), bw)
    cc.app.mouse("click", 9, 9, widget="browser:collapse")
    cc.app.wait(150)
    folded = capture("browser-folded")
    capture("folded-window", True)
    check("frame returns to left when folded", green(folded, 1, h/2) and not green(folded, bw+1, h/2))
    cc.app.mouse("click", 9, 9, widget="browser:collapse")
    cc.app.wait(150)
    check("frame restored on expansion", green(capture("browser-restored"), bw+1, h/2))


try:
    cc.app.projection("orthographic")
    d = cc.Design("Drag test")
    cc.app.command("create_sketch")
    cc.app.wait(300)
    for view in ("iso", "front", "top", "right"):
        cc.app.view(view)
        cc.app.wait(180)
        capture("origin-"+view)
    cc.app.key("Escape")
    cc.app.wait(150)
    s = d.sketch("Bar", "XY")
    l = s.line((-20, -8), (8, -8))
    s.horizontal(l)
    s.distance(l, value="28 mm")
    anchor = s.point((23, 20), hold=True)
    s.point((-45, -30), hold=True)
    s.point((45, 30), hold=True)
    edit(s)
    frame_check()
    before = s.points
    begin((8, -8))
    errors = []
    for p in [(11, -5), (16, 0), (20, 7), (14, 4), (14, 4)]:
        preview = drag(p)
        errors.append(math.dist(preview[l.p1], p))
    check("horizontal bar tracks cursor", max(errors) < .25, errors)
    check("linked endpoint stays level", abs(preview[l.p0][1]-preview[l.p1][1]) < 1e-6, preview)
    check("no drift at rest", all(drag(p) == preview for _ in range(5)))
    release(s, p, preview, "bar")
    d.undo()
    cc.app.wait(230)
    check("undo restores complete bar", s.points == before, s.points)
    begin((8, -8))
    preview = drag((23, 20), True)
    release(s, (23, 20), preview, "snap")
    check("snap persists", any(c["type"] == "coincident" and anchor in c["refs"] and l.p1 in c["refs"]
                               for c in s._data()["constraints"]), s._data())
    cc.app.finish_sketch()

    # A free length-constrained link turns along the path of the drag.
    # Solving again from the press with just the final endpoint gives a
    # different angle even though both answers satisfy the dimension.
    d = cc.Design("Swept link")
    s = d.sketch("Link", "XY")
    l = s.line((-12, -7), (8, -7))
    s.distance(l, value="20 mm")
    s.fix(s.point((-45, -30)), s.point((45, 30)))
    edit(s)
    begin((8, -7))
    errors = []
    for p in [(16, -3), (19, 12), (9, 16), (3, 9)]:
        preview = drag(p)
        errors.append(math.dist(preview[l.p1], p))
    check("link endpoint stays at cursor around bends", max(errors) < .25, errors)
    check("link keeps its length", abs(math.dist(preview[l.p0], preview[l.p1])-20) < 1e-6)
    release(s, p, preview, "rotated free link")
    cc.app.finish_sketch()
    d = cc.Design("Lever")
    s = d.sketch("Pivot", "XY")
    arm = s.line((0, 0), (24, 0))
    s.fix(s.point((-45, -30)), s.point((45, 30)))
    edit(s)
    begin((12, 0))
    preview = drag((15, 7))
    check("grabbed midpoint follows the cursor", math.dist(preview[arm.p1], (30, 14)) < .4, preview)
    release(s, (15, 7), preview, "anchored line")
    cc.app.finish_sketch()

    d = cc.Design("Tangency")
    s = d.sketch("Tangent", "XY")
    circle = s.circle((0, 0), r=10)
    l = s.line((0, 10), (20, 10))
    s.fix(l.p0)
    s.tangent(l, circle)
    s.fix(s.point((-45, -25)), s.point((45, 25)))
    edit(s)
    capture("tangent")
    begin((20, 10))
    preview = drag((13, 17))
    check("tangent follows permitted direction", abs(preview[l.p1][0]-13) < .25 and
          abs(preview[l.p1][1]-10) < 1e-4, preview)
    preview = drag((-12, 10))
    check("blocked tangent stays on its side", preview[l.p1][0] > 0, preview)
    check("blocked handle does not creep", all(drag((-12, 10)) == preview for _ in range(6)))
    preview = drag((18, 10))
    release(s, (18, 10), preview, "tangent")
    check("tangent recovers when cursor returns", abs(s.points[l.p1][0]-18) < .25, s.points)
    cc.app.finish_sketch()

    d = cc.Design("Pulley Pair")
    s = d.sketch("Belt", "XY")
    fixed = s.circle((0, 0), r=10)
    moving = s.circle((40, 0), r=10)
    for y in (-10, 10):
        span = s.line((0, y), (40, y))
        s.coincident(span.p0, fixed)
        s.coincident(span.p1, moving)
        s.tangent(span, fixed)
        s.tangent(span, moving)
    edit(s)
    begin((40, 0))
    errors = []
    for p in [(38, 3), (36, 6), (33, 8), (32, -3), (36, -8)]:
        preview = drag(p, snapping=True)
        errors.append(math.dist(preview[moving.center], p))
    at_rest = preview
    check("no drift in tangent chain with snapping enabled",
          all(drag(p, snapping=True) == at_rest for _ in range(4)))
    check("pulley with four tangencies follows cursor", max(errors) < .25, errors)
    release(s, p, preview, "pulley sketch with two tangent spans")
    check("all four tangent relationships still hold", s.status()["solved"])
    cc.app.finish_sketch()

    # A diameter from a centred midline fixes the corner's X. Small sideways
    # errors during a height drag must not accumulate in the midline endpoints.
    d = cc.Design("Diameter drag")
    s = d.sketch("Profile", "XY")
    axis = s.line((0, -35), (0, 35))
    s._edit("Centerline", patch={str(axis): {"centerline": True}})
    s.midpoint("O", axis)
    s.vertical(axis)
    top, side, base = s.polyline((0, 8), (36, 8), (36, -14), (0, -14))
    s.horizontal(top)
    s.perpendicular(side, top)
    s.perpendicular(base, side)
    s.coincident(top.p0, axis)
    s.coincident(base.p1, axis)
    s._edit("Diameter", add={"dimensions": [{"id": "$k", "type": "distance", "doubled": True,
                                             "refs": [str(side), str(axis)], "value": "72 mm",
                                             "off": [5, 12]}]})
    edit(s)
    before = s.points
    begin(before[side.p1])
    errors, drift = [], []
    for p in [(37, -20), (34, -10), (37, -17), (33, -7), (37, -18)] * 3:
        preview = drag(p)
        errors.append(math.dist(preview[side.p1], (36, p[1])))
        drift.extend(math.dist(preview[k], before[k]) for k in (axis.p0, axis.p1, top.p0, top.p1))
    check("diameter holds X and height follows Y", max(errors) < .25, errors)
    check("midline and opposite edge stay put on repeated drags", max(drift) < 1e-6, max(drift))
    release(s, p, preview, "diameter constrained corner")
    # The frame turns from the first end of the side to the far end of
    # the axis. Only its midpoint moves here, by a quarter of the drag.
    a, b = before[side.p0], before[axis.p1]
    ux, uy = ((b[i] - a[i]) / math.dist(a, b) for i in (0, 1))
    shift = (s.points[side.p1][1] - before[side.p1][1]) / 4
    offset = s._data()["dimensions"][-1]["off"]
    check("diameter label stays anchored to axis", math.dist(offset, (5 - uy*shift, 12 - ux*shift)) < 1e-6, offset)
    check("diameter survives drag", s.status()["solved"] and not s.dimensions[-1]["driven"] and
          abs(s.dimensions[-1]["value"] - 72) < 1e-6)
    cc.app.finish_sketch()

    d = cc.Design("Circle")
    s = d.sketch("Rim", "XY")
    c = s.circle((6, 3))
    s.fix(s.point((-30, -20)), s.point((30, 20)))
    edit(s)
    begin((11, 3))
    preview = drag((18, 3))
    radius = state()["drag_radii"][c]
    check("rim follows cursor with stationary centre", abs(radius-12) < .25 and
          math.dist(preview[c.center], (6, 3)) < 1e-6, (radius, preview))
    release(s, (18, 3), preview, "circle")
    check("rim radius saved exactly", abs(s.curves[0]["radius"] - radius) < 1e-6, s.curves)
    begin((6, 3))
    drag((8, 7))
    cc.app.key("Escape")
    cc.app.mouse("release", *cc.app.project((8, 7, 0)))
    cc.app.wait(140)
    check("escape cancels drag", math.dist(s.points[c.center], (6, 3)) < 1e-6 and "drag_points" not in state())
except Exception:
    traceback.print_exc()
    checks["completed"] = False
print("RESULT "+json.dumps(dict(ok=all(checks.values()), checks=len(checks), failed=[k for k,v in checks.items() if not v])))
cc.app.quit()

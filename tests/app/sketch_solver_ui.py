"""The sketch solver and the Dimension tool as used in the window (SolidCraft's): a dimension's value typed into its box
moves the sketch as little as it must and keeps it on its branch, a big change stepped there; a value that can't be met
that way is refused, the sketch as it was, the reason said; a drag holds the cursor in steps (a long move in several);
the Dimension tool on a slanted line gives its length while the value is across from it, the horizontal or vertical
distance once pulled past an end; entering a sketch on a tilted plane looks at it square-on, its +X right and +Y up.

    cleancad --no-recover --size 1400x900 --python tests/app/sketch_solver_ui.py

Screenshots go to $CLEANCAD_SHOTS (else the temp folder): sketch_solver_tilted.png. Prints RESULT {..., "ok": true|false}."""
import json
import math
import os
import tempfile

import cleancad as cc

checks = {}
info = {}
shots = os.environ.get("CLEANCAD_SHOTS", tempfile.gettempdir())


def state():
    return cc.app.ui_state().get("sketch_editor", {})


def edit_value(s, dim_id, text):
    """Double-clicks a dimension's value, types `text`, Enter."""
    x, y = cc.app.dimension_label(dim_id)
    cc.app.mouse("move", x, y)
    cc.app.wait(50)
    cc.app.mouse("double", x, y)
    cc.app.wait(150)
    cc.app.type(text)   # (its value selected: typing replaces it)
    cc.app.key("Return")
    cc.app.wait(250)


def dim_of(s, param):
    for k in s._data().get("dimensions", []):
        if k.get("value") == param:
            return k["id"]
    return None


try:
    d = cc.Design("solver_ui")
    s = d.sketch("s", "XY")
    # A triangle: AB along X from the origin (40), the apex up, AC = BC = 30.
    ab = s.line((0, 0), (40, 0))
    bc = s.line(ab.p1, (20, 22))
    ca = s.line(bc.p1, ab.p0)
    s.horizontal(ab)
    pab = s.distance(ab, value="40 mm")
    s.distance(bc, value="30 mm")
    s.distance(ca, value="30 mm")
    # A free line off to the side: nothing to do with the triangle, it stays put.
    free = s.line((-60, -40), (-20, -35))
    where = (s.points[free.p0], s.points[free.p1])
    # The flip case: P 10 above a fixed line and 34 from a fixed point Q below it.
    fl = s.line((-50, -80), (50, -80))
    s.fix(fl.p0, fl.p1)
    q = s.point((0, -100))
    s.fix(q)
    p = s.point((16, -70))
    s.distance(p, fl, value="10 mm")
    ppq = s.distance(p, q, value="34 mm")
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.command("snap_to_grid")
    cc.app.wait(300)

    # A big change typed into AB's value: the apex stays up, the free line where it was.
    edit_value(s, dim_of(s, pab), "58")
    apex = s.points[bc.p1]
    info["apex_58"] = apex
    checks["AB to 58: done, the apex still up"] = abs(s.points[ab.p1][0] - 58) < 1e-6 and apex[1] > 0
    edit_value(s, dim_of(s, pab), "8")
    apex = s.points[bc.p1]
    checks["AB to 8: done, the apex still up"] = abs(s.points[ab.p1][0] - 8) < 1e-6 and apex[1] > 0
    checks["... the free line didn't move"] = (s.points[free.p0], s.points[free.p1]) == where
    # A value only met with P across the line: refused, nothing moved, said.
    before = dict(s.points)
    edit_value(s, dim_of(s, ppq), "12")
    said = cc.app.widget_text("prompt:text")
    info["refused"] = said
    cc.app.key("Escape")   # (its box, open again with the value, for another go)
    cc.app.wait(100)
    checks["PQ to 12 (only across the line): refused, the sketch as it was"] = s.points == before and \
        ("flip the sketch over" in said or "can't be solved" in said)

    # A long fast drag of the apex of a fresh, undimensioned triangle: held in steps.
    t1 = s.line((100, 0), (140, 0))
    t2 = s.line(t1.p1, (120, 20))
    s.line(t2.p1, t1.p0)
    s.distance(t1, value="40 mm")
    cc.app.wait(200)
    x0, y0 = cc.app.project((120, 20, 0))
    x1, y1 = cc.app.project((125, 60, 0))
    cc.app.mouse("move", x0, y0)
    cc.app.mouse("press", x0, y0)
    cc.app.mouse("drag", x0 + 3, y0 - 3)
    cc.app.mouse("drag", x1, y1)
    steps = state().get("drag_steps", 0)
    cc.app.mouse("release", x1, y1)
    cc.app.wait(250)
    info["drag_steps"] = steps
    checks["a long drag move: held in several steps"] = steps > 1
    apex2 = s.points[t2.p1]
    checks["... the apex where it was let go"] = abs(apex2[0] - 125) < 0.5 and abs(apex2[1] - 60) < 0.5
    checks["... the base kept its 40"] = abs(math.dist(s.points[t1.p0], s.points[t1.p1]) - 40) < 1e-6

    # The Dimension tool on a slanted line (bc of the triangle, from (8, 0) up to the apex).
    sl = s.line((-40, 40), (-10, 60))
    cc.app.sketch_tool("dimension")
    mx, my = cc.app.project((-25, 50, 0))
    cc.app.mouse("move", mx, my)
    cc.app.mouse("click", mx, my)
    cc.app.wait(100)
    def preview_at(u, v):
        x, y = cc.app.project((u, v, 0))
        cc.app.mouse("move", x, y)
        cc.app.wait(60)
        return (state().get("dimension_preview") or {}).get("orient")
    info["orients"] = [preview_at(-30, 58), preview_at(-8, 75), preview_at(5, 60), preview_at(-48, 30)]
    checks["across from it: its length (aligned)"] = info["orients"][0] == "aligned"
    checks["pulled up past its top end: horizontal"] = info["orients"][1] == "horizontal"
    checks["pulled right past its top end: vertical"] = info["orients"][2] == "vertical"
    checks["pulled down past its bottom end: horizontal"] = info["orients"][3] == "horizontal"
    nd = len(s._data().get("dimensions", []))
    x, y = cc.app.project((-8, 75, 0))
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(150)
    cc.app.key("Return")   # (its value as it measures)
    cc.app.wait(200)
    dims = s._data().get("dimensions", [])
    checks["placed there: a horizontal dimension of the line, 30"] = len(dims) == nd + 1 and dims[-1].get("orient") == "horizontal" \
        and abs(next(x["value"] for x in s.dimensions if x["id"] == dims[-1]["id"]) - 30) < 1e-6
    cc.app.key("Escape")
    cc.app.key("Escape")
    cc.app.finish_sketch()

    # A sketch on a tilted plane: seen square-on, +X right, +Y up.
    pl = d.plane("Tilted", type="angle", axis="X", base="XY", angle="35 deg")
    t = d.sketch("t", pl)
    t.line((0, 0), (20, 10))
    cc.app.view("iso")
    cc.app.edit_sketch(t)
    cc.app.wait(1200)   # (the flight there)
    fr = state().get("frame", {})
    o, xd, yd = fr.get("origin"), fr.get("x"), fr.get("y")
    def scr(v):
        return cc.app.project(tuple(o[k] + v[0] * xd[k] + v[1] * yd[k] for k in range(3)))
    p0, px, py = scr((0, 0)), scr((20, 0)), scr((0, 20))
    vx = (px[0] - p0[0], px[1] - p0[1])
    vy = (py[0] - p0[0], py[1] - p0[1])
    info["tilted"] = {"x": vx, "y": vy, "frame": fr}
    cc.app.screenshot(os.path.join(shots, "sketch_solver_tilted.png"))
    lx, ly = math.hypot(*vx), math.hypot(*vy)
    checks["tilted plane: +X to the right on screen"] = vx[0] > 0 and abs(vx[1]) < 0.02 * lx
    checks["tilted plane: +Y straight up on screen"] = vy[1] < 0 and abs(vy[0]) < 0.02 * ly
    checks["tilted plane: square-on (X and Y the same length on screen)"] = abs(lx - ly) < 0.03 * max(lx, ly)
    cc.app.finish_sketch()
    cc.app.view("front")
    cc.app.wait(800)
    checks["a standard view afterwards: no roll left"] = abs(cc.app.project((0, 0, 0))[0] - cc.app.project((0, 0, 30))[0]) < 1
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

ok = bool(checks) and all(checks.values())
print("RESULT " + json.dumps({"checks": checks, "info": info, "ok": ok}, default=str))
cc.app.quit()

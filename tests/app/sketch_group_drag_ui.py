"""Translate mixed window and Ctrl selections, including constrained groups."""
import json
import math
import os
from pathlib import Path
import traceback

import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, bool(ok), "" if ok else str(detail)[:500], flush=True)


def edit(s):
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.wait(480)


def mouse(action, point, mods=""):
    cc.app.mouse(action, *cc.app.project((*point, 0)), modifiers=mods)


def select(a, b):
    mouse("move", a)
    mouse("press", a)
    mouse("drag", b)
    mouse("release", b)
    cc.app.wait(150)


def pick(pos, mods=""):
    mouse("move", pos)
    mouse("click", pos, mods)
    cc.app.wait(55)


def translate(s, name, src, dest, members, expected, alt=False, cancel=False):
    start = s.points
    mouse("move", src)
    mouse("press", src)
    for t in (0.4, 1):
        at = tuple(a + (b-a)*t for a, b in zip(src, dest))
        mouse("drag", at, "alt" if alt else "")
        cc.app.wait(50)
    state = cc.app.ui_state()["sketch_editor"]
    preview = state.get("drag_points", {})
    check(name + " grabs group", state.get("group_drag") and set(members).issubset(preview), preview)
    if members and set(members).issubset(preview):
        offsets = [(preview[k][0]-start[k][0], preview[k][1]-start[k][1]) for k in members]
        check(name + " translates rigidly", all(math.dist(v, offsets[0]) < 1e-6 for v in offsets), offsets)
        check(name + " follows pointer within constraints", math.dist(offsets[0], expected) < .35, offsets[0])
    if cancel:
        cc.app.key("Escape")
    mouse("release", dest)
    cc.app.wait(240)
    target = start if cancel else preview
    now = s.points
    check(name + " holds on release", target and all(math.dist(now[k], v) < 1e-6 for k, v in target.items()), now)
    check(name + " leaves unrelated points alone",
          all(math.dist(start[k], now[k]) < 1e-6 for k in start if k not in members), now)
    return state


try:
    cc.app.projection("orthographic")
    d = cc.Design("Mixed group")
    s = d.sketch("Shapes", "XY")
    ln = s.line((-24, 6), (-8, 6))
    arc = s.arc((-8, 12), ln.p1, (-2, 12))
    s.tangent(ln, arc)
    s.horizontal(ln)
    circle = s.circle((12, 9))
    s.spline((-20, 20), (-6, 26), (8, 16), (20, 19))
    members = set(s._data()["points"])
    s.line((-42, -20), (-26, -17))
    s.point((-55, -40), hold=True)
    s.point((55, 40), hold=True)
    edit(s)
    start = s.points
    relations = s._data()["constraints"]
    select((-31, 31), (23, 2))
    st = translate(s, "circle rim", (17, 9), (25, -1), members, (8, -10))
    radius = next(c["radius"] for c in s.curves if c["id"] == circle)
    check("no resizing", abs(radius-5) < 1e-7 and abs(st["drag_radii"][circle]-5) < 1e-7, radius)
    check("no permanent group constraints", s._data()["constraints"] == relations and s.status()["solved"], s._data())
    moved = s.points
    d.undo()
    cc.app.wait(160)
    check("one undo restores all", all(math.dist(start[k], p) < 1e-6 for k,p in s.points.items()), s.points)
    d.redo()
    cc.app.wait(160)
    check("one redo restores all", all(math.dist(moved[k], p) < 1e-6 for k,p in s.points.items()), s.points)
    cc.app.finish_sketch()
    path = str(Path(os.environ["CLEANCAD_SHOTS"]) / "group.ccd")
    d.save(path)
    again = cc.Sketch(cc.open(path, show=False), s.id)
    check("saved group maintains offsets", all(math.dist(moved[k], p) < 1e-6 for k,p in again.points.items()))

    d = cc.Design("Guided group")
    s = d.sketch("Shapes", "XY")
    line = s.line((-27, 4), (-9, 4))
    arc = s.arc((13, 11), (20, 11), (13, 18))
    members = set(s._data()["points"])
    anchor = s.point((-44, 4), hold=True)
    s.horizontal(line.p0, anchor)
    s.point((-55, -40), hold=True)
    s.point((55, 40), hold=True)
    edit(s)
    pick((-18, 4))
    pick((13+7/math.sqrt(2), 11+7/math.sqrt(2)), "ctrl")
    translate(s, "shared freedom", (-9, 4), (3, 13), members, (12, 0), alt=True)
    translate(s, "cancel", (-6, 4), (-14, -4), members, (-8, 0), alt=True, cancel=True)
    s.fix(line.p0)
    cc.app.wait(190)
    pick((-6, 4))
    pick((25+7/math.sqrt(2), 11+7/math.sqrt(2)), "ctrl")
    translate(s, "fixed member", (-6, 4), (-14, -4), members, (0, 0), alt=True)
    cc.app.finish_sketch()
except Exception:
    traceback.print_exc()
    checks["completed"] = False

print("RESULT", json.dumps({"ok": all(checks.values()), "checks": len(checks),
                            "failed": [k for k, v in checks.items() if not v]}))
cc.app.quit()

"""Explicit inner and outer tangencies on arc pairs during placement and editing."""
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
    print("CHECK", name, bool(ok), "" if ok else str(detail)[:600], flush=True)


def click(at, button="left"):
    cc.app.mouse("move", *at)
    cc.app.wait(40)
    cc.app.mouse("click", *at, button=button)
    cc.app.wait(90)


def choose(at, option):
    click(at, "right")
    cc.app.mouse("trigger", 0, 0, button=option, widget="sketch:dimension_menu")
    cc.app.wait(160)


def preview(at, side, value):
    choose(at, "Tangent " + side)
    p = cc.app.ui_state()["sketch_editor"]["dimension_preview"]
    check(f"preview {side} {value}", p and p["edge"] == side.lower() and abs(p["value"]-value) < 1e-5, p)
    cc.app.screenshot(str(shots / f"span-{side}-{value}.png"))


def edit(s):
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.wait(480)
    cc.app.sketch_tool("dimension")


def stored(s):
    return next(k for k in s._data()["dimensions"] if "edge" in k)


def measured(s):
    key = stored(s)["id"]
    return next(k["value"] for k in s.dimensions if k["id"] == key)


try:
    cc.app.projection("orthographic")
    d = cc.Design("Arc dimensions")
    s = d.sketch("Arcs", "XY")
    a = s.arc((-15, 0), (-15, 6), (-15, -6))
    b = s.arc((15, 0), (15, -4), (15, 4))
    s.radius(a, 6)
    s.radius(b, 4)
    s.horizontal(a.center, b.center)
    s.point((-38, -24), hold=True)
    s.point((38, 24), hold=True)
    edit(s)
    click(cc.app.project((-21, 0, 0)))
    click(cc.app.project((19, 0, 0)))
    pos = cc.app.project((1, 16, 0))
    preview(pos, "Inner", 20)
    preview(pos, "Outer", 40)
    click(pos)
    cc.app.type("45")
    cc.app.key("Return")
    cc.app.wait(240)
    check("outer drives separation", stored(s).get("side") == 2 and
          abs(math.dist(s.points[a.center], s.points[b.center])-35) < 1e-5, s.points)
    cc.app.sketch_tool("select")
    key = stored(s)["id"]
    shape = s.points
    for mode, size in (("Tangent Inner", 25), ("Aligned", 25), ("Tangent Outer", 45),
                       ("Horizontal", 45), ("Center", 35), ("Tangent Inner", 25)):
        choose(cc.app.dimension_label(key), mode)
        check(f"{len(checks)} edit {mode}", abs(measured(s)-size) < 1e-5 and
              all(math.dist(shape[k], v) < 1e-5 for k,v in s.points.items()), (stored(s), measured(s)))
    cc.app.finish_sketch()
    file = str(shots / "arc-spans.ccd")
    d.save(file)
    again = cc.Sketch(cc.open(file, show=False), s.id)
    check("inner survives reopening", abs(measured(again)-25) < 1e-5 and stored(again).get("side") == 1,
          stored(again))

    d = cc.Design("Concentric arcs")
    s = d.sketch("Nested", "XY")
    a = s.arc((4, 0), (4, 5), (4, -5))
    b = s.arc((4, 0), (4, 12), (4, -12))
    s.concentric(a, b)
    s.point((-28, -22), hold=True)
    s.point((28, 22), hold=True)
    edit(s)
    click(cc.app.project((-1, 0, 0)))
    click(cc.app.project((-8, 0, 0)))
    pos = cc.app.project((-14, 9, 0))
    preview(pos, "Outer", 17)
    preview(pos, "Inner", 7)
    click(pos)
    cc.app.key("Return")
    cc.app.wait(220)
    check("concentric inner gap", abs(measured(s)-7) < 1e-5, stored(s))
    cc.app.finish_sketch()
except Exception:
    traceback.print_exc()
    checks["completed"] = False

print("RESULT", json.dumps({"ok": all(checks.values()), "checks": len(checks),
                            "failed": [k for k, v in checks.items() if not v]}))
cc.app.quit()

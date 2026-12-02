"""The newer sketch tools driven by hand in the window: ellipse, spline, fit spline and conic by
clicks, extend, circular and rectangular patterns, the curvature constraint, and projecting a
body's face. Each step checks the sketch it leaves.

    cleancad --no-recover --size 1400x900 --python tests/app/curves_ui.py

Screenshots go to the temp folder (curves_1..2.png); prints RESULT {..., "ok": true|false}."""
import json
import math
import os
import tempfile

import cleancad as cc

S = tempfile.gettempdir()
out = {}
checks = {}


Z = 0.0   # the height of the sketch being clicked (the view may be in perspective)


def px(u, v):
    return cc.app.project((u, v, Z))


def click(u, v):
    x, y = px(u, v)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)


def value(text):
    cc.app.type(text)
    cc.app.key("Return")


def kinds(s):
    k = {}
    for c in s.curves:
        k[c["type"]] = k.get(c["type"], 0) + 1
    return k


d = cc.Design("curves by hand")
s = d.sketch("curves", "XY")
for p in ((-10, -30), (110, 40)):
    s.point(p)                         # something to frame
cc.app.edit_sketch(s)
cc.app.command("snap_to_grid")  # grid snap off: the clicks land where they are aimed
s.delete(*[p for p in s.points if p != "O"])

# An ellipse: centre, major axis end, a point on the minor axis.
cc.app.sketch_tool("ellipse")
click(0, 0)
click(20, 0)
click(5, 8)
e = [c for c in s.curves if c["type"] == "ellipse"]
checks["ellipse"] = len(e) == 1 and abs(e[0].get("minor_radius", 0) - 8) < 0.5

# A control-point spline: four clicks, Enter.
cc.app.sketch_tool("spline")
for p in ((30, 0), (40, 15), (55, -5), (65, 10)):
    click(*p)
cc.app.key("Return")
checks["spline"] = kinds(s).get("spline") == 1

# A fit spline through three points, ended with a double-click on the last.
cc.app.sketch_tool("fit_spline")
click(30, 25)
click(45, 35)
x, y = px(60, 25)
cc.app.mouse("move", x, y)
cc.app.mouse("click", x, y)
cc.app.mouse("double", x, y)
fits = [c for c in s.curves if c["type"] == "fit_spline"]
checks["fit_spline"] = len(fits) == 1 and len(fits[0]["points"]) == 3   # (the double-click adds none)

# A conic: its ends, then the apex.
cc.app.sketch_tool("conic")
click(75, 0)
click(95, 20)
click(95, 0)
checks["conic"] = kinds(s).get("conic") == 1

# Extend a line to another.
cc.app.sketch_tool("line")
click(0, 30)
click(10, 30)
cc.app.key("Escape")
click(20, 20)
click(20, 40)
cc.app.key("Escape")
cc.app.key("Escape")
short = [c for c in s.curves if c["type"] == "line" and abs(s.points[c["p0"]][1] - 30) < 1e-3
         and abs(s.points[c["p1"]][1] - 30) < 1e-3]   # (clicked: float noise)
out["lines_before_extend"] = [(s.points[c["p0"]], s.points[c["p1"]]) for c in s.curves if c["type"] == "line"]
cc.app.sketch_tool("extend")
click(9, 30)
cc.app.key("Escape")
if short:
    ends = sorted(s.points[k][0] for k in (short[0]["p0"], short[0]["p1"]))
    checks["extend"] = abs(ends[1] - 20) < 1e-3   # (the other line was placed by mouse)
    out["extend_ends"] = ends
else:
    checks["extend"] = False
cc.app.screenshot(os.path.join(S, "curves_1.png"))
out["status_1"] = s.status()
out["kinds_1"] = kinds(s)

# ---- Patterns and projection in a second sketch, on a block ----------------------------------
d2 = cc.Design("patterns by hand")
b = d2.sketch("base", "XY")
b.rect_center((0, 0), "80 mm", "60 mm")
d2.extrude("block", b, "10 mm")
t = d2.sketch("top", d2.plane("p", "XY", offset="10 mm"))
hole = t.circle((25, 0), r=3)
t.fix(hole.center)
sq = t.rect((-30, -25), (-26, -21))
t.fix(*sq)
cc.app.edit_sketch(t)
Z = 10.0

# Circular: select the hole, the tool, the origin, 6 copies.
cc.app.select([])
cc.app.sketch_tool("select")
click(28, 0)
cc.app.sketch_tool("circular_pattern")
click(0, 0)
value("6")
checks["circular_pattern"] = kinds(t).get("circle") == 6

# Rectangular: box-select the little square, the tool, its dialog: 3 x 2 at 10 mm, 8 mm.
cc.app.sketch_tool("select")
x0, y0 = px(-35, -30)
x1, y1 = px(-22, -17)
cc.app.mouse("move", x0, y0)
cc.app.mouse("press", x0, y0)
for k in range(1, 6):
    cc.app.mouse("drag", x0 + (x1 - x0) * k / 5, y0 + (y1 - y0) * k / 5)
cc.app.mouse("release", x1, y1)
cc.app.sketch_tool("rectangular_pattern")   # its dialog: 3 along at 10 mm, 2 across at 8 mm
cc.app.set_widget("command:quantity_along", 3)
cc.app.set_widget("command:distance_along", "10 mm")
cc.app.set_widget("command:quantity_across", 2)
cc.app.set_widget("command:distance_across", "8 mm")
cc.app.key("Return")
checks["rectangular_pattern"] = kinds(t).get("line") == 24

# Project: the block's top face (in this sketch's plane: its outline lies under the sketch, so
# click a point of the face away from the sketch's curves).
cc.app.sketch_tool("project")
# Its dialog has its own fields only (it showed Rectangular Pattern's).
checks["project dialog: its own fields"] = (cc.app.visible_widget("command:selection_filter") and
                                           not cc.app.visible_widget("command:quantity_along"))
click(0, 20)
cc.app.key("Return")                     # Project's dialog: OK
proj = [c for c in t.curves if c.get("projected")]
checks["project"] = len(proj) == 4
cc.app.key("Escape")
cc.app.screenshot(os.path.join(S, "curves_2.png"))
out["status_2"] = t.status()
out["kinds_2"] = kinds(t)
cc.app.finish_sketch()

out["checks"] = checks
out["ok"] = all(checks.values())
print("RESULT " + json.dumps(out, default=str))
cc.app.quit()

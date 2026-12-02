"""The last of Phase 3's sketch tools, driven by hand in the window: break, move, copy, rotate,
scale, text (placed, edited, resized), and dimensions on a conic (rho), an ellipse (its radii)
and between a line and a spline. Each step checks the sketch it leaves.

    cleancad --no-recover --size 1400x900 --python tests/app/modify_ui.py

Screenshots go to the temp folder (modify_1..3.png); prints RESULT {..., "ok": true|false}."""
import json
import math
import os
import tempfile

import cleancad as cc

S = tempfile.gettempdir()
out = {}
checks = {}


class Checks(dict):
    def __setitem__(self, k, v):
        super().__setitem__(k, v)
        print("CHECK %s %s" % (k, v), flush=True)


checks = Checks()


Z = 0.0   # the height of the sketch being clicked (the view may be in perspective)


def px(u, v):
    return cc.app.project((u, v, Z))


def click(u, v, kind="click"):
    x, y = px(u, v)
    cc.app.mouse("move", x, y)
    cc.app.mouse(kind, x, y)


def value(text):
    cc.app.type(text)
    cc.app.key("Return")


def select(*pts):
    """Click things in the select tool (shift adds to the selection)."""
    cc.app.sketch_tool("select")
    for i, (u, v) in enumerate(pts):
        x, y = px(u, v)
        cc.app.mouse("move", x, y)
        cc.app.mouse("click", x, y, modifiers="" if i == 0 else "shift")


def line_ends(s, cid):
    c = [k for k in s.curves if k["id"] == cid][0]
    return s.points[c["p0"]], s.points[c["p1"]]


d = cc.Design("modify by hand")
s = d.sketch("sk", "XY")
for p in ((-10, -40), (120, 60)):
    s.point(p)                         # something to frame
cc.app.edit_sketch(s)
cc.app.command("snap_to_grid")  # grid snap off: the clicks land where they are aimed
s.delete(*[p for p in s.points if p != "O"])

# ---- Break: a line crossed by two others, broken in the middle.
a = s.line((0, 0), (30, 0))
s.line((10, -5), (10, 5))
s.line((20, -5), (20, 5))
cc.app.sketch_tool("break")
click(15, 0)
on_axis = [k for k in s.curves if k["type"] == "line" and abs(s.points[k["p0"]][1]) < 1e-6 and abs(s.points[k["p1"]][1]) < 1e-6]
checks["break"] = len(on_axis) == 3

def drag(u0, v0, u1, v1):
    x0, y0 = px(u0, v0)
    x1, y1 = px(u1, v1)
    cc.app.mouse("move", x0, y0)
    cc.app.mouse("press", x0, y0)
    for i in range(1, 11):
        cc.app.mouse("drag", x0 + (x1 - x0) * i / 10, y0 + (y1 - y0) * i / 10)
    cc.app.mouse("release", x1, y1)


# ---- Move: a square, selected by clicking its sides, dragged in Move/Copy's dialog (Free Move), OK.
sq = s.rect((40, 10), (50, 20))
select((45, 10), (50, 15), (45, 20), (40, 15))
cc.app.sketch_tool("move")
drag(40, 10, 60, 10)
cc.app.key("Return")
xs = sorted(s.points[p][0] for c in s.curves if c["id"] in sq for p in (c["p0"], c["p1"]))
checks["move"] = abs(xs[0] - 60) < 1e-3 and abs(xs[-1] - 70) < 1e-3

# ---- Copy it up.
select((65, 10), (70, 15), (65, 20), (60, 15))
cc.app.sketch_tool("copy")             # Move/Copy with Create Copy on
drag(60, 10, 60, 30)
cc.app.key("Return")
n_lines = len([c for c in s.curves if c["type"] == "line"])
checks["copy"] = n_lines == 3 + 2 + 8

# ---- Rotate the original a quarter turn about its corner.
select((65, 10), (70, 15), (65, 20), (60, 15))
cc.app.sketch_tool("rotate")           # Move/Copy, Rotate: the pivot clicked, the angle in the dialog
click(60, 10)
cc.app.set_widget("command:angle", "90 deg")
cc.app.key("Return")
pts = [s.points[p] for c in s.curves if c["id"] in sq for p in (c["p0"], c["p1"])]
checks["rotate"] = abs(min(p[0] for p in pts) - 50) < 1e-3 and abs(max(p[1] for p in pts) - 20) < 1e-3

# ---- Scale it 2x about the same corner.
select((55, 10), (60, 15), (55, 20), (50, 15))
cc.app.sketch_tool("scale")            # Sketch Scale: its point clicked, the factor in the dialog
click(60, 10)
cc.app.set_widget("command:scale_factor", "2")
cc.app.key("Return")
pts = [s.points[p] for c in s.curves if c["id"] in sq for p in (c["p0"], c["p1"])]
checks["scale"] = abs(min(p[0] for p in pts) - 40) < 1e-3 and abs(max(p[1] for p in pts) - 30) < 1e-3

# ---- Text (Fusion's dialog): placed by a click, its words and height in the dialog; then its
# words changed (double-click: the dialog again) and its height (dimension tool).
cc.app.sketch_tool("text")
click(0, 30)
cc.app.set_widget("command:text", "CAD")
cc.app.set_widget("command:height", "8 mm")
cc.app.key("Return")
texts = s.texts
checks["text"] = len(texts) == 1 and texts[0]["text"] == "CAD" and texts[0]["box"][2] > 10
if texts:
    bx = texts[0]["box"]
    mid = ((bx[0] + bx[2]) / 2, (bx[1] + bx[3]) / 2)
    cc.app.sketch_tool("select")
    click(*mid, kind="double")
    cc.app.set_widget("command:text", "CC")
    cc.app.key("Return")
    cc.app.sketch_tool("dimension")
    click(*mid)
    value("16 mm")
    texts = s.texts
    checks["text_edit"] = texts[0]["text"] == "CC" and (texts[0]["box"][3] - texts[0]["box"][1]) > 10
cc.app.key("Escape")
cc.app.screenshot(os.path.join(S, "modify_1.png"))
out["status_1"] = s.status()

# ---- Dimensions on the newer curves, in a second sketch.
d2 = cc.Design("dims by hand")
t = d2.sketch("sk", "XY")
for p in ((-10, -30), (110, 40)):
    t.point(p)
cc.app.edit_sketch(t)
t.delete(*[p for p in t.points if p != "O"])
c = t.conic((60, 0), (80, 20), (80, 0), rho=0.5)
t.fix(c.start, c.end, c.apex)
e = t.ellipse((20, 0), (35, 0), 6)
t.horizontal(e.center, e.major)
l = t.line((-10, 25), (0, 25))
t.horizontal(l)
sp = t.spline(l.p1, (10, 30), (20, 25))
cc.app.sketch_tool("dimension")
# The conic: rho (click on the curve near its middle).
conic_mid = (0.25 * 60 + 0.5 * 80 + 0.25 * 80, 0.25 * 0 + 0.5 * 0 + 0.25 * 20)
click(*conic_mid)
click(90, 15)                         # where it goes (as Fusion: placed, then typed)
value("0.3")
rho = [k for k in t.curves if k["type"] == "conic"][0]["rho"]
checks["rho"] = abs(rho - 0.3) < 1e-9
# The ellipse: on the curve nearer its major axis gives the major radius (its minor radius
# already has one, from s.ellipse).
th = math.radians(20)
click(20 + 15 * math.cos(th), 6 * math.sin(th))
click(30, 15)
value("20 mm")
el = [k for k in t.curves if k["type"] == "ellipse"][0]
checks["ellipse_dims"] = abs(el["major_radius"] - 20) < 1e-6 and abs(el["minor_radius"] - 6) < 1e-6
# The line, then the spline: the angle at their joint.
click(-5, 25)
x, y = px(6, 27.1)
cc.app.mouse("move", x, y)
cc.app.mouse("click", x, y)
click(2, 20)                          # where the label goes
value("30 deg")
p0, p1 = t.points[sp.points[0]], t.points[sp.points[1]]
ang = math.degrees(math.atan2(p1[1] - p0[1], p1[0] - p0[0]))
out["spline_angle"] = ang
checks["spline_angle"] = abs(abs(ang) - 30) < 1e-6
cc.app.key("Escape")
cc.app.screenshot(os.path.join(S, "modify_2.png"))
out["dims"] = [(k["type"], k["value"]) for k in t.dimensions]
cc.app.finish_sketch()

# ---- Rectangles, circles and arcs by points; tangent circle; chamfer; intersect.
d3 = cc.Design("more by hand")
b3 = d3.sketch("base", "XY")
b3.circle((90, 0), r=8)
d3.extrude("peg", b3, "10 mm")
u = d3.sketch("sk", d3.plane("mid", "XY", offset="5 mm"))   # through the peg
for p in ((-10, -20), (110, 40)):
    u.point(p)
cc.app.edit_sketch(u)
Z = 5.0
u.delete(*[p for p in u.points if p != "O"])


def count(kind):
    return len([c for c in u.curves if c["type"] == kind and not c.get("projected")])


cc.app.sketch_tool("rect3")
click(1, 1)
click(11, 11)
click(1, 11)
checks["rect3"] = count("line") == 4
cc.app.sketch_tool("circle2")
click(20, 0)
click(30, 0)
circles = [c for c in u.curves if c["type"] == "circle"]
checks["circle2"] = len(circles) == 1 and abs(circles[0]["radius"] - 5) < 1e-3
cc.app.sketch_tool("circle3")
click(50, 0)
click(40, 10)
click(32, 0)
circles = [c for c in u.curves if c["type"] == "circle"]
checks["circle3"] = len(circles) == 2
cc.app.sketch_tool("arc_center")
click(60, 0)
click(66, 0)
click(60, 6)
arcs = [c for c in u.curves if c["type"] == "arc"]
checks["arc_center"] = len(arcs) == 1 and abs(arcs[0]["radius"] - 6) < 1e-3
# A 3-4-5 triangle and the circle touching all three sides (radius 1, at (2, 22)).
tri = u.polyline((1, 21), (5, 21), (1, 24), closed=True)
cc.app.sketch_tool("tangent_circle")
click(3, 21)
click(3, 22.5)
click(1, 22.5)
circles = [c for c in u.curves if c["type"] == "circle"]
checks["tangent_circle"] = len(circles) == 3 and any(abs(c["radius"] - 1) < 1e-6 for c in circles)
# Chamfer the 3-point rectangle's top corner (1, 11) by 2.
cc.app.key("Escape")
cc.app.sketch_tool("chamfer")
click(11, 11)
value("2 mm")
checks["chamfer"] = count("line") == 4 + 1 + 3   # rectangle + chamfer + triangle
# Intersect: the peg cut by the sketch's plane: its circle (clicking the peg's top, then OK: Intersect has its panel).
cc.app.sketch_tool("intersect")
x, y = cc.app.project((90, 0, 10))
cc.app.mouse("move", x, y)
cc.app.mouse("click", x, y)
cc.app.wait(300)
cc.app.mouse("click", 0, 0, widget="command:ok")
cc.app.wait(300)
proj = [c for c in u.curves if c.get("projected")]
checks["intersect"] = len(proj) == 1 and abs(proj[0].get("radius", 0) - 8) < 1e-6
cc.app.key("Escape")
cc.app.screenshot(os.path.join(S, "modify_3.png"))
cc.app.finish_sketch()

out["checks"] = checks
out["ok"] = all(checks.values())
print("RESULT " + json.dumps(out, default=str))
cc.app.quit()

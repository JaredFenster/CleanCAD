"""Dimensions from a circle's centre or edge (right-click Center / Tangent Inner / Tangent Outer, while placing it and
after), an arc radius's leader, and the extrude value box taking a negative number typed after
the old one is deleted. Driven by hand in the window.

    cleancad --no-recover --size 1400x900 --python tests/app/edge_ui.py

Screenshots go to the temp folder (edge_1..3.png); prints RESULT {..., "ok": true|false}."""
import json
import math
import os
import tempfile

import cleancad as cc

S = os.environ.get("CLEANCAD_SHOTS", tempfile.gettempdir())


class Checks(dict):
    def __setitem__(self, k, v):
        super().__setitem__(k, v)
        print("CHECK %s %s" % (k, v), flush=True)


checks = Checks()


def px(u, v, z=0.0):
    return cc.app.project((u, v, z))


def click(u, v, button="left"):
    x, y = px(u, v)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y, button=button)


def stored(s, kid):
    return {x["id"]: x for x in s._data().get("dimensions", [])}.get(kid, {})


# A point's distance from a circle's edge (Tangent chosen while placing it): 12 from the edge,
# so 17 from the centre; then Center from its own menu: 17.
d = cc.Design("edge")
s = d.sketch("s", "XY")
c = s.circle((0, 0), r=5)          # (its radius is a dimension: nothing scales)
p = s.point((20, 0))
cc.app.edit_sketch(s)
cc.app.view("top")
cc.app.fit()
cc.app.sketch_tool("dimension")
click(5 * math.cos(4.0), 5 * math.sin(4.0))    # the circle (clear of its R5 label)
click(20, 0)                                    # the point
x, y = px(10, 6)
cc.app.mouse("move", x, y)
cc.app.mouse("click", x, y, button="right")
cc.app.mouse("trigger", 0, 0, button="Tangent Inner", widget="sketch:dimension_menu")
cc.app.mouse("click", x, y)
cc.app.type("12")
cc.app.key("Return")
new = [k for k in s.dimensions if k["type"] == "distance"]
q = s.points[p]
checks["tangent_while_placing"] = len(new) == 1 and stored(s, new[0]["id"]).get("edge") == "tangent" and \
    abs(math.hypot(q[0], q[1]) - 17) < 1e-6 and abs(new[0]["value"] - 12) < 1e-6
cc.app.screenshot(os.path.join(S, "edge_1.png"))
kid = new[0]["id"] if new else ""
cc.app.sketch_tool("select")
at = cc.app.dimension_label(kid)
if at:
    cc.app.mouse("move", *at)
    cc.app.mouse("click", *at, button="right")
    cc.app.mouse("trigger", 0, 0, button="Center", widget="sketch:dimension_menu")
x = [k for k in s.dimensions if k["id"] == kid]
checks["center_from_menu"] = bool(x) and stored(s, kid).get("edge") == "center" and abs(x[0]["value"] - 17) < 1e-6

# The opposite circle tangent adds the radius, without moving the point or circle.
before = s.points
at = cc.app.dimension_label(kid)
cc.app.mouse("click", *at, button="right")
cc.app.mouse("trigger", 0, 0, button="Tangent Outer", widget="sketch:dimension_menu")
x = next(k for k in s.dimensions if k["id"] == kid)
checks["far_from_menu"] = stored(s, kid).get("side") == 2 and abs(x["value"] - 22) < 1e-6 and s.points == before
cc.app.screenshot(os.path.join(S, "edge_far_circle.png"))
d.undo()
checks["far_menu_undo"] = stored(s, kid).get("edge") == "center" and s.points == before
d.redo()
checks["far_menu_redo"] = stored(s, kid).get("side") == 2 and s.points == before

# A line's distance from a circle's centre (the circle picked, not its centre point).
ln = s.line((-10, 15), (30, 15))
s.horizontal(ln)
cc.app.sketch_tool("dimension")
click(5 * math.cos(2.2), 5 * math.sin(2.2))
click(0, 15)
click(-8, 8)
cc.app.type("18")
cc.app.key("Return")
y15 = s.points[ln.p0][1]
checks["circle_centre_to_line"] = abs(y15 - 18) < 1e-6
cc.app.key("Escape")
line_dim = s.dimensions[-1]["id"]
cc.app.sketch_tool("select")
at = cc.app.dimension_label(line_dim)
cc.app.mouse("click", *at, button="right")
cc.app.mouse("trigger", 0, 0, button="Tangent Outer", widget="sketch:dimension_menu")
checks["far_to_line"] = abs(s.dimensions[-1]["value"] - 23) < 1e-6 and abs(s.points[ln.p0][1] - 18) < 1e-6
cc.app.fit()
cc.app.screenshot(os.path.join(S, "edge_far_line.png"))
cc.app.finish_sketch()

# Tangent Outer while placing an arc-to-point dimension. The opposite witness is on the supporting
# circle beyond this quarter arc; the preview and final measurement must agree.
df = cc.Design("arc tangent far")
sf = df.sketch("s", "XY")
af = sf.arc((0, 0), (5, 0), (0, 5), hold=True)
pf = sf.point((20, 0))
cc.app.edit_sketch(sf)
cc.app.view("top")
cc.app.fit()
cc.app.sketch_tool("dimension")
click(5 / math.sqrt(2), 5 / math.sqrt(2))
click(20, 0)
x, y = px(10, 8)
cc.app.mouse("move", x, y)
cc.app.mouse("click", x, y, button="right")
cc.app.mouse("trigger", 0, 0, button="Tangent Outer", widget="sketch:dimension_menu")
preview = cc.app.ui_state()["sketch_editor"].get("dimension_preview") or {}
checks["arc_far_preview"] = preview.get("edge") == "outer" and abs(preview.get("value", 0) - 25) < 1e-6
cc.app.mouse("click", x, y)
cc.app.type("30")
cc.app.key("Return")
fd = [k for k in sf.dimensions if stored(sf, k["id"]).get("side") == 2]
checks["arc_far_drives"] = len(fd) == 1 and stored(sf, fd[0]["id"]).get("side") == 2 and abs(sf.points[pf][0] - 25) < 1e-6
cc.app.sketch_tool("select")
cc.app.screenshot(os.path.join(S, "edge_far_arc.png"))
at = cc.app.dimension_label(fd[0]["id"])
cc.app.mouse("click", *at, button="right")
cc.app.mouse("trigger", 0, 0, button="Tangent Inner", widget="sketch:dimension_menu")
checks["arc_far_to_close"] = abs(sf.dimensions[-1]["value"] - 20) < 1e-6 and abs(sf.points[pf][0] - 25) < 1e-6
cc.app.finish_sketch()

# Concentric rounds default to Inner, but an explicit mode overrides that default.
dc = cc.Design("concentric tangent choices")
sc = dc.sketch("s", "XY")
sc.circle((0, 0), r=5)
sc.circle((0, 0), r=10)
cc.app.edit_sketch(sc)
cc.app.view("top")
cc.app.fit()
cc.app.sketch_tool("dimension")
click(5 * math.cos(4), 5 * math.sin(4))
click(10 * math.cos(4), 10 * math.sin(4))
x, y = px(12, 8)
cc.app.mouse("move", x, y)
preview = cc.app.ui_state()["sketch_editor"].get("dimension_preview") or {}
checks["concentric_default"] = preview.get("edge") == "inner" and abs(preview.get("value", -1) - 5) < 1e-6
for choice, edge, expected in [("Tangent Outer", "outer", 15), ("Center", "center", 0), ("Tangent Inner", "inner", 5)]:
    cc.app.mouse("click", x, y, button="right")
    cc.app.mouse("trigger", 0, 0, button=choice, widget="sketch:dimension_menu")
    preview = cc.app.ui_state()["sketch_editor"].get("dimension_preview") or {}
    checks["concentric_" + edge] = preview.get("edge") == edge and abs(preview.get("value", -1) - expected) < 1e-6
cc.app.key("Escape")
cc.app.finish_sketch()

# Outside tangency: changing to Tangent later and choosing it while placing
# both use the far sides of the circles, including an arc's parent radius.
for use_arc in (False, True):
    pair = cc.Design("Outer span")
    sketch = pair.sketch("pair", "XY")
    left = sketch.circle((0, 0), r=5)
    if use_arc:
        right = sketch.arc((24, 0), (27, 0), (24, 3))
        sketch.radius(right, 3)
    else:
        right = sketch.circle((24, 0), r=3)
    cc.app.edit_sketch(sketch)
    cc.app.view("top")
    cc.app.fit()
    cc.app.sketch_tool("dimension")
    click(5 * math.cos(4.0), 5 * math.sin(4.0))
    click(24 + 3 * math.cos(.7), 3 * math.sin(.7))
    x, y = px(12, 7)
    cc.app.mouse("move", x, y)
    if use_arc:
        cc.app.mouse("click", x, y, button="right")
        cc.app.mouse("trigger", 0, 0, button="Tangent Outer", widget="sketch:dimension_menu")
    cc.app.mouse("click", x, y)
    if use_arc:
        cc.app.type("38")
        cc.app.key("Return")
    else:
        cc.app.key("Escape")
    cc.app.sketch_tool("select")
    dist = [k for k in sketch.dimensions if k["type"] == "distance"]
    if dist and not use_arc:
        at = cc.app.dimension_label(dist[0]["id"])
        if at:
            cc.app.mouse("move", *at)
            cc.app.mouse("click", *at, button="right")
            cc.app.mouse("trigger", 0, 0, button="Tangent Outer", widget="sketch:dimension_menu")
    dist = [k for k in sketch.dimensions if k["type"] == "distance"]
    span = 38 if use_arc else 32
    points = sketch.points
    checks["outside_arc" if use_arc else "outside_circles"] = (
        len(dist) == 1 and stored(sketch, dist[0]["id"]).get("side") == 2 and
        abs(dist[0]["value"] - span) < 1e-6 and
        abs(abs(points[right.center][0] - points[left.center][0]) + 8 - span) < 1e-5)
    cc.app.finish_sketch()

# An arc's radius: the flat part under the value goes on the way the leader goes.
d2 = cc.Design("arcr")
s2 = d2.sketch("s", "XY")
a = s2.arc((0, 0), (10, 0), (0, 10))
s2.length(s2.line((20, 0), (30, 0)), "10 mm")
cc.app.edit_sketch(s2)
cc.app.view("top")
cc.app.fit()
cc.app.sketch_tool("dimension")
click(10 * math.cos(0.7), 10 * math.sin(0.7))
click(-4, 14)            # placed up and to the left, the arrow on the arc
cc.app.key("Escape")      # (kept as it measures)
cc.app.screenshot(os.path.join(S, "edge_2.png"))
checks["arc_radius_placed"] = any(k["type"] == "radius" for k in s2.dimensions)
cc.app.key("Escape")
cc.app.finish_sketch()

# Extrude: 5 typed, deleted, then "-4": the box keeps the keyboard through the "-".
d3 = cc.Design("neg")
s3 = d3.sketch("b", "XY")
s3.rect((0, 0), (40, 30))
d3.extrude("blk", s3, "10 mm")
s4 = d3.sketch("t", d3.faces().normal("+Z").max("Z").first)
s4.rect((10, 10), (20, 20))
cc.app.view("home")
cc.app.edit_sketch(s4)
cc.app.command("extrude")
cc.app.view("home")
cc.app.type("5")
cc.app.key("Backspace")
cc.app.type("-")
still = cc.app.visible_widget("command:value_box")
cc.app.type("4")
x, y = px(20, 0, 5)       # hovering the block's front face while the dialog is up
cc.app.mouse("move", x, y)
cc.app.screenshot(os.path.join(S, "edge_3.png"))
cc.app.key("Return")
vol = sum(b["volume"] for b in d3.bodies)
checks["negative_after_delete"] = still and abs(vol - (12000 - 400)) < 1


# The project tool: the model's face under the mouse lights up.
d5 = cc.Design("proj")
s5 = d5.sketch("b", "XY")
s5.rect((0, 0), (40, 30))
d5.extrude("blk", s5, "10 mm")
s6 = d5.sketch("t", "XY")
cc.app.edit_sketch(s6)
cc.app.view("home")
cc.app.sketch_tool("project")
x, y = px(20, 0, 5)
cc.app.mouse("move", x, y)
cc.app.screenshot(os.path.join(S, "edge_4.png"))
cc.app.key("Escape")
cc.app.finish_sketch()

out = {"errors": d3.errors}
out["ok"] = all(checks.values())
out["checks"] = checks
print("RESULT " + json.dumps(out, default=str))
cc.app.quit()

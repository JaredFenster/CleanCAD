"""A sketch dimension's right-click menu, driven by hand in the window: aligned / horizontal /
vertical, to a line's midpoint, radius / diameter. Each toggle keeps the geometry where it is
(the new value is what it measures then).

    cleancad --no-recover --size 1400x900 --python tests/app/dimmenu_ui.py

Screenshots go to the temp folder (dimmenu_1.png); prints RESULT {..., "ok": true|false}."""
import json
import math
import os
import tempfile

import cleancad as cc

S = tempfile.gettempdir()


class Checks(dict):
    def __setitem__(self, k, v):
        super().__setitem__(k, v)
        print("CHECK %s %s" % (k, v), flush=True)


checks = Checks()


def dim(s, id_):
    """The dimension as stored (orient, midpoint, type) with its measured value."""
    stored = {x["id"]: x for x in s._data().get("dimensions", [])}
    for x in s.dimensions:
        if x["id"] == id_:
            return dict(stored.get(id_, {}), value=x["value"], type=x["type"])
    return None


ENTRY = {"A": "Aligned", "H": "Horizontal", "V": "Vertical", "M": "Midpoint", "R": "Radius", "D": "Diameter"}


def menu(id_, key):
    """Right-click the dimension's value; its menu's entry (as clicked: the window isn't the
    active one under a script, so Windows may have closed the popup again)."""
    at = cc.app.dimension_label(id_)
    if not at:
        return False
    cc.app.mouse("move", *at)
    cc.app.mouse("click", *at, button="right")
    shown = cc.app.visible_widget("sketch:dimension_menu")
    cc.app.mouse("trigger", 0, 0, button=ENTRY[key], widget="sketch:dimension_menu")
    return shown


d = cc.Design("dimmenu")
s = d.sketch("s", "XY")
l = s.line((5, 5), (25, 15))
s.fix(l.p0)
s.length(l, "%.6f mm" % math.hypot(20, 10))
k_len = s.dimensions[-1]["id"]
c = s.circle((50, 10), r=5)
k_rad = s.dimensions[-1]["id"]
m = s.line((60, 30), (80, 30))
s.fix(m.p0)
s.fix(m.p1)
p = s.point((76, 50))
s.fix(p)
s.distance(p, m, "20 mm", driven=True)   # across the line: 20 (driven: p is fixed)
k_pt = s.dimensions[-1]["id"]
cc.app.edit_sketch(s)
cc.app.view("top")
cc.app.fit()

# The line's length: aligned -> horizontal, its value 20 (dx), the line unchanged.
shown = menu(k_len, "H")
x = dim(s, k_len)
ends = (s.points[l.p0], s.points[l.p1])
checks["menu_shows"] = shown
checks["aligned_to_horizontal"] = x.get("orient") == "horizontal" and abs(x["value"] - 20) < 1e-6 and \
    abs(ends[1][0] - 25) < 1e-6 and abs(ends[1][1] - 15) < 1e-6
menu(k_len, "V")
x = dim(s, k_len)
checks["horizontal_to_vertical"] = x.get("orient") == "vertical" and abs(x["value"] - 10) < 1e-6
menu(k_len, "A")
x = dim(s, k_len)
checks["back_to_aligned"] = not x.get("orient") and abs(x["value"] - math.hypot(20, 10)) < 1e-6

# The circle's radius -> diameter: 10, the circle still radius 5; and back.
menu(k_rad, "D")
x = dim(s, k_rad)
r = [cv for cv in s.curves if cv["type"] == "circle"][0]["radius"]
checks["radius_to_diameter"] = x["type"] == "diameter" and abs(x["value"] - 10) < 1e-6 and abs(r - 5) < 1e-6
menu(k_rad, "R")
x = dim(s, k_rad)
checks["diameter_to_radius"] = x["type"] == "radius" and abs(x["value"] - 5) < 1e-6

# Point to line: to its midpoint (70, 30): sqrt(6^2 + 20^2); then horizontal: 6.
menu(k_pt, "M")
x = dim(s, k_pt)
checks["to_midpoint"] = x.get("midpoint") is True and abs(x["value"] - math.hypot(6, 20)) < 1e-6
cc.app.screenshot(os.path.join(S, "dimmenu_1.png"))
menu(k_pt, "H")
x = dim(s, k_pt)
checks["midpoint_horizontal"] = x.get("orient") == "horizontal" and abs(x["value"] - 6) < 1e-6
menu(k_pt, "M")
x = dim(s, k_pt)
checks["midpoint_off"] = not x.get("midpoint") and not x.get("orient") and abs(x["value"] - 20) < 1e-6

cc.app.finish_sketch()

# The first dimension scales the whole sketch (Fusion) about its origin, the view with it: the
# drawing looks the same, at its new size. The second doesn't.
d2 = cc.Design("firstdim")
s2 = d2.sketch("s", "XY")
a = s2.line((2, 1), (12, 1))
b = s2.line((12, 1), (12, 6))
cc.app.edit_sketch(s2)
cc.app.view("top")
cc.app.fit()
end_px = cc.app.project((12, 6, 0))
cc.app.sketch_tool("dimension")
mx, my = cc.app.project((7, 1, 0))
cc.app.mouse("move", mx, my)
cc.app.mouse("click", mx, my)
px, py = cc.app.project((7, -3, 0))
cc.app.mouse("move", px, py)
cc.app.mouse("click", px, py)
cc.app.type("40")
cc.app.key("Return")
pts = s2.points
k = 40 / 10
far = pts[b.p1]
after_px = cc.app.project((far[0], far[1], 0))
checks["first_dim_scales"] = abs(far[0] - 12 * k) < 1e-6 and abs(far[1] - 6 * k) < 1e-6 and     abs(pts[a.p0][0] - 2 * k) < 1e-6
checks["first_dim_view_follows"] = abs(after_px[0] - end_px[0]) < 3 and abs(after_px[1] - end_px[1]) < 3
# A second dimension: just it (the vertical line to 30: the rest stays).
mx, my = cc.app.project((48, 14, 0))
cc.app.mouse("move", mx, my)
cc.app.mouse("click", mx, my)
px, py = cc.app.project((60, 14, 0))
cc.app.mouse("move", px, py)
cc.app.mouse("click", px, py)
cc.app.type("30")
cc.app.key("Return")
pts = s2.points
checks["second_dim_no_scale"] = abs(pts[a.p0][0] - 8) < 1e-6 and abs(pts[a.p1][0] - 48) < 1e-6 and     abs(abs(pts[b.p1][1] - pts[b.p0][1]) - 30) < 1e-6
cc.app.key("Escape")

cc.app.finish_sketch()

# Placing a circle's dimension: a right-click before it's put down switches diameter -> radius.
d3 = cc.Design("radswap")
s3 = d3.sketch("s", "XY")
ln = s3.line((0, 0), (10, 0))
s3.length(ln, "10 mm")   # (a dimension already: the next doesn't scale the sketch)
c3 = s3.circle((30, 0))  # r 5, no dimension
cc.app.edit_sketch(s3)
cc.app.view("top")
cc.app.fit()
cc.app.sketch_tool("dimension")
x, y = cc.app.project((35, 0, 0))
cc.app.mouse("move", x, y)
cc.app.mouse("click", x, y)
x, y = cc.app.project((40, 8, 0))
cc.app.mouse("move", x, y)
cc.app.mouse("click", x, y, button="right")
cc.app.mouse("trigger", 0, 0, button="Radius", widget="sketch:dimension_menu")
cc.app.mouse("click", x, y)
cc.app.type("7")
cc.app.key("Return")
new = [k for k in s3.dimensions if k["refs"] == [c3]]
r3 = [cv for cv in s3.curves if cv["id"] == c3][0]["radius"]
# (The popup's own visibility isn't asked: under a script Windows may close it at once; its
# entry was found and taken.)
checks["placing_right_click_radius"] = len(new) == 1 and new[0]["type"] == "radius" and     abs(new[0]["value"] - 7) < 1e-6 and abs(r3 - 7) < 1e-6
cc.app.key("Escape")

out = {"dimensions": s.dimensions, "errors": d.errors}
out["ok"] = all(checks.values())
out["checks"] = checks
print("RESULT " + json.dumps(out, default=str))
cc.app.quit()

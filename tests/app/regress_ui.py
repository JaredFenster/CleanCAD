"""Regressions the user hit, driven by hand in the window: a second click on a line's start makes no
zero-length line (and a sketch holding one still edits), a profile on a face is picked as the
profile (not the face), and flipping an edited extrude into its body turns it to Cut.

    cleancad --no-recover --size 1400x900 --python tests/app/regress_ui.py

Prints RESULT {..., "ok": true|false}."""
import json
import os
import tempfile

import cleancad as cc

S = tempfile.gettempdir()


class Checks(dict):
    def __setitem__(self, k, v):
        super().__setitem__(k, v)
        print("CHECK %s %s" % (k, v), flush=True)


checks = Checks()


def px(u, v, z=0.0):
    return cc.app.project((u, v, z))


def click(p):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)


def vol(d):
    return sum(b["volume"] for b in d.bodies)


cc.app.command("snap_to_grid")   # off

# 1. Clicking the start again: no line; the next click makes it.
d = cc.Design("zero")
s = d.sketch("s", "XY")
cc.app.edit_sketch(s)
cc.app.view("top")
cc.app.sketch_tool("line")
click((4, -6, 0))
click((4, -6, 0))
n_after_double = len(s.curves)
click((14, -6, 0))
cc.app.key("Escape")
cc.app.key("Escape")
lines = [c for c in s.curves if c["type"] == "line"]
checks["no_zero_length_line"] = n_after_double == 0 and len(lines) == 1 and not d.errors

# A sketch with a collapsed line still solves (a warning) and its other lines still trim.
s._edit(add={"points": {"$a": [30, 30], "$b": [30, 30]}, "curves": [{"id": "$z", "type": "line", "p0": "$a", "p1": "$b"}]})
status = [t[2] for t in d.timeline()][0]
cc.app.sketch_tool("line")
click((10, -16, 0))
click((10, 4, 0))
cc.app.key("Escape")
cc.app.key("Escape")
cc.app.sketch_tool("trim")
x, y = px(10, -11)
cc.app.mouse("move", x, y)
cc.app.mouse("click", x, y)
cc.app.key("Escape")
pts = s.points
vert = [c for c in s.curves if c["type"] == "line" and abs(pts[c["p0"]][0] - 10) < 1e-3 and abs(pts[c["p1"]][0] - 10) < 1e-3]
checks["collapsed_line_warns_and_trims"] = status == "warning" and len(vert) == 1 and \
    min(pts[vert[0]["p0"]][1], pts[vert[0]["p1"]][1]) > -6.5
cc.app.finish_sketch()

# 2. A profile drawn on a face: clicked there in the extrude, the profile is taken (10 x 10 x 5),
# not the whole face (40 x 30 x 5).
d2 = cc.Design("onface")
b = d2.sketch("b", "XY")
b.rect((0, 0), (40, 30))
d2.extrude("blk", b, "10 mm")
t = d2.sketch("t", d2.faces().normal("+Z").max("Z").first)
t.rect((10, 10), (20, 20))
cc.app.show("t")
cc.app.view("home")
cc.app.command("extrude")
click((15, 15, 10))
cc.app.set_widget("command:value_box", "5")
cc.app.key("Return")
checks["profile_not_face"] = abs(vol(d2) - (12000 + 500)) < 1

# 3. An extrude edited and flipped into its body: Cut (10 x 10 x 4 out).
d3 = cc.Design("flip")
b3 = d3.sketch("b", "XY")
b3.rect((0, 0), (40, 30))
d3.extrude("blk", b3, "10 mm")
t3 = d3.sketch("t", d3.faces().normal("+Z").max("Z").first)
t3.rect((10, 10), (20, 20))
d3.extrude("boss", t3, "4 mm", op="join")
cc.app.view("home")
cc.app.mouse("double", 20 + 30 * 3, 18, widget="timeline")
cc.app.set_widget("command:flip", "1")
cc.app.key("Return")
checks["edit_flip_cuts"] = abs(vol(d3) - (12000 - 400)) < 1 and not d3.errors

# 4. An edited cut, opened and OK'd unchanged, stays a cut (the operation loaded is kept).
d4 = cc.Design("keepcut")
b4 = d4.sketch("b", "XY")
b4.rect((0, 0), (40, 30))
d4.extrude("blk", b4, "10 mm")
t4 = d4.sketch("t", d4.faces().normal("+Z").max("Z").first)
t4.rect((10, 10), (20, 20))
d4.extrude("pocket", t4, "-4 mm", op="cut")
cc.app.view("home")
cc.app.mouse("double", 20 + 30 * 3, 18, widget="timeline")
cc.app.key("Return")
checks["edit_keeps_cut"] = abs(vol(d4) - (12000 - 400)) < 1 and not d4.errors

# 5. Rolled back to a sketch, a curve of it selected, the sketch opened from the timeline and
# Extrude started there: its profile taken, the arrow and its value box shown.
d5 = cc.Design("rolled")
b5 = d5.sketch("b", "XZ")
b5.rect((0, 0), (20, 10))
d5.extrude("e", b5, "5 mm")
d5.rollback("b")
cc.app.mouse("double", 20, 18, widget="timeline")
cc.app.sketch_tool("select")
x, y = cc.app.project((10, 0, 10))
cc.app.mouse("move", x, y)
cc.app.mouse("click", x, y)          # the top line selected
cc.app.command("extrude")
checks["rolled_back_sketch_arrow"] = cc.app.visible_widget("command:value_box")
cc.app.key("Escape")
cc.app.finish_sketch()
d5.rollback(None)

# 6. An edited extrude of two profiles lists them; a click on one takes just that one out.
d6 = cc.Design("twoprof")
b6 = d6.sketch("b", "XY")
b6.rect((0, 0), (10, 10))
b6.rect((20, 0), (30, 10))
d6.extrude("two", b6, "5 mm")
cc.app.view("top")
cc.app.mouse("double", 20 + 30 * 1, 18, widget="timeline")
cc.app.mouse("click", 5, 5, widget="command:profiles_faces:list")   # (its compact field's picks folded out)
rows = lambda: [i for i in range(4) if cc.app.visible_widget("command:remove_profiles_%d" % i)]
listed = rows()
x, y = cc.app.project((25, 5, 0))
cc.app.mouse("move", x, y)
cc.app.mouse("click", x, y)
left = rows()
cc.app.key("Return")
checks["edit_lists_profiles"] = listed == [0, 1] and left == [0] and abs(vol(d6) - 500) < 1

# 7. An Up To Next cut edited: its arrow is shown (where the cut reaches; no value box).
d7 = cc.Design("next")
b7 = d7.sketch("b", "XY")
b7.rect((0, 0), (40, 30))
d7.extrude("blk", b7, "10 mm")
t7 = d7.sketch("t", d7.faces().normal("+Z").max("Z").first)
t7.rect((10, 10), (20, 20))
d7.extrude("hole", t7, extent="all", op="cut", flip=True)
cc.app.view("home")
cc.app.mouse("double", 20 + 30 * 3, 18, widget="timeline")
checks["up_to_arrow_no_box"] = not cc.app.visible_widget("command:value_box") and "error" not in str(d7.timeline())
cc.app.key("Escape")

# 8. Tangent distances never negative (a line across the circle, a point inside its reach), and
# a circle whose centre is held sized by dragging its rim.
d8 = cc.Design("tangent")
s8 = d8.sketch("s", "XY")
c8 = s8.circle((0, 0), r=10)
l8 = s8.line((6, -15), (6, 15))
s8.vertical(l8)
p8 = s8.point((3, 0))
s8.distance(c8, l8, driven=True, edge="tangent")
s8.distance(c8, p8, driven=True, edge="tangent")
checks["tangent_not_negative"] = [round(x["value"], 4) for x in s8.dimensions][1:] == [4.0, 7.0]
r8 = d8.sketch("r", "XY")
r8.circle((0, 0))
cc.app.hide("s")
cc.app.edit_sketch(r8)
cc.app.view("top")
x0, y0 = cc.app.project((5, 0, 0))
x1, y1 = cc.app.project((12, 0, 0))
cc.app.mouse("move", x0, y0)
cc.app.mouse("press", x0, y0)
for k in range(1, 6):
    cc.app.mouse("drag", x0 + (x1 - x0) * k / 5, y0 + (y1 - y0) * k / 5)
cc.app.mouse("release", x1, y1)
checks["rim_drag_sizes"] = [round(c.get("radius", 0), 2) for c in r8.curves if c.get("type") == "circle"] == [12.0]
cc.app.finish_sketch()

# 9. A circle tangent to two projected lines (a box's top face, its corner) trimmed on its far side:
# the arc stays (the projected lines cut it, and its ends on them are tangent there, not redundant).
import math
d9 = cc.Design("trimproj")
b9 = d9.sketch("b", "XY"); b9.rect((0, 0), (40, 30))
d9.extrude("e", b9, "10 mm")
t9 = d9.sketch("t", d9.faces().normal("+Z").max("Z").first)
j9 = t9.project(d9.bodies[0]["id"])
pts9 = t9.points
lines9 = [c for c in t9.curves if c["type"] == "line" and str(c["id"]).startswith(j9 + ".")]
corner = next((a, c, pts9[pa]) for a in lines9 for c in lines9 if a is not c
              for pa in (a["p0"], a["p1"]) for pc in (c["p0"], c["p1"]) if math.dist(pts9[pa], pts9[pc]) < 1e-6)
la, lc, k9 = corner
mid9 = [sum(v[i] for v in pts9.values()) / len(pts9) for i in (0, 1)]
ux, uy = mid9[0] - k9[0], mid9[1] - k9[1]
ul = math.hypot(ux, uy)
ux, uy = ux / ul, uy / ul
c9 = t9.circle((k9[0] + ux * 8, k9[1] + uy * 8))
t9.tangent(c9, la["id"])
t9.tangent(c9, lc["id"])
cv9 = [x for x in t9.curves if x["id"] == str(c9)][0]
cp9 = t9.points[cv9["center"]]
t9.trim(c9, (cp9[0] + ux * cv9["radius"], cp9[1] + uy * cv9["radius"]))
checks["trim_tangent_projected"] = [x["type"] for x in t9.curves if not str(x["id"]).startswith(j9 + ".")] == ["arc"]

# 10. The dimension tool: a circle's centre alone, then a click in the clear, is its diameter.
d10 = cc.Design("centre")
s10 = d10.sketch("s", "XY")
c10 = s10.circle((20, 10))
cc.app.edit_sketch(s10)
cc.app.view("top")
cc.app.sketch_tool("dimension")
for p in ((20, 10, 0), (34, 22, 0)):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
cc.app.key("Return")
cc.app.key("Escape")
checks["centre_alone_diameter"] = [(x["type"], x["refs"]) for x in s10.dimensions] == [("diameter", [str(c10)])]
cc.app.finish_sketch()

# 11. The extrude's value box: a mistyped value keeps it (and the arrow); a number typed with the
# focus on the dialog goes into it.
d11 = cc.Design("typing")
b11 = d11.sketch("b", "XY"); b11.rect((0, 0), (20, 10))
cc.app.edit_sketch(b11)
cc.app.command("extrude")
cc.app.type("-5-")
kept = cc.app.visible_widget("command:value_box") and cc.app.arrow() is not None
cc.app.screenshot(os.path.join(S, "regress_typing.png"), -1)
cc.app.key("7", widget="command:direction")   # "-5-7": 12 the other way
cc.app.key("Return")
print("TYPING", kept, [b["volume"] for b in d11.bodies], flush=True)
checks["value_box_kept_and_typed"] = kept and abs(sum(b["volume"] for b in d11.bodies) - 200 * 12) < 1

# 12. A centre rectangle's corners all fillet (two of them have its construction diagonal too).
d12 = cc.Design("centrerect")
s12 = d12.sketch("s", "XY")
s12.rect_center((0, 0), "40 mm", "20 mm")
corners12 = sorted({p for c in s12.curves if c["type"] == "line" and not c.get("construction") for p in (c["p0"], c["p1"])})
failed12 = []
for p in corners12:
    try:
        s12.fillet(p, "3 mm")
    except Exception as e:
        failed12.append(str(e))
checks["centre_rect_fillets"] = not failed12 and sum(1 for c in s12.curves if c["type"] == "arc") == 4 and     s12.status()["solved"] and len(s12.profiles()) == 1

# 13-19. Fillet arrow, face sketch origin, tangent inference, rim drag, concentric gap,
# perpendicular to a circle, Tab in Mirror.
def click3(p):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)


def step(name, fn):
    try:
        checks[name] = fn()
    except Exception as e:
        print("ERROR", name, e, flush=True)
        checks[name] = False


# 1. Fillet arrow on an outer edge: towards the body (where the round goes).
def fillet_arrow():
    d = cc.Design("fa")
    b = d.sketch("b", "XY"); b.rect((0, 0), (40, 30))
    d.extrude("e", b, "10 mm")
    cc.app.view("home")
    cc.app.command("fillet")
    click3((40, 15, 10))
    a = cc.app.arrow()
    cc.app.key("Escape")
    if not a:
        return "no arrow"
    (fx, fy), (tx, ty) = a
    mx, my = cc.app.project((40, 15, 10))
    bx, by = cc.app.project((20, 15, 5))
    # The arrow starts out from the edge's middle: its way vs the way to the body's middle.
    return (tx - fx) * (bx - mx) + (ty - fy) * (by - my) > 0
step("fillet_arrow_inwards", fillet_arrow)


# 2. A new sketch on a face: its origin where the model's projects (a corner at (10, 10) reads so).
def face_origin():
    d = cc.Design("fo")
    b = d.sketch("b", "XY"); b.rect((10, 10), (50, 40))
    d.extrude("e", b, "10 mm")
    s = d.sketch("t", d.faces().normal("+Z").max("Z").first)
    j = s.project(d.bodies[0]["id"])
    pts = [v for k, v in s.points.items() if k.startswith(j + ".")]
    return sorted(round(math.hypot(*p), 3) for p in pts)[:1] == [round(math.hypot(10, 10), 3)]
step("face_sketch_origin_model", face_origin)


# 3. Tangent inference: a line drawn from (-20, 12) to near the tangent point of a circle at the origin.
def tangent_infer():
    d = cc.Design("ti")
    s = d.sketch("s", "XY")
    c = s.circle((0, 0), r=5)
    cc.app.edit_sketch(s)
    cc.app.view("top")
    cc.app.command("snap_to_grid")   # (off: the cursor lands where it's put)
    cc.app.sketch_tool("line")
    a = (-20.0, 12.0)
    dd = math.hypot(*a)
    base = math.atan2(a[1], a[0]); alpha = math.acos(5 / dd)
    tp = (5 * math.cos(base - alpha), 5 * math.sin(base - alpha))
    click3((a[0], a[1], 0))
    click3((tp[0] + 0.04, tp[1] + 0.03, 0))   # (within the snap's reach in pixels at this zoom: SolidCraft's 7 px)
    cc.app.key("Escape")
    cc.app.command("snap_to_grid")
    cons = [k["type"] for k in s._data().get("constraints", [])]
    cc.app.finish_sketch()
    return cons
step("tangent_inferred", lambda: tangent_infer() == ["coincident", "tangent"])


# 4. A circle held tangent to a line, dragged by its rim: it grows (not shrinking away).
def rim_tangent():
    d = cc.Design("rt")
    s = d.sketch("s", "XY")
    c = s.circle((0, 6))
    l = s.line((-20, 0), (20, 0))
    s.horizontal(l)
    s.tangent(c, l)
    cc.app.edit_sketch(s)
    cc.app.view("top")
    cv = [x for x in s.curves if x["id"] == str(c)][0]
    ctr = s.points[cv["center"]]
    r0 = cv["radius"]
    x0, y0 = cc.app.project((ctr[0] + r0, ctr[1], 0))
    x1, y1 = cc.app.project((ctr[0] + r0 + 6, ctr[1], 0))
    cc.app.mouse("move", x0, y0)
    cc.app.mouse("press", x0, y0)
    for k in range(1, 6):
        cc.app.mouse("drag", x0 + (x1 - x0) * k / 5, y0 + (y1 - y0) * k / 5)
    cc.app.mouse("release", x1, y1)
    cv = [x for x in s.curves if x["id"] == str(c)][0]
    cc.app.finish_sketch()
    return [round(r0, 2), round(cv["radius"], 2)]
step("rim_with_tangent", lambda: (lambda r: r[1] > r[0] + 4 and r[1] < r[0] + 8)(rim_tangent()))


# 5. Two concentric circles dimensioned: the gap between their rims.
def concentric_dim():
    d = cc.Design("cd")
    s = d.sketch("s", "XY")
    a = s.circle((0, 0), r=5)
    b = s.circle((0, 0), r=9)
    cc.app.edit_sketch(s)
    cc.app.view("top")
    cc.app.sketch_tool("dimension")
    click3((5, 0, 0))
    click3((-9, 0, 0))
    click3((0, 7, 0))
    cc.app.key("Return")
    cc.app.key("Escape")
    cc.app.screenshot(os.path.join(tempfile.gettempdir(), "regress_concentric.png"))
    dims = [(x["type"], round(x["value"], 3)) for x in s.dimensions if x["type"] == "distance"]
    cc.app.finish_sketch()
    return dims
step("concentric_gap", lambda: [list(x) for x in concentric_dim()] == [["distance", 4.0]])


# 6. Perpendicular: a line and a circle (through its centre); a line and an arc ending on it.
def perpendicular():
    d = cc.Design("pp")
    s = d.sketch("s", "XY")
    c = s.circle((10, 10), r=4)
    l = s.line((-10, 0), (0, 3))
    s.perpendicular(l, c)
    ln = [x for x in s.curves if x["id"] == str(l)][0]
    cv = [x for x in s.curves if x["id"] == str(c)][0]
    pa, pb, cc_ = s.points[ln["p0"]], s.points[ln["p1"]], s.points[cv["center"]]
    across = abs((pb[0] - pa[0]) * (cc_[1] - pa[1]) - (pb[1] - pa[1]) * (cc_[0] - pa[0])) / math.dist(pa, pb)
    s2 = d.sketch("t", "XY")
    l2 = s2.line((0, 0), (20, 0))
    arc = s2.arc((10, 6), l2.p1, (16, 12))
    s2.perpendicular(arc, l2)
    av = [x for x in s2.curves if x["id"] == str(arc)][0]
    end = av["start"] if av["start"] == str(l2.p1) else av["end"]
    ac, ae = s2.points[av["center"]], s2.points[end]
    return [round(across, 6), round(ae[1] - ac[1], 6)]   # the arc's radius at its end along the line: no y
step("perpendicular_circle", lambda: perpendicular()[0] < 1e-6)


# 7. Mirror: everything selected (the mirror line too), Tab to the Mirror Line field, the line, OK.
def mirror_tab():
    d = cc.Design("mt")
    s = d.sketch("s", "XY")
    axis = s.line((0, -10), (0, 10))
    s.vertical(axis)
    s.line((2, 0), (8, 4))
    cc.app.edit_sketch(s)
    cc.app.view("top")
    n0 = len(s.curves)
    cc.app.sketch_tool("mirror")      # nothing selected: Objects takes the clicks
    click3((5, 2, 0))                  # the object
    cc.app.key("Tab")                 # on to the Mirror Line field
    click3((0, 5, 0))                  # the mirror line
    cc.app.key("Return")
    n1 = len(s.curves)
    cc.app.finish_sketch()
    return [n0, n1]
step("mirror_tab_ok", lambda: mirror_tab() == [2, 3])


# 20. A mirror of lines and arcs, held to the originals (the user's slot half): goes through, and
# the copies follow.
def mirror_arcs():
    d = cc.Design("mirrorarcs")
    s = d.sketch("s", "XY")
    axis = s.line((0, -20), (0, 20))
    s.vertical(axis)
    s.construction(axis)
    l1 = s.line((0, 10), (8, 10))
    arc = s.tangent_arc(l1, (8, -10))
    n0 = len(s.curves)
    s.mirror([l1, arc], axis)
    st = s.status()
    p = s.points[l1.p1]
    s.drag(l1.p1, (p[0] + 1, p[1]))
    sym = {k["refs"][0]: k["refs"][1] for k in s._data()["constraints"] if k["type"] == "symmetric"}
    q = s.points[sym[str(l1.p1)]]
    ax = s.points[axis.p0][0]   # (the midline is free: it may move with the drag)
    return len(s.curves) == n0 + 2 and st["solved"] and abs((q[0] + s.points[l1.p1][0]) / 2 - ax) < 1e-6
step("mirror_arcs_tied", mirror_arcs)

out = {"errors": [d.errors, d2.errors, d3.errors, d4.errors]}
out["ok"] = all(checks.values())
out["checks"] = checks
print("RESULT " + json.dumps(out, default=str))
cc.app.quit()

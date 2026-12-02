"""The sketch's snap pipeline, as clicked (SolidCraft's): each snap shows its label by the cursor
("Mid", "On", "X", "T", "Ctr", "H", "//", "Ext") and the click makes its constraint; Alt held
turns snapping off (but for existing points), Ctrl doesn't (it's the line tool's tangent arc),
Shift snaps to midpoints only; dashed tracking guides run from the centres / midpoints the cursor
went by; a circle's rim clicked on a line is tangent to it; an inferred constraint the sketch
already has is left out.

    cleancad --no-recover --size 1400x900 --python tests/app/sketch_snap_ui.py

Screenshots go to $CLEANCAD_SHOTS (else the temp folder): sketch_snap_*.png. Prints RESULT {..., "ok": true|false}."""
import json
import math
import os
import tempfile

import cleancad as cc

checks = {}
shots = os.environ.get("CLEANCAD_SHOTS", tempfile.gettempdir())
info = {}


def at(u, v):
    return cc.app.project((u, v, 0.0))


def move(u, v, mods=""):
    x, y = at(u, v)
    cc.app.mouse("move", x, y, modifiers=mods)
    cc.app.wait(60)
    return cc.app.ui_state().get("sketch_editor", {})


def click(u, v, mods=""):
    x, y = at(u, v)
    cc.app.mouse("move", x, y, modifiers=mods)
    cc.app.wait(60)
    cc.app.mouse("click", x, y, modifiers=mods)
    cc.app.wait(150)


def label(st):
    return (st.get("snap") or {}).get("label", "")


def cons(s, kind=None):
    return [k for k in s._data().get("constraints", []) if kind is None or k["type"] == kind]


def new_ids(before, s):
    return [k for k in cons(s) if k["id"] not in before]


try:
    d = cc.Design("snaps")
    s = d.sketch("s", "XY")
    L1 = s.line((-40, 20), (0, 20))       # its middle at (-20, 20)
    L2 = s.line((-40, -30), (-10, -10))   # slanted
    L3 = s.line((-40, -10), (-10, -30))   # crosses L2 at (-25, -20)
    C = s.circle((30, -20), r=10)
    for dim in s.dimensions:              # (no radius label over its rim: a click there would take the label)
        s.delete(dim["id"])
    L4 = s.line((-70, -60), (-30, -60))   # its middle at (-50, -60)
    R = s.rect((50, 30), (70, 45))        # level and plumb already
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.command("snap_to_grid")        # grid snap off (as UI tests have it)
    cc.app.wait(250)
    x0, y0 = at(0, 0)
    x1, y1 = at(10, 0)
    ppm = abs(x1 - x0) / 10.0             # view pixels per mm
    info["px_per_mm"] = ppm

    # Mid: the point tool by L1's middle.
    cc.app.sketch_tool("point")
    st = move(-20 + 3 / ppm, 20 + 2 / ppm)
    checks["Mid: labelled by the cursor"] = label(st) == "Mid" and st.get("label_shown") == "Mid"
    cc.app.screenshot(os.path.join(shots, "sketch_snap_mid.png"))
    before = {k["id"] for k in cons(s)}
    click(-20 + 3 / ppm, 20 + 2 / ppm)
    added = new_ids(before, s)
    checks["Mid: the click makes a midpoint constraint"] = any(k["type"] == "midpoint" and str(L1) in k["refs"] for k in added)

    # On: on L2, away from its ends and middle.
    u, v = -40 + 30 * 0.8, -30 + 20 * 0.8
    st = move(u + 1 / ppm, v - 1.5 / ppm)
    checks["On: labelled"] = label(st) == "On"
    before = {k["id"] for k in cons(s)}
    click(u + 1 / ppm, v - 1.5 / ppm)
    checks["On: the click puts the point on the curve"] = any(
        k["type"] == "coincident" and str(L2) in k["refs"] for k in new_ids(before, s))

    # Ctrl still snaps (it's the line tool's tangent arc, not snapping off).
    st = move(-40 + 30 * 0.7 - 1 / ppm, -30 + 20 * 0.7 + 1 / ppm, "ctrl")
    checks["ctrl: snapping still on"] = st.get("suppressed") is False and label(st) == "On"
    # Alt: no snapping; the click makes a free point (away from the points made).
    for mods, f in (("alt", 0.4),):
        cu, cv = -40 + 30 * f, -30 + 20 * f
        st = move(cu - 2 / ppm, cv + 2 / ppm, mods)
        checks[mods + ": snapping off (no label, suppressed)"] = st.get("suppressed") is True and label(st) == "" and \
            not (st.get("snap") or {}).get("curve")
        before = {k["id"] for k in cons(s)}
        npts = len(s.points)
        click(cu - 2 / ppm, cv + 2 / ppm, mods)
        checks[mods + ": the click adds a free point, nothing tied"] = len(s.points) == npts + 1 and not new_ids(before, s)
    # ... but an existing point is still taken.
    st = move(-40 + 2 / ppm, 20, "alt")
    checks["alt: an existing point still snaps"] = (st.get("snap") or {}).get("point") == L1.p0

    # Shift: midpoints only, from a little further off (9 px from L4's middle: past 7, within 10.5).
    st = move(-50, -60 + 9 / ppm)
    no_shift = label(st)
    st = move(-50, -60 + 9 / ppm, "shift")
    cc.app.screenshot(os.path.join(shots, "sketch_snap_shift_mid.png"))
    checks["shift: a midpoint from 9 px off (not without it)"] = label(st) == "Mid" and no_shift != "Mid" and st.get("mid_only")
    st = move(u + 1 / ppm, v - 1.5 / ppm, "shift")
    checks["shift: not on a curve"] = label(st) != "On"

    # X: where L2 and L3 cross.
    st = move(-25 + 2 / ppm, -20 + 1 / ppm)
    checks["X: labelled where two curves cross"] = label(st) == "X"
    before = {k["id"] for k in cons(s)}
    click(-25 + 2 / ppm, -20 + 1 / ppm)
    on = [k for k in new_ids(before, s) if k["type"] == "coincident"]
    checks["X: the click puts the point on both"] = {str(L2), str(L3)} <= {r for k in on for r in k["refs"]}
    cc.app.key("Escape")

    # The line tool: T, tangent to the circle from (60, 0).
    cc.app.sketch_tool("line")
    click(60, 0)
    # The tangent points from (60, 0) to the circle at (30, -20) r 10.
    dx, dy = 60 - 30, 0 + 20
    dd = math.hypot(dx, dy)
    base, alpha = math.atan2(dy, dx), math.acos(10 / dd)
    tu, tv = 30 + 10 * math.cos(base + alpha), -20 + 10 * math.sin(base + alpha)
    st = move(tu + 2 / ppm, tv + 2 / ppm)
    checks["T: labelled, with its guide"] = label(st) == "T" and (st.get("snap") or {}).get("guide")
    cc.app.screenshot(os.path.join(shots, "sketch_snap_tangent.png"))
    before = {k["id"] for k in cons(s)}
    click(tu + 2 / ppm, tv + 2 / ppm)
    checks["T: the click makes the line tangent to the circle"] = any(
        k["type"] == "tangent" and str(C) in k["refs"] for k in new_ids(before, s))
    cc.app.key("Escape")
    cc.app.key("Escape")

    # H: level with the start.
    cc.app.sketch_tool("line")
    click(10, 40)
    st = move(40, 40 + 3 / ppm)
    checks["H: labelled"] = label(st) == "H"
    before = {k["id"] for k in cons(s)}
    click(40, 40 + 3 / ppm)
    checks["H: the click makes it horizontal"] = any(k["type"] == "horizontal" for k in new_ids(before, s))
    cc.app.key("Escape")

    # //: parallel to L2 (direction (30, 20)), from (70, -50).
    click(70, -50)
    ux, uy = 30 / math.hypot(30, 20), 20 / math.hypot(30, 20)
    st = move(70 + 25 * ux + 2 / ppm * uy, -50 + 25 * uy - 2 / ppm * ux)
    checks["//: labelled, with its guide"] = label(st) == "//" and (st.get("snap") or {}).get("guide")
    before = {k["id"] for k in cons(s)}
    click(70 + 25 * ux + 2 / ppm * uy, -50 + 25 * uy - 2 / ppm * ux)
    checks["//: the click makes it parallel to that line"] = any(
        k["type"] == "parallel" and str(L2) in k["refs"] for k in new_ids(before, s))
    cc.app.key("Escape")

    # Ctr: from (0, -45) through the circle's centre, onto its far rim.
    click(0, -45)
    ox, oy = 30 - 0, -20 + 45
    dl = math.hypot(ox, oy)
    fu, fv = 0 + ox / dl * (dl + 10), -45 + oy / dl * (dl + 10)
    st = move(fu + 1 / ppm, fv)
    checks["Ctr: labelled, on the far rim"] = label(st) == "Ctr" and (st.get("snap") or {}).get("curve") == str(C)
    before = {k["id"] for k in cons(s)}
    click(fu + 1 / ppm, fv)
    centre = next(c["center"] for c in s.curves if c["id"] == str(C))
    added = new_ids(before, s)
    checks["Ctr: the click puts the centre on the line"] = any(k["type"] == "coincident" and centre in k["refs"] for k in added)
    cc.app.key("Escape")

    # Ext: on L2's extension, past (-10, -10).
    click(20, 40 - 70)
    eu, ev = -10 + 12 * ux, -10 + 12 * uy
    st = move(eu - 2 / ppm * uy, ev + 2 / ppm * ux)
    checks["Ext: labelled"] = label(st) == "Ext"
    before = {k["id"] for k in cons(s)}
    click(eu - 2 / ppm * uy, ev + 2 / ppm * ux)
    checks["Ext: the click puts the end on that line"] = any(
        k["type"] == "coincident" and str(L2) in k["refs"] for k in new_ids(before, s))
    cc.app.key("Escape")

    # A line onto two corners of the rectangle, level already: its horizontal is left out (the sketch has it).
    rect_pts = {k: v for k, v in s.points.items()}
    a = next(p for p, xy in rect_pts.items() if abs(xy[0] - 50) < 1e-6 and abs(xy[1] - 30) < 1e-6)
    b = next(p for p, xy in rect_pts.items() if abs(xy[0] - 70) < 1e-6 and abs(xy[1] - 30) < 1e-6)
    ncurves = len(s.curves)
    before = {k["id"] for k in cons(s)}
    click(50, 30)
    click(70, 30)
    cc.app.key("Escape")
    added = new_ids(before, s)
    checks["a line onto level corners: drawn, its redundant horizontal left out"] = len(s.curves) == ncurves + 1 and \
        not any(k["type"] == "horizontal" for k in added) and s.status()["solved"]
    info["onto_corners_added"] = added

    # Ctrl + click in the line tool: a tangent arc off the chain's end (tests/app/sketch_ctrl_arc_ui.py has the rest).
    cc.app.sketch_tool("line")
    click(-80, 40)
    click(-60, 40)
    narcs = len([c for c in s.curves if c["type"] == "arc"])
    nlines = len([c for c in s.curves if c["type"] == "line"])
    click(-55, 55, "ctrl")
    cc.app.key("Escape")
    checks["ctrl + click in the line tool: a tangent arc"] = \
        len([c for c in s.curves if c["type"] == "arc"]) == narcs + 1 and len([c for c in s.curves if c["type"] == "line"]) == nlines
    narcs += 1
    # ... the drag off the chain's end still is one.
    click(-80, 60)
    click(-60, 60)
    end = at(-60, 60)
    far = at(-50, 70)
    cc.app.mouse("press", end[0], end[1])
    for k in range(1, 9):
        cc.app.mouse("drag", end[0] + (far[0] - end[0]) * k / 8, end[1] + (far[1] - end[1]) * k / 8)
        cc.app.wait(20)
    cc.app.mouse("release", far[0], far[1])
    cc.app.wait(150)
    cc.app.key("Escape")
    checks["a drag off the chain's end: a tangent arc"] = len([c for c in s.curves if c["type"] == "arc"]) == narcs + 1

    # A circle's rim clicked on a line: tangent to it.
    cc.app.sketch_tool("circle")
    click(-20, 5)
    before = {k["id"] for k in cons(s)}
    click(-12, 20)
    added = new_ids(before, s)
    circle = [c for c in s.curves if c["type"] == "circle" and abs(s.points[c["center"]][0] + 20) < 1e-3]
    checks["a circle's rim on a line: tangent to it"] = any(k["type"] == "tangent" and str(L1) in k["refs"] for k in added)
    if circle:
        # Tangent: the centre as far from L1's line as the radius.
        (ax, ay), (bx, by) = s.points[L1.p0], s.points[L1.p1]
        cx, cy = s.points[circle[0]["center"]]
        gap = abs((bx - ax) * (cy - ay) - (by - ay) * (cx - ax)) / math.hypot(bx - ax, by - ay)
        checks["... it touches the line"] = abs(gap - circle[0]["radius"]) < 1e-6
        info["rim_circle"] = {"radius": circle[0]["radius"], "gap": gap}
    cc.app.key("Escape")
    cc.app.key("Escape")

    # Tracking guides: idle, the cursor goes by L1's middle, then away level with it.
    cc.app.sketch_tool("select")
    move(-20, 20)
    st = move(40, 20 + 2 / ppm)
    checks["tracking: L1's middle remembered"] = ("c:" + str(L1)) in st.get("tracking", [])
    checks["tracking: a dashed guide level with it"] = st.get("guides", 0) >= 1
    cc.app.screenshot(os.path.join(shots, "sketch_snap_guides.png"))
    # Two references: the crossing of their guides (the circle's centre, then L1's middle).
    move(30, -20)
    move(-20, 20)
    st = move(30, 20)
    checks["tracking: two references, both guides to where they cross"] = st.get("guides", 0) >= 2 and len(st.get("tracking", [])) == 2
    st = move(40, 20 + 2 / ppm, "alt")
    checks["tracking: none with Alt"] = st.get("guides", 1) == 0
    move(40, 20 + 2 / ppm)
    info["status_final"] = s.status()
    checks["the sketch still solves"] = s.status()["solved"]
    cc.app.finish_sketch()
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

ok = bool(checks) and all(checks.values())
print("RESULT " + json.dumps({"checks": checks, "info": info, "ok": ok}, default=str))
cc.app.quit()

"""The sketch tool machine (SolidCraft's): two-click shapes drawn by press-drag-release too (24 px: closer keeps the first
point only, its value boxes open); the point just placed clicked again is ignored; Esc and right-click back out one level
(a spline made with the points it has, then pending clicks, then the tool, then the selection); Backspace takes a spline's
last point back; Esc twice at idle finishes the sketch, and an empty one is deleted; one Esc at idle keeps it open.

    cleancad --no-recover --size 1400x900 --python tests/app/sketch_tools_ui.py

Prints RESULT {..., "ok": true|false}."""
import json
import os
import tempfile

import cleancad as cc

checks = {}
info = {}


def at(u, v):
    return cc.app.project((u, v, 0.0))


def state():
    return cc.app.ui_state().get("sketch_editor", {})


def move(u, v):
    x, y = at(u, v)
    cc.app.mouse("move", x, y)
    cc.app.wait(40)


def click(u, v, button="left"):
    x, y = at(u, v)
    cc.app.mouse("move", x, y)
    cc.app.wait(40)
    cc.app.mouse("click", x, y, button=button)
    cc.app.wait(120)


def drag(path):
    """Presses at the first (u, v), drags through the rest, lets go at the last."""
    x, y = at(*path[0])
    cc.app.mouse("move", x, y)
    cc.app.wait(40)
    cc.app.mouse("press", x, y)
    for u, v in path[1:]:
        x, y = at(u, v)
        cc.app.mouse("drag", x, y)
        cc.app.wait(30)
    cc.app.mouse("release", x, y)
    cc.app.wait(150)


def kinds(s, t):
    return [c for c in s.curves if c["type"] == t]


def near(p, q, tol=1e-6):
    return abs(p[0] - q[0]) < tol and abs(p[1] - q[1]) < tol


try:
    d = cc.Design("tools")
    s = d.sketch("s", "XY")
    s.point((200, 200))   # (not empty)
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.command("snap_to_grid")   # grid snap off (as UI tests have it)
    cc.app.wait(250)
    x0, _ = at(0, 0)
    x1, _ = at(10, 0)
    ppm = abs(x1 - x0) / 10.0
    info["px_per_mm"] = ppm

    # A rectangle by press-drag-release: the press one corner, the release the other.
    cc.app.sketch_tool("rectangle")
    n = len(kinds(s, "line"))
    drag([(0, 0)] + [(30 * k / 8, 20 * k / 8) for k in range(1, 9)])
    lines = kinds(s, "line")
    pts = [s.points[c[e]] for c in lines[n:] for e in ("p0", "p1")]
    checks["drag: a rectangle, press to release"] = len(lines) == n + 4 and any(near(p, (0, 0), 1e-3) for p in pts) and \
        any(near(p, (30, 20), 1e-3) for p in pts)
    checks["drag: the tool waits for the next"] = state().get("tool_on") and state().get("clicks") == 0

    # A circle likewise.
    cc.app.sketch_tool("circle")
    drag([(60, 0)] + [(60 + 20 * k / 6, 0) for k in range(1, 7)])
    circles = kinds(s, "circle")
    info["drag_circles"] = [(c, s.points[c["center"]]) for c in circles]
    checks["drag: a circle, centre to rim"] = len(circles) == 1 and abs(circles[0]["radius"] - 20) < 1e-3

    # A line by dragging: one segment, and the chain goes on from its end.
    cc.app.sketch_tool("line")
    n = len(kinds(s, "line"))
    drag([(0, 40)] + [(30 * k / 6, 40) for k in range(1, 7)])
    checks["drag: a line, and the chain goes on"] = len(kinds(s, "line")) == n + 1 and state().get("clicks") == 1
    click(30, 60)
    lines = kinds(s, "line")
    checks["... the next click is a line joined to it"] = len(lines) == n + 2 and lines[-1]["p0"] in (lines[-2]["p0"], lines[-2]["p1"])
    # Right-click: the chain ends, the tool stays; again: the tool ends.
    click(40, 70, button="right")
    checks["right-click: the chain ends, the line tool stays"] = state().get("clicks") == 0 and state().get("tool_on")
    click(40, 70, button="right")
    checks["right-click again: the tool ends"] = not state().get("tool_on")

    # Dragged out and back within 24 px: the first point only, its value boxes open.
    cc.app.sketch_tool("rectangle")
    n = len(kinds(s, "line"))
    step = 10 / ppm
    drag([(100, 0), (100 + 6 * step, 0), (100 + 8 * step, 0), (100 + 1.5 * step, 0)])
    st = state()
    checks["dragged back: no rectangle, the first point placed, boxes open"] = len(kinds(s, "line")) == n and \
        st.get("clicks") == 1 and st.get("typing")
    click(120, 15)
    checks["... the next click makes it"] = len(kinds(s, "line")) == n + 4
    # A small jitter while clicking (under 24 px): a click.
    n = len(kinds(s, "line"))
    drag([(140, 0), (140 + 0.8 * step, 0.3 * step)])
    checks["a jittery click (under 24 px): the first point"] = state().get("clicks") == 1 and len(kinds(s, "line")) == n
    click(160, 20)
    checks["... then a click: the rectangle"] = len(kinds(s, "line")) == n + 4

    # The point just placed clicked again: ignored, the tool waits as it was.
    cc.app.sketch_tool("circle")
    nc = len(kinds(s, "circle"))
    click(60, -40)
    click(60, -40)
    checks["the first point clicked again: nothing made, still waiting"] = len(kinds(s, "circle")) == nc and state().get("clicks") == 1
    click(70, -40)
    checks["... then elsewhere: the circle"] = len(kinds(s, "circle")) == nc + 1

    # Splines: Backspace takes a point back; Esc makes it; the tool stays; Esc again ends it.
    cc.app.sketch_tool("fit_spline")
    for u, v in ((0, -60), (10, -50), (20, -65), (30, -55)):
        click(u, v)
    checks["spline: four points clicked"] = state().get("clicks") == 4
    cc.app.key("Backspace")
    checks["Backspace: the last point taken back"] = state().get("clicks") == 3
    ns = len(kinds(s, "fit_spline"))
    cc.app.key("Escape")
    sp = kinds(s, "fit_spline")
    checks["Esc: the spline made with its points"] = len(sp) == ns + 1 and len(sp[-1].get("points", [])) == 3
    checks["... the tool stays"] = state().get("tool_on") and state().get("clicks") == 0
    # Right-click makes one too.
    click(0, -80)
    click(15, -75)
    click(15, -75, button="right")
    checks["right-click: a spline made"] = len(kinds(s, "fit_spline")) == ns + 2
    cc.app.key("Escape")
    checks["Esc with nothing pending: the tool ends"] = not state().get("tool_on")

    # Esc at idle: one keeps the sketch open; two (within 0.4 s) finish it.
    cc.app.select([])
    cc.app.key("Escape")
    cc.app.wait(600)
    checks["one Esc at idle: still in the sketch"] = cc.app.ui_state().get("sketch") is True
    cc.app.key("Escape")
    cc.app.wait(500)
    checks["... another after 0.5 s: still in it"] = cc.app.ui_state().get("sketch") is True
    cc.app.key("Escape")
    cc.app.key("Escape")
    cc.app.wait(300)
    checks["Esc twice at idle: the sketch finished"] = cc.app.ui_state().get("sketch") is False
    names = [t[0] for t in d.timeline()]
    checks["... and kept (it has things in it)"] = "s" in names

    # An empty sketch: Esc twice finishes it and deletes it.
    b = d.sketch("blank", "XY")
    cc.app.edit_sketch(b)
    cc.app.wait(200)
    cc.app.key("Escape")
    cc.app.key("Escape")
    cc.app.wait(300)
    names = [t[0] for t in d.timeline()]
    info["timeline"] = names
    checks["an empty sketch, Esc twice: finished and deleted"] = cc.app.ui_state().get("sketch") is False and "blank" not in names
    d.undo()
    checks["... undo brings it back"] = "blank" in [t[0] for t in d.timeline()]
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

ok = bool(checks) and all(checks.values())
print("RESULT " + json.dumps({"checks": checks, "info": info, "ok": ok}, default=str))
cc.app.quit()

"""The value boxes while drawing (SolidCraft's, Fusion's): they take the keyboard as soon as a shape starts, the live value
shown selected so typing replaces it; Tab goes between them; a typed value overrides the snaps; a value that won't do stays
in its box, framed red, the reason on the status line, nothing made; every typed value is a dimension, made in the same
undo step as the shape; a sketch command's key with the box untouched runs the command instead.

    cleancad --no-recover --size 1400x900 --python tests/app/sketch_values_ui.py

Prints RESULT {..., "ok": true|false}."""
import json
import math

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
    cc.app.wait(50)


def click(u, v):
    move(u, v)
    x, y = at(u, v)
    cc.app.mouse("click", x, y)
    cc.app.wait(120)


def kinds(s, t):
    return [c for c in s.curves if c["type"] == t]


try:
    d = cc.Design("values")
    s = d.sketch("s", "XY")
    P = s.point((40, 12))
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.command("snap_to_grid")
    cc.app.wait(250)

    # The line tool: after the first click the boxes take the keys at once.
    cc.app.sketch_tool("line")
    click(0, 0)
    move(20, 6)
    st = state()
    checks["a shape started: its boxes take the keys"] = st.get("typing") is True and st.get("typed_field") == 0
    cc.app.type("25")
    checks["typed: into the length box"] = state().get("typed", ["", ""])[0] == "25"
    cc.app.key("Tab")
    cc.app.type("30")
    checks["Tab: the angle box"] = state().get("typed", ["", ""])[1] == "30" and state().get("typed_field") == 1
    nl, nd = len(kinds(s, "line")), len(s.dimensions)
    cc.app.key("Return")
    lines = kinds(s, "line")
    ok_line = len(lines) == nl + 1
    if ok_line:
        a, b = s.points[lines[-1]["p0"]], s.points[lines[-1]["p1"]]
        info["line"] = [a, b]
        ok_line = abs(math.hypot(b[0] - a[0], b[1] - a[1]) - 25) < 1e-6 and \
            abs(math.degrees(math.atan2(b[1] - a[1], b[0] - a[0])) - 30) < 1e-6
    checks["Enter: the line as typed (25 mm at 30 deg)"] = ok_line
    checks["... both values are dimensions"] = len(s.dimensions) == nd + 2
    d.undo()
    checks["one undo takes the line and its dimensions"] = len(kinds(s, "line")) == nl and len(s.dimensions) == nd
    cc.app.key("Escape")
    cc.app.key("Escape")

    # A typed value overrides the snap: the cursor on the point P, 10 typed: the end isn't P.
    cc.app.sketch_tool("line")
    click(0, 12)
    move(40, 12)
    checks["the cursor on P snaps to it"] = (state().get("snap") or {}).get("point") == str(P)
    cc.app.type("10")
    cc.app.key("Return")
    lines = kinds(s, "line")
    end = s.points[lines[-1]["p1"]]
    checks["the typed length wins over the snap"] = lines[-1]["p1"] != str(P) and abs(end[0] - 10) < 1e-6
    cc.app.key("Escape")
    cc.app.key("Escape")

    # A value that won't do stays in its box.
    cc.app.sketch_tool("rectangle")
    click(60, 0)
    move(75, 10)
    cc.app.type("0")
    nl = len(kinds(s, "line"))
    cc.app.key("Return")
    st = state()
    info["zero"] = st.get("typed_errors")
    checks["0 as a width: refused, kept in its box, said"] = len(kinds(s, "line")) == nl and st.get("typed", [""])[0] == "0" and \
        bool(st.get("typed_errors", [""])[0]) and "greater than zero" in cc.app.widget_text("prompt:text")
    cc.app.key("Backspace")
    checks["... typing again clears the complaint"] = not state().get("typed_errors", ["x"])[0]
    cc.app.type("(qq9)")
    cc.app.key("Return")
    checks["a value that doesn't read: refused, kept"] = len(kinds(s, "line")) == nl and state().get("typed", [""])[0] == "(qq9)" and \
        bool(state().get("typed_errors", [""])[0])
    for _ in range(5):
        cc.app.key("Backspace")
    cc.app.type("12")
    cc.app.key("Tab")
    cc.app.type("8")
    nd = len(s.dimensions)
    cc.app.key("Return")
    lines = kinds(s, "line")[nl:]
    xs = sorted({round(s.points[c[e]][0], 3) for c in lines for e in ("p0", "p1")})
    ys = sorted({round(s.points[c[e]][1], 3) for c in lines for e in ("p0", "p1")})
    info["rect"] = [xs, ys, len(s.dimensions) - nd, len(lines)]
    checks["then 12 by 8: the rectangle, two dimensions"] = len(lines) == 4 and xs == [60, 72] and ys == [0, 8] and len(s.dimensions) == nd + 2
    cc.app.key("Escape")

    # Polygon sides: 2 won't do.
    cc.app.sketch_tool("polygon")
    click(100, 0)
    move(110, 0)
    cc.app.type("6")
    cc.app.key("Tab")
    cc.app.type("2")
    nl = len(kinds(s, "line"))
    cc.app.key("Return")
    checks["2 sides: refused, kept in its box"] = len(kinds(s, "line")) == nl and state().get("typed", ["", ""])[1] == "2" and \
        bool(state().get("typed_errors", ["", ""])[1])
    cc.app.key("Backspace")
    cc.app.type("5")
    cc.app.key("Return")
    checks["5 sides: the pentagon"] = len(kinds(s, "line")) == nl + 5
    cc.app.key("Escape")

    # A command's key with the box untouched: the command, not a value (C: the circle tool).
    cc.app.sketch_tool("line")
    click(0, -30)
    move(10, -30)
    cc.app.key("C")
    cc.app.wait(100)
    st = state()
    checks["C with the box untouched: the circle tool (no value started)"] = st.get("clicks") == 0 and not st.get("typed", ["x"])[0]
    click(0, -30)
    move(8, -30)
    cc.app.type("10")
    nc = len(kinds(s, "circle"))
    cc.app.key("Return")
    circ = kinds(s, "circle")
    checks["... a circle of 10 typed: diameter 10"] = len(circ) == nc + 1 and abs(circ[-1]["radius"] - 5) < 1e-6
    cc.app.key("Escape")
    cc.app.key("Escape")
    checks["the sketch solves"] = s.status()["solved"]
    cc.app.finish_sketch()
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

ok = bool(checks) and all(checks.values())
print("RESULT " + json.dumps({"checks": checks, "info": info, "ok": ok}, default=str))
cc.app.quit()

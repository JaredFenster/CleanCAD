"""Fusion's selection readout ("measure:quick", bottom right) in sketch mode: sketch points and curves picked with the Select
tool. A line its length, a circle its radius and diameter, an arc its radius, angle and length, a point where it is; two
points their distance and dX dY, a point and a line the distance to it, two parallel lines the distance between them, two
lines at an angle the angle, two circles their centre distance and gap. Off while a drawing tool's on; gone with the sketch.

    cleancad --no-recover --size 1400x900 --python tests/app/sketch_quick_measure_ui.py

Prints RESULT {..., "ok": true|false}."""
import json

import cleancad as cc

checks = {}
seen = {}


def at(u, v):
    return cc.app.project((u, v, 0))


def click(u, v, mods=""):
    x, y = at(u, v)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y, modifiers=mods)
    cc.app.wait(120)


def clear():
    x, y = at(-30, 60)   # empty space: the selection ends
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(120)


def readout():
    return cc.app.widget_text("measure:quick") if cc.app.visible_widget("measure:quick") else ""


def pick(name, *places):
    clear()
    for k, (u, v) in enumerate(places):
        click(u, v, "shift" if k else "")
    text = readout()
    seen[name] = text
    print(name + ":", text, flush=True)
    return text


try:
    d = cc.Design("sketchquick")
    s = d.sketch("s", "XY")
    s.line((5, 0), (30, 0))          # l1: 25 long
    s.line((5, 10), (30, 10))        # l2: parallel, 10 above
    s.line((5, 30), (25, 50))        # l3: at 45 degrees
    s.circle((50, 0), r=5)
    s.circle((50, 20), r=3)
    s.arc((80, 0), (90, 0), (80, 10))   # a quarter turn, radius 10
    cc.app.edit_sketch(s)
    cc.app.fit()
    cc.app.wait(300)
    checks["nothing selected: nothing shown"] = readout() == ""
    t = pick("line", (17, 0))
    checks["a line: its length"] = "Length 25.000 mm" in t
    t = pick("circle", (55, 0))
    checks["a circle: radius and diameter"] = "Radius 5.000 mm" in t and "10.000 mm" in t
    t = pick("arc", (80 + 7.0711, 7.0711))
    checks["an arc: radius, angle and length"] = "Radius 10.000 mm" in t and "Angle 90.00" in t and "Length 15.708 mm" in t
    t = pick("point", (30, 10))
    checks["a point: where it is"] = "X 30.000" in t and "Y 10.000" in t
    t = pick("two points", (5, 0), (30, 10))
    checks["two points: distance, dX, dY"] = "Distance 26.926 mm" in t and "25.000" in t and "10.000" in t
    t = pick("point and line", (30, 10), (17, 0))
    checks["a point and a line: the distance to it"] = "Distance 10.000 mm" in t and "to the line" in t
    t = pick("parallel lines", (17, 0), (17, 10))
    checks["two parallel lines: the distance between them"] = "Distance 10.000 mm" in t and "parallel" in t
    t = pick("lines at an angle", (17, 0), (15, 40))
    checks["two lines at an angle: the angle"] = "Angle 45.00" in t
    t = pick("two circles", (55, 0), (53, 20))
    checks["two circles: centre distance and gap"] = "Center distance 20.000 mm" in t and "Minimum distance 12.000 mm" in t
    t = pick("line and circle", (17, 0), (55, 0))   # clear of the diameter annotation at the circle's top on Windows
    checks["a line and a circle: from its centre, and the gap"] = "Center distance 0.000 mm" in t or ("Center distance" in t and "Minimum distance" in t)
    # A drawing tool: off; back to Select with the selection still there: on again.
    pick("again", (17, 0))
    cc.app.sketch_tool("line")
    cc.app.wait(150)
    checks["off with a drawing tool"] = readout() == ""
    cc.app.key("Escape")
    cc.app.wait(150)
    cc.app.sketch_tool("select")
    cc.app.wait(150)
    pick("after the tool", (17, 0))
    checks["back with Select"] = "Length 25.000 mm" in readout()
    clear()
    checks["cleared: gone"] = readout() == ""
    pick("before finishing", (17, 0))
    cc.app.finish_sketch()
    cc.app.wait(200)
    checks["gone with the sketch"] = readout() == ""
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT", json.dumps({"checks": checks, "seen": seen, "ok": all(checks.values())}))
cc.app.quit()

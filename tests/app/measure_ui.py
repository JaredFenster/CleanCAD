# Inspect > Measure, driven as a user would: run with
#   cleancad --no-recover --size 1400x900 --python tests/app/measure_ui.py
# Prints RESULT {..., "ok": ...}; a picture goes where CLEANCAD_MEASURE_SHOT says.
import json
import math
import os
import traceback

import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def click(world):
    x, y = cc.app.project(world)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(20)


def text(name):
    return cc.app.widget_text("measure:" + name)


def run():
    # A 40 x 20 x 10 block with a 6 mm hole through it at (10, 0), and a block 15 mm off its side.
    d = cc.Design("measure")
    s = d.sketch("base", "XY")
    s.rect((-20, -10), (20, 10))
    s.circle((10, 0), d="6 mm")
    d.extrude("plate", s, "10 mm")
    s2 = d.sketch("other", "XY")
    s2.rect((35, -10), (45, 10))
    d.extrude("block", s2, "10 mm", op="new")
    d.errors
    plate = d.bodies[0]["id"]
    block = d.bodies[1]["id"]
    cc.app.view("top")
    cc.app.hide("sketches")
    cc.app.wait(50)

    # ---- the API: what the dialog shows comes from here
    top = d.faces(plate).normal("+Z").max("Z").first
    m = d.measure(top)
    check("a face's area", abs(m["area"] - (800 - math.pi * 9)) < 1e-6 and m["type"] == "plane", m)
    hole = d.faces(plate).type("cylinder").first
    m = d.measure(hole)
    check("a hole's diameter", abs(m["diameter"] - 6) < 1e-9 and m["type"] == "cylinder", m)
    m = d.measure(plate)
    check("a body's volume", abs(m["volume"] - (800 - math.pi * 9) * 10) < 1e-6 and m["kind"] == "body", m)
    m = d.measure(plate, block)
    check("between bodies", abs(m["distance"] - 15) < 1e-9 and abs(m["dx"] - 15) < 1e-9 and abs(m["dy"]) < 1e-9, m)
    side = d.faces(plate).normal("+X").max("X").first
    m = d.measure(top, side)
    check("two faces square", abs(m["angle"] - 90) < 1e-9 and m["distance"] < 1e-6, m)
    m = d.measure(top, d.faces(plate).normal("-Z").min("Z").first)
    check("two faces parallel", abs(m["angle"]) < 1e-9 and abs(m["distance"] - 10) < 1e-9, m)
    line = d.edges(plate).parallel("Z").first
    m = d.measure(line, top)
    check("a line square to a plane", abs(m["angle"] - 90) < 1e-9, m)
    m = d.measure(hole, side)
    check("a cylinder's axis along a face", abs(m["angle"]) < 1e-9, m)
    circle = d.edges(plate).type("circle").first
    m = d.measure(circle)
    check("a circular edge", abs(m["radius"] - 3) < 1e-9 and abs(m["length"] - 6 * math.pi) < 1e-9, m)
    check("from origin axis", abs(d.measure(hole, "Z")["center_distance"] - 10) < 1e-9, d.measure(hole, "Z"))
    try:
        d.measure("nothing")
        check("a wrong name is refused", False)
    except Exception as e:
        check("a wrong name is refused", True, str(e))

    # ---- the dialog: the I key opens it
    cc.app.key("I")
    cc.app.wait(30)
    check("I opens it", cc.app.visible_widget("measure:panel"))
    check("asks for a click", "Click" in text("selection1"), text("selection1"))
    click((-5, 0, 10))
    one = text("selection1")
    check("one click: its size", "Flat Face" in one and "771.726" in one, one)
    check("nothing to compare yet", not cc.app.visible_widget("measure:results"))
    check("the pick shows on the model", len(cc.app.selection()) == 1 and cc.app.selection()[0]["kind"] == "face", cc.app.selection())
    # A hole's rim (away from its seam's vertex).
    x, y = cc.app.project((10, 3, 10))
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(20)
    two = text("selection2")
    check("second click: its size", "Circular Edge" in two and "6.000" in two, two)
    check("the results", cc.app.visible_widget("measure:results") and "Minimum Distance" in text("results"), text("results"))
    # The other body, from the plate's top: a third click starts again.
    click((40, 0, 10))
    check("a third click starts again", "Flat Face" in text("selection1") and not cc.app.visible_widget("measure:results"), text("selection1"))
    click((-5, 0, 10))
    res = text("results")
    check("between tops: 15 mm", "15.000" in res and "Angle" in res and "0.000 deg" in res, res)
    shot = os.environ.get("CLEANCAD_MEASURE_SHOT")
    if shot:
        cc.app.view("iso")
        cc.app.wait(150)
        cc.app.screenshot(shot, -1)
        cc.app.view("top")
        cc.app.wait(50)
    # Precision.
    cc.app.set_widget("measure:precision", "0.0")
    check("precision", "15.0 mm" in text("results") and "15.00" not in text("results"), text("results"))
    cc.app.set_widget("measure:precision", "0.000")
    # Bodies.
    cc.app.set_widget("measure:filter", "Body")
    check("the filter starts again", "Click" in text("selection1"), text("selection1"))
    click((-5, 0, 10))
    check("a body's volume in the dialog", "Volume" in text("selection1") and "40.000 x 20.000 x 10.000" in text("selection1"), text("selection1"))
    click((40, 0, 10))
    check("between bodies in the dialog", "15.000" in text("results"), text("results"))
    # Restart, and undo taking away what was picked.
    cc.app.mouse("click", 5, 5, widget="measure:restart")
    cc.app.wait(20)
    check("restart", "Click" in text("selection1") and cc.app.selection() == [], text("selection1"))
    cc.app.set_widget("measure:filter", "Geometry")
    click((40, 0, 10))
    check("picked before the undo", "Flat Face" in text("selection1"), text("selection1"))
    d.undo()
    d.errors
    cc.app.wait(100)
    check("an undo that takes it away starts again", "Click" in text("selection1"), text("selection1"))
    d.redo()
    d.errors
    cc.app.wait(100)
    # A sketch's own: measure runs over a sketch being edited, and gives it back.
    cc.app.edit_sketch(s)
    cc.app.wait(50)
    cc.app.command("measure")
    cc.app.wait(30)
    check("opens over a sketch", cc.app.visible_widget("measure:panel"))
    x, y = cc.app.project((0, 10, 0))
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(20)
    check("a sketch's line", "Straight Edge" in text("selection1") and "40.000" in text("selection1"), text("selection1"))
    cc.app.key("Escape", widget="measure:panel")
    cc.app.wait(50)
    check("Escape closes", not cc.app.visible_widget("measure:panel"))
    before = len(s.curves)
    cc.app.sketch_tool("line")
    a, b = cc.app.project((-30, -30, 0)), cc.app.project((-30, 30, 0))
    cc.app.mouse("click", a[0], a[1])
    cc.app.wait(20)
    cc.app.mouse("click", b[0], b[1])
    cc.app.wait(20)
    cc.app.key("Escape")
    cc.app.key("Escape")
    cc.app.wait(30)
    check("the sketch has its input back", len(s.curves) > before, (before, len(s.curves)))
    cc.app.finish_sketch()
    cc.app.wait(50)
    # Closing it leaves the selection as the view's own again.
    cc.app.command("measure")
    cc.app.wait(30)
    click((-5, 0, 10))
    cc.app.mouse("click", 5, 5, widget="measure:close")
    cc.app.wait(50)
    check("the button closes", not cc.app.visible_widget("measure:panel"))
    check("no pick left", cc.app.selection() == [], cc.app.selection())
    x, y = cc.app.project((-5, 0, 10))
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(20)
    check("the view selects again", len(cc.app.selection()) == 1, cc.app.selection())


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

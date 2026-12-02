# The Appearance tool's paint stroke and its colour grid: with a colour chosen, a left drag paints every face (or body) it
# passes over, as clicking each would, all one undo step; Esc during the stroke takes it back. Without a colour a drag
# paints nothing. The grid: sixty colours and more ("appearance:swatch:<rrggbb>"), a click on one paints with it.
#   QT_QPA_PLATFORM=offscreen cleancad --no-recover --size 1400x900 --python tests/app/appearance_paint_ui.py
# Prints RESULT {..., "ok": ...}.
import json
import traceback

import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def faces_painted(d):
    return d._definition().get("faceAppearance", [])


def stroke(points, esc=False, steps=10):
    """A left drag through the screen points of these world points (the mouse moved over the first first)."""
    xy = [cc.app.project(p) for p in points]
    cc.app.mouse("move", *xy[0])
    cc.app.mouse("press", *xy[0])
    for (ax, ay), (bx, by) in zip(xy, xy[1:]):
        for i in range(1, steps + 1):
            cc.app.mouse("drag", ax + (bx - ax) * i / steps, ay + (by - ay) * i / steps)
    if esc:
        cc.app.key("Escape")
        cc.app.wait(20)
    cc.app.mouse("release", *xy[-1])
    cc.app.wait(40)


def run():
    d = cc.Design("paint")
    s = d.sketch("base", "XY")
    s.rect((-20, -20), (20, 20))
    d.extrude("block", s, "20 mm")
    s2 = d.sketch("b", "XY")
    s2.rect((40, -10), (60, 10))
    d.extrude("other", s2, "10 mm", op="new")
    d.errors
    cc.app.hide("sketches")
    cc.app.view("iso")
    cc.app.wait(80)

    cc.app.key("A")
    cc.app.wait(30)
    check("A opens Appearance", cc.app.visible_widget("appearance:panel"))
    ids = cc.app.widget_text("appearance:swatches").split()
    hexes = [i for i in ids if len(i) == 6 and all(c in "0123456789abcdef" for c in i)]
    check("a grid of colours: sixty or so", len(hexes) >= 50, len(hexes))
    check("light to dark, every hue, and greys white to black", "ffffff" in hexes and "000000" in hexes, hexes[:5])
    check("the materials by name are still there", all(n in ids for n in ("brass", "steel", "abs_red", "none")), ids[-10:])
    check("and More... for any colour", "more" in ids)
    for i in ids:
        if not cc.app.visible_widget("appearance:swatch:" + i):
            check("every swatch is shown: " + i, False)
            break

    # Faces, a colour from the grid.
    cc.app.mouse("click", 5, 5, widget="appearance:target:faces")
    pick = hexes[5]
    cc.app.mouse("click", 5, 5, widget="appearance:swatch:" + pick)
    cc.app.wait(30)
    check("a grid colour with nothing picked paints nothing", faces_painted(d) == [])
    depth = d._doc.undo_depth
    # Across three faces: the top, then down the front (-Y), then round onto the right (+X).
    stroke([(0, 0, 20), (0, -20, 10), (20, 0, 10)])
    d.errors
    painted = faces_painted(d)
    check("the stroke painted the three faces it passed over", len(painted) == 3, painted)
    check("each with the grid's colour", all(f["color"] == "#" + pick for f in painted), [f["color"] for f in painted])
    check("one undo step for the stroke", d._doc.undo_depth == depth + 1, (depth, d._doc.undo_depth))
    check("it says so", "undo" in cc.app.widget_text("appearance:status").lower(), cc.app.widget_text("appearance:status"))
    d.undo()
    d.errors
    check("one undo takes all three back", faces_painted(d) == [], faces_painted(d))
    d.redo()
    d.errors
    check("redo brings the stroke back", len(faces_painted(d)) == 3)

    # Esc during a stroke: taken back, the tool stays.
    cc.app.mouse("click", 5, 5, widget="appearance:swatch:brass")
    cc.app.wait(30)
    before = json.dumps(faces_painted(d), sort_keys=True)
    depth = d._doc.undo_depth
    stroke([(-10, -20, 10), (20, -10, 10)], esc=True)
    d.errors
    check("Esc in a stroke takes it back", json.dumps(faces_painted(d), sort_keys=True) == before, faces_painted(d))
    check("no undo step left by it", d._doc.undo_depth == depth, (depth, d._doc.undo_depth))
    check("the tool stays open", cc.app.visible_widget("appearance:panel"))

    # Bodies: a stroke across both bodies paints both, one step.
    cc.app.mouse("click", 5, 5, widget="appearance:target:bodies")
    cc.app.mouse("click", 5, 5, widget="appearance:swatch:" + hexes[20])
    cc.app.wait(30)
    depth = d._doc.undo_depth
    stroke([(0, 0, 20), (50, 0, 10)], steps=20)
    d.errors
    colours = [b["color"] for b in d.bodies]
    check("a stroke over two bodies paints both", colours == ["#" + hexes[20]] * 2, colours)
    check("one undo step", d._doc.undo_depth == depth + 1, (depth, d._doc.undo_depth))
    # Another swatch repaints what the stroke painted (as after a click); a click then paints just what's clicked.
    cc.app.mouse("click", 5, 5, widget="appearance:swatch:steel")
    cc.app.wait(30)
    d.errors
    check("a swatch after a stroke repaints what it painted", [b["appearance"] for b in d.bodies] == ["Steel", "Steel"],
          [(b["color"], b["appearance"]) for b in d.bodies])
    x, y = cc.app.project((50, 0, 10))
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(30)
    cc.app.mouse("click", 5, 5, widget="appearance:swatch:copper")
    cc.app.wait(30)
    d.errors
    check("a click paints just the body clicked", [b["appearance"] for b in d.bodies] == ["Steel", "Copper"],
          [(b["color"], b["appearance"]) for b in d.bodies])
    cc.app.key("Escape", widget="appearance:panel")
    cc.app.wait(30)

    # Without a colour: a drag paints nothing (clicks pick, as before).
    cc.app.key("A")
    cc.app.wait(30)
    cc.app.mouse("click", 5, 5, widget="appearance:target:faces")
    depth = d._doc.undo_depth
    before = json.dumps(faces_painted(d), sort_keys=True)
    stroke([(0, 0, 20), (0, -20, 10)])
    d.errors
    check("without a colour, a drag paints nothing", json.dumps(faces_painted(d), sort_keys=True) == before and d._doc.undo_depth == depth)
    cc.app.key("Escape", widget="appearance:panel")
    cc.app.wait(30)


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

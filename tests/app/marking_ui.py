# The marking menu (right-click in the view), driven as a user would: run with
#   cleancad --no-recover --size 1400x900 --python tests/app/marking_ui.py
# Prints RESULT {..., "ok": ...}; pictures go in CLEANCAD_SHOTS when it's set.
import json
import os
import traceback

import cleancad as cc

checks = {}
SHOTS = os.environ.get("CLEANCAD_SHOTS")


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def is_open():
    return cc.app.visible_widget("marking:menu")


def rows():
    """{place: name} (the list's in order under "list"), and which it points at."""
    out = {"list": []}
    hot = None
    for line in cc.app.widget_text("marking:menu").splitlines():
        h = line.startswith("> ")
        cells = line.removeprefix("> ").split("\t")
        if cells[0] == "middle":
            continue
        if cells[0] == "list":
            out["list"].append(cells[1])
        else:
            out[cells[0]] = cells[1]
        if h:
            hot = cells[1]
    return out, hot


def middle():
    """The menu's middle in its own coordinates (the screen's edge may have moved it off the cursor)."""
    for line in cc.app.widget_text("marking:menu").splitlines():
        cells = line.split("\t")
        if cells[0] == "middle":
            return tuple(int(v) for v in cells[1].split(","))


def press(world=None, at=None):
    x, y = at if at else cc.app.project(world)
    cc.app.mouse("press", x, y, button="right")
    cc.app.wait(20)
    return x, y


def release(x, y):
    cc.app.mouse("release", x, y, button="right")
    cc.app.wait(40)


# Relative to the middle: N, E, S, ...
UP, RIGHT, DOWN, LEFT = (0, -80), (100, 0), (0, 80), (-100, 0)


def flick(x, y, d):
    cc.app.mouse("drag", x + d[0], y + d[1], button="right")
    cc.app.wait(20)


def shot(name):
    if SHOTS:
        cc.app.wait(40)
        cc.app.grab_widget("marking:menu", os.path.join(SHOTS, name))


def close_it():
    if is_open():
        cc.app.key("Escape", widget="marking:menu")
        cc.app.wait(40)


def run():
    d = cc.Design("marking")
    s = d.sketch("base", "XY")
    s.rect((-20, -10), (20, 10))
    d.extrude("plate", s, "10 mm")
    d.errors
    cc.app.view("top")
    cc.app.hide("sketches")
    cc.app.wait(60)
    top = (-5, 0, 10)
    empty = (70, 40, 10)

    # On nothing: the eight, and the view's own in the list.
    x, y = press(empty)
    check("a right press opens it", is_open())
    r, hot = rows()
    check("the eight places", r.get("NE") == "Delete" and r.get("E") == "Press Pull" and r.get("SE") == "Undo" and r.get("S") == "Redo"
          and r.get("SW") == "Move/Copy" and r.get("W") == "Hole" and r.get("NW") == "Create Sketch", r)
    check("Repeat is there, with nothing to repeat yet", r.get("N") == "Repeat" and "(off)" in cc.app.widget_text("marking:menu"), r.get("N"))
    check("the list, nothing selected", "Fit" in r["list"] and "Measure" in r["list"] and "Change Parameters" in r["list"], r["list"])
    check("pointing at nothing yet", hot is None)
    shot("marking_nothing.png")

    # A flick: press, move, let go: it runs, without selecting anything or orbiting.
    flick(x, y, LEFT)
    check("the flick points at Hole", rows()[1] == "Hole", rows()[1])
    flick(x, y, (5, 5))
    check("back in the middle: at nothing", rows()[1] is None, rows()[1])
    flick(x, y, RIGHT)
    check("the flick points at Press Pull", rows()[1] == "Press Pull", rows()[1])
    release(x + RIGHT[0], y + RIGHT[1])
    cc.app.wait(50)
    check("the flick ran it", not is_open() and cc.app.visible_widget("command:distance"), None)
    # In a command: OK and Cancel.
    x, y = press(empty)
    r, _ = rows()
    check("in a command: OK / Cancel", r.get("N") == "OK" and r.get("S") == "Cancel" and "E" not in r, r)
    flick(x, y, DOWN)
    release(x + DOWN[0], y + DOWN[1])
    cc.app.wait(60)
    check("Cancel by the menu", not cc.app.visible_widget("command:distance") and len(d.timeline()) == 2, d.timeline())

    # Repeat now has something.
    x, y = press(empty)
    check("Repeat says what", rows()[0].get("N") == "Repeat Press Pull", rows()[0].get("N"))
    flick(x, y, UP)
    release(x + UP[0], y + UP[1])
    cc.app.wait(50)
    check("Repeat runs it", cc.app.visible_widget("command:distance"))
    cc.app.key("Escape")
    cc.app.wait(50)

    # A click: let go on the spot and it stays, to click on.
    x, y = press(empty)
    release(x, y)
    check("let go on the spot: it stays", is_open())
    cc.app.key("Escape", widget="marking:menu")
    cc.app.wait(40)
    check("Esc closes it", not is_open())
    x, y = press(empty)
    release(x, y)
    mx, my = middle()
    cc.app.mouse("move", mx + LEFT[0], my + LEFT[1], widget="marking:menu")
    check("moving points", rows()[1] == "Hole", rows()[1])
    cc.app.mouse("click", 2, 2, button="right", widget="marking:menu")
    cc.app.wait(40)
    check("a right click leaves it, running nothing", not is_open() and not cc.app.visible_widget("command:diameter"))
    x, y = press(empty)
    release(x, y)
    mx, my = middle()
    cc.app.mouse("move", mx + LEFT[0], my + LEFT[1], widget="marking:menu")
    cc.app.mouse("press", mx + LEFT[0], my + LEFT[1], widget="marking:menu")
    cc.app.wait(60)
    check("a click on it runs it", not is_open() and cc.app.visible_widget("command:diameter"), None)
    cc.app.key("Escape")
    cc.app.wait(50)
    cc.app.select([])

    # On a face: it's selected, and the list is about it.
    x, y = press(top)
    sel = cc.app.selection()
    check("a right click on a face selects it", len(sel) == 1 and sel[0]["kind"] == "face", sel)
    r, _ = rows()
    check("a face's list", "Create Sketch" in r["list"] and "Hide Body" in r["list"] and "Measure" in r["list"] and "Fit" not in r["list"], r["list"])
    shot("marking_face.png")
    # Its Create Sketch: from the list, which is below the bottom pill.
    i = r["list"].index("Create Sketch")
    mx, my = middle()
    release(x, y)
    # Rows are 26 tall, from 98 + 15 + 10 + 4 below the middle.
    cc.app.mouse("move", mx, my + 127 + 26 * i + 13, widget="marking:menu")
    check("pointing at a row of the list", rows()[1] == "Create Sketch", rows()[1])
    before = len(d.timeline())
    cc.app.mouse("press", mx, my + 127 + 26 * i + 13, widget="marking:menu")
    cc.app.wait(80)
    check("a sketch on the face", len(d.timeline()) == before + 1 and d.timeline()[-1][1] == "sketch", d.timeline())

    # In a sketch: its tools around, Finish Sketch first in the list.
    x, y = press(empty)
    r, _ = rows()
    check("in a sketch", r.get("E") == "Line" and r.get("W") == "Center Diameter Circle" and r["list"][0] == "Finish Sketch", r)
    shot("marking_sketch.png")
    flick(x, y, RIGHT)
    release(x + RIGHT[0], y + RIGHT[1])
    cc.app.wait(40)
    # The Line tool it started draws (and a right click on it ends the tool first, no menu).
    sk = d.sketch_of(d.timeline()[-1][0])
    a, b = cc.app.project((-15, -5, 10)), cc.app.project((-15, 5, 10))
    n = len(sk.curves)
    cc.app.mouse("click", a[0], a[1])
    cc.app.wait(20)
    cc.app.mouse("click", b[0], b[1])
    cc.app.wait(20)
    cc.app.mouse("press", b[0], b[1], button="right")
    cc.app.mouse("release", b[0], b[1], button="right")
    cc.app.wait(20)
    check("the tool drew, a right click ended its chain and no menu came", len(sk.curves) > n and not is_open(), (n, len(sk.curves)))
    cc.app.mouse("press", b[0], b[1], button="right")
    cc.app.mouse("release", b[0], b[1], button="right")
    cc.app.wait(20)
    check("again: the tool ends, still no menu", not is_open())
    x, y = press(empty)
    check("again: now the menu", is_open())
    r, _ = rows()
    mx, my = middle()
    release(x, y)
    cc.app.mouse("press", mx, my + 127 + 13, widget="marking:menu")
    cc.app.wait(80)
    x, y = press(empty)
    check("Finish Sketch from the list: back to the model's menu", rows()[0].get("E") == "Press Pull", rows()[0])
    close_it()
    cc.app.select([])

    # Delete: a face (Delete Face), an undoable step; then a body (Remove).
    d2 = cc.Design("marking2")
    sa = d2.sketch("a", "XY")
    sa.rect((-30, -10), (-10, 10))
    d2.extrude("one", sa, "10 mm")
    sb = d2.sketch("b", "XY")
    sb.rect((10, -10), (30, 10))
    d2.extrude("two", sb, "10 mm", op="new")
    d2.errors
    cc.app.view("top")
    cc.app.hide("sketches")
    cc.app.wait(60)
    cc.app.select([{"body": d2.bodies[1]["id"], "kind": "body"}])
    cc.app.wait(20)
    x, y = press(at=cc.app.project((70, 40, 10)))
    check("a selected body stays selected on nothing", len(cc.app.selection()) == 1 and cc.app.selection()[0]["kind"] == "body", cc.app.selection())
    r, _ = rows()
    check("a body's list", "Hide Body" in r["list"], r["list"])
    flick(x, y, (70, -70))
    check("pointing at Delete", rows()[1] == "Delete", rows()[1])
    release(x + 70, y - 70)
    d2.errors
    cc.app.wait(60)
    check("Delete removes the body", len(d2.bodies) == 1 and d2.timeline()[-1][1] == "remove", d2.timeline())
    check("nothing selected after", cc.app.selection() == [])
    d2.undo()
    d2.errors
    check("one undo brings it back", len(d2.bodies) == 2, len(d2.bodies))
    d2.redo()
    d2.errors
    d2.rollback(None)
    d2.undo()
    d2.errors
    # The Hide Body row.
    x, y = press((-20, 0, 10))
    r, _ = rows()
    i = r["list"].index("Hide Body")
    mx, my = middle()
    release(x, y)
    cc.app.mouse("press", mx, my + 127 + 26 * i + 13, widget="marking:menu")
    cc.app.wait(60)
    check("Hide Body", not cc.app.visible(d2.bodies[0]["name"]), None)
    cc.app.show(d2.bodies[0]["name"])
    check("no menu left", not is_open())


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

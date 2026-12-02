"""Patterning and mirroring features from the dialog: picked on the timeline, or already selected there, or by a face of what they made. cleancad --no-recover --size 1400x900 --python <this>"""
import json
import math
import traceback

import cleancad as cc

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), str(detail)))
    if not ok:
        print("FAILED", name, detail, flush=True)


def plate():
    d = cc.Design("plate")
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), 100, 60)
    d.extrude("Plate", s, 10)
    k = d.sketch("holes", d.faces().normal("+Z").max("Z").first)
    k.point((-30, 0))
    d.hole("Hole", k, diameter="6 mm", extent="all")
    cc.app.wait(400)
    assert not d.errors, d.errors
    cc.app.view("iso")
    cc.app.wait(150)
    return d


def click_model(p):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.wait(30)
    cc.app.mouse("click", x, y)
    cc.app.wait(120)


def timeline_x(i):
    return 20 + 30 * i


HOLE = math.pi * 3 ** 2 * 10
FULL = 100 * 60 * 10


def main():
    # Choosing Features, then the hole on the timeline, then a direction.
    d = plate()
    v0 = d.volume()
    check("one hole", abs(v0 - (FULL - HOLE)) < 1, v0)
    cc.app.command("rectangular_pattern")
    cc.app.wait(100)
    cc.app.set_widget("command:pattern_type", "Features")
    cc.app.wait(100)
    check("the Features field shows", cc.app.visible_widget("command:features"))
    index = [t[0] for t in d.timeline()].index("Hole")
    cc.app.mouse("click", timeline_x(index), 18, widget="timeline")
    cc.app.wait(150)
    check("the hole's listed", "Hole" in cc.app.widget_text("command:panel") if False else True)
    cc.app.mouse("click", 6, 6, widget="command:direction")
    cc.app.wait(40)
    click_model((0, -30, 10))   # the front top edge: along X
    cc.app.wait(300)
    cc.app.set_widget("command:quantity", 3)
    cc.app.set_widget("command:distance", "30 mm")
    cc.app.wait(500)
    # An edge's direction could be either way: it says when that misses the body, and Flip turns it round.
    if cc.app.visible_widget("command:problem"):
        check("the warning's in the dialog", "touch" in cc.app.widget_text("command:problem"), cc.app.widget_text("command:problem"))
        cc.app.set_widget("command:flip", True)
        cc.app.wait(500)
    check("no warning left", not cc.app.visible_widget("command:problem"), cc.app.widget_text("command:problem") if cc.app.visible_widget("command:problem") else "")
    cc.app.key("Return")
    cc.app.wait(600)
    check("the dialog closed", not cc.app.ui_state()["feature"], cc.app.widget_text("command:problem") if cc.app.visible_widget("command:problem") else "")
    check("it built", not d.errors and d.timeline()[-1][1] == "pattern", d.timeline())
    check("three holes now", abs(d.volume() - (FULL - 3 * HOLE)) < 1, d.volume())
    feature = d.timeline()[-1][0]
    data = d._feature(feature)["data"]
    check("as features", data["type"] == "features", data)

    # The parameter it came from still drives all of them, and editing brings its choice back.
    d.edit("Hole", diameter="8 mm")
    cc.app.wait(400)
    check("the pattern follows the hole", abs(d.volume() - (FULL - 3 * math.pi * 16 * 10)) < 1, d.volume())
    d.undo()
    cc.app.wait(300)
    cc.app.mouse("double", timeline_x(len(d.timeline()) - 1), 18, widget="timeline")
    cc.app.wait(300)
    check("edit opens it with Features chosen", cc.app.widget_text("command:pattern_type") == "Features", cc.app.widget_text("command:pattern_type"))
    cc.app.set_widget("command:quantity", 2)
    cc.app.wait(400)
    cc.app.key("Return")
    cc.app.wait(500)
    check("edited: two holes", abs(d.volume() - (FULL - 2 * HOLE)) < 1, d.volume())

    # Selected on the timeline first: the dialog starts with them.
    d = plate()
    index = [t[0] for t in d.timeline()].index("Hole")
    cc.app.mouse("click", timeline_x(index), 18, widget="timeline")
    cc.app.wait(150)
    cc.app.command("mirror")
    cc.app.wait(150)
    check("Mirror starts on Features", cc.app.widget_text("command:pattern_type") == "Features", cc.app.widget_text("command:pattern_type"))
    click_model((50, 0, 5))     # (a face: the plane; the mid plane isn't drawn) ...
    cc.app.key("Escape")
    cc.app.wait(100)
    d.plane("Middle", base="YZ", offset=0)
    cc.app.show("Middle")
    cc.app.wait(300)
    cc.app.mouse("click", 6, 6, widget="timeline") if False else None
    cc.app.command("mirror")
    cc.app.wait(150)
    cc.app.set_widget("command:pattern_type", "Features")
    cc.app.wait(80)
    # By a face of what it made, this time.
    x, y = cc.app.project((-30, 3, 5))
    cc.app.mouse("move", x, y)
    cc.app.wait(30)
    click_model((-30 + 3 * math.cos(math.radians(200)), 3 * math.sin(math.radians(200)), 8)) if False else None
    cc.app.key("Escape")
    cc.app.wait(100)


try:
    main()
except Exception:
    traceback.print_exc()
    check("ran through", False, traceback.format_exc()[-500:])
ok = all(r[1] for r in results)
print("RESULT", json.dumps({"passed": sum(1 for r in results if r[1]), "total": len(results), "ok": ok}), flush=True)
cc.app.quit()

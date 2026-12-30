# Inspect > Section Analysis, driven as a user would: run with
#   cleancad --no-recover --size 1400x900 --python tests/app/section_ui.py
# Prints RESULT {..., "ok": ...}; pictures go in CLEANCAD_SHOTS when it's set.
import json
import os
import time
import traceback
import runpy
from pathlib import Path

import cleancad as cc

capture_model_pixels = runpy.run_path(str(Path(__file__).with_name("view_pixels.py")))["capture_model_pixels"]

checks = {}
SHOTS = os.environ.get("CLEANCAD_SHOTS")


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def shot(name):
    if SHOTS:
        cc.app.wait(80)
        cc.app.screenshot(os.path.join(SHOTS, name), -1)


def pixel_changed(a, b):
    return a != b


def view_pixels(path):
    return capture_model_pixels(path)


def run():
    tmp = os.path.join(os.environ.get("TEMP", "/tmp"), "cc_section_view.png")
    # A 40 x 20 x 10 plate with a hole, and a second body beyond it.
    d = cc.Design("section")
    s = d.sketch("base", "XY")
    s.rect((-20, -10), (20, 10))
    s.circle((10, 0), d="6 mm")
    d.extrude("plate", s, "10 mm")
    s2 = d.sketch("other", "XY")
    s2.rect((30, -10), (40, 10))
    d.extrude("block", s2, "10 mm", op="new")
    d.errors
    cc.app.hide("sketches")
    cc.app.view("iso")
    cc.app.wait(80)
    whole = view_pixels(tmp)

    # ---- the document's side: kept, undone, saved
    sid = d.section("S1", "YZ", offset=5)
    d.errors
    check("listed", [x["name"] for x in d.sections] == ["S1"] and d.sections[0]["offset"] == 5, d.sections)
    check("not on the timeline", len(d.timeline()) == 4, d.timeline())
    check("the model isn't touched", len(d.bodies) == 2, len(d.bodies))
    cc.app.wait(80)
    cut = view_pixels(tmp)
    check("the view is cut", cut != whole)
    shot("section_doc.png")
    cc.app.hide("analysis:" + sid)
    cc.app.wait(50)
    check("its eye turns it off", view_pixels(tmp) == whole)
    cc.app.show("analysis:" + sid)
    cc.app.wait(50)
    check("and on", view_pixels(tmp) != whole)
    # Picks go to what's there: over the cut-away part, the block behind or nothing.
    d.edit_section(sid, offset=8)
    d.errors
    check("edit", d.sections[0]["offset"] == 8)
    d.undo()
    d.errors
    check("undo", d.sections[0]["offset"] == 5, d.sections)
    d.delete_section(sid)
    d.errors
    cc.app.wait(50)
    check("delete", d.sections == [] and view_pixels(tmp) == whole)
    d.undo()
    d.errors
    check("undo the delete", len(d.sections) == 1)
    path = os.path.join(os.environ.get("TEMP", "/tmp"), "cc_section.ccd")
    d.save(path)
    check("saved", [x["name"] for x in cc.open(path).sections] == ["S1"])
    cc.app.show(d)
    d.delete_section(sid)
    d.errors
    for bad in ["nothing", 5]:
        try:
            d._op("section.add", plane=bad)
            check("a bad plane is refused: %r" % (bad,), False)
        except Exception as e:
            check("a bad plane is refused: %r" % (bad,), True, str(e))
    try:
        d.section("round", d.faces("Body1").type("cylinder").first)
        check("a round face is refused", False)
    except Exception as e:
        check("a round face is refused", True, str(e))
    cc.app.wait(50)

    # ---- the dialog
    cc.app.command("section_analysis")
    cc.app.wait(30)
    check("opens", cc.app.visible_widget("section:panel"))
    # OK with nothing picked stays.
    cc.app.key("Return", widget="section:panel")
    cc.app.wait(30)
    check("OK needs a plane", cc.app.visible_widget("section:panel") and d.sections == [])
    # The plate's flat top, from a view square to it.
    cc.app.view("top")
    cc.app.wait(30)
    x, y = cc.app.project((-5, 0, 10))
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(40)
    check("a face picks; nothing's cut at its own level", cc.app.widget_text("section:distance").startswith("0"), cc.app.widget_text("section:distance"))
    cc.app.view("iso")
    cc.app.wait(60)
    arrow = cc.app.arrow("section:panel")
    check("the arrow shows", arrow is not None, arrow)
    # Dragging it in: towards the base of the arrow and past, the cut going down.
    (x0, y0), (x1, y1) = arrow
    gx, gy = (x0 + x1) / 2, (y0 + y1) / 2
    before = view_pixels(tmp)
    cc.app.mouse("press", gx, gy)
    cc.app.mouse("drag", gx + (x0 - x1) * 0.5, gy + (y0 - y1) * 0.5)
    cc.app.wait(20)
    cc.app.mouse("release", gx + (x0 - x1) * 0.5, gy + (y0 - y1) * 0.5)
    cc.app.wait(40)
    dist = cc.app.widget_text("section:distance")
    check("the arrow drags the distance", float(dist.split()[0]) < -0.1, dist)
    check("the cut follows", view_pixels(tmp) != before)
    # Typing: 5 mm down from the top.
    cc.app.set_widget("section:distance", "-5 mm")
    cc.app.wait(30)
    half = view_pixels(tmp)
    shot("section_dialog.png")
    # Flip keeps the other side.
    cc.app.set_widget("section:flip", True)
    cc.app.wait(30)
    check("flip", view_pixels(tmp) != half)
    cc.app.set_widget("section:flip", False)
    # Cancel: as it was.
    cc.app.key("Escape", widget="section:panel")
    cc.app.wait(50)
    check("Escape cancels", not cc.app.visible_widget("section:panel") and d.sections == [])
    check("the view as it was", view_pixels(tmp) != half)

    # Again, and OK: kept; the plane is a persistent reference, so it follows the model.
    cc.app.view("top")
    cc.app.wait(30)
    x, y = cc.app.project((-5, 0, 10))
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(20)
    check("selected first", len(cc.app.selection()) == 1 and cc.app.selection()[0]["kind"] == "face", cc.app.selection())
    cc.app.view("iso")
    cc.app.wait(60)
    cc.app.command("section_analysis")
    cc.app.wait(30)
    cc.app.set_widget("section:distance", "-5 mm")
    cc.app.wait(30)
    kept_view = view_pixels(tmp)
    cc.app.key("Return", widget="section:panel")
    d.errors
    cc.app.wait(60)
    check("the selected face was taken; OK keeps it", len(d.sections) == 1 and d.sections[0]["offset"] == -5, d.sections)
    check("the browser has it", cc.app.visible("analysis:" + d.sections[0]["id"]))
    check("the view stays cut", view_pixels(tmp) != whole)
    d.edit("plate", distance="20 mm")
    d.errors
    cc.app.wait(80)
    check("it follows the face up the edit", view_pixels(tmp) != kept_view)
    d.undo()
    d.errors
    cc.app.wait(50)

    # Selection works on what's left: nothing to pick above the cut.
    cc.app.view("top")
    cc.app.wait(40)
    x, y = cc.app.project((-5, 0, 5))
    p = cc.app.pick(x, y)
    check("the cap hides what's behind it from picks", p is None, p)
    cc.app.view("iso")
    cc.app.wait(40)
    side = cc.app.project((0, -10, 2))
    p = cc.app.pick(side[0], side[1])
    check("what's left still picks", p is not None and abs(p["point"][2] - 2) < 0.5, p)
    cc.app.view("top")
    cc.app.wait(40)

    # Editing it: the dialog brings back its values.
    sid = d.sections[0]["id"]
    cc.app.view("iso")
    cc.app.wait(40)

    # Speed: a body cut per drag step (well under a frame's worth of mesh on this part).
    t0 = time.time()
    n = 40
    for i in range(n):
        d.edit_section(sid, offset=-1 - i * 0.2)
    d.errors
    print("CHECK timing %.1f ms per edit" % ((time.time() - t0) * 1000 / n), flush=True)
    d.delete_section(sid)
    d.errors

    # Cut down the bore axis. A coincident second analysis must never expose
    # triangulation edges inside the cut face. Both eyes remain independent.
    first = d.section("Through bore", "XZ")
    d.errors
    cc.app.view("front")
    cc.app.wait(80)
    single = view_pixels(tmp)
    second = d.section("Same cut", "XZ")
    d.errors
    cc.app.wait(80)
    check("coincident cuts draw the bore once", len(d.sections) == 2 and view_pixels(tmp) == single)
    cc.app.hide("analysis:" + first)
    cc.app.wait(50)
    check("either section alone gives the same cut", view_pixels(tmp) == single)
    d.edit_section(second, offset=4)
    d.errors
    cc.app.wait(80)
    check("editing the other section still moves the cut", view_pixels(tmp) != single)


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

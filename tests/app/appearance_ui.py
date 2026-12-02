# Modify > Appearance, driven as a user would: run with
#   cleancad --no-recover --size 1400x900 --python tests/app/appearance_ui.py
# Prints RESULT {..., "ok": ...}; a picture goes in CLEANCAD_SHOTS when it's set.
import json
import os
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


def view_pixels(tmp):
    return capture_model_pixels(tmp)


def click(world):
    x, y = cc.app.project(world)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(20)


def swatch(name):
    cc.app.mouse("click", 5, 5, widget="appearance:swatch:" + name)
    cc.app.wait(40)


def run():
    tmp = os.path.join(os.environ.get("TEMP", "/tmp"), "cc_appearance_view.png")
    d = cc.Design("appearance")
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
    cc.app.wait(60)
    before = view_pixels(tmp)

    # The API.
    d.appearance("Body2", "#c9a44c", name="Brass")
    d.errors
    b = {x["name"]: x for x in d.bodies}
    check("a body's colour", b["Body2"]["color"] == "#c9a44c" and b["Body2"]["appearance"] == "Brass" and b["Body1"]["color"] is None, b["Body2"])
    check("it shows", view_pixels(tmp) != before)
    d.undo()
    d.errors
    check("undo", d.bodies[1]["color"] is None and view_pixels(tmp) == before)
    for bad in ["red", "#12345", "#12345g"]:
        try:
            d.appearance("Body2", bad)
            check("a bad colour is refused: " + bad, False)
        except Exception as e:
            check("a bad colour is refused: " + bad, True, str(e))
    # A face: it follows the face through an upstream edit.
    top = d.faces("Body1").normal("+Z").max("Z").first
    d.appearance(top, "#a3262a", name="Anodized Red")
    d.errors
    one_face = view_pixels(tmp)
    check("a face's colour shows", one_face != before)
    d.edit("plate", distance="20 mm")
    d.errors
    cc.app.wait(60)
    top2 = d.faces("Body1").normal("+Z").max("Z").first
    check("it's still on the top after an edit", d.resolve(d._definition()["faceAppearance"][0]["face"])["topo"] == [top2["topo"]], d._definition()["faceAppearance"][0])
    d.undo()
    d.errors
    cc.app.wait(40)
    # Saved with the design.
    path = os.path.join(os.environ.get("TEMP", "/tmp"), "cc_appearance.ccd")
    d.appearance("Body2", "#c9a44c", name="Brass")
    d.save(path)
    d3 = cc.open(path)
    check("saved", d3.bodies[1]["color"] == "#c9a44c" and len(d3._definition()["faceAppearance"]) == 1, d3.bodies[1])
    cc.app.show(d)
    d.errors
    d.appearance("Body2", None)
    d.appearance(top, None)
    d.errors
    check("None takes it back", d.bodies[1]["color"] is None and "faceAppearance" not in d._definition(), d.bodies[1])
    check("the colour goes from the view", view_pixels(tmp) != one_face)

    # The dialog: the A key. A colour first, then clicks paint.
    cc.app.key("A")
    cc.app.wait(30)
    check("A opens it", cc.app.visible_widget("appearance:panel"))
    check("it says what to do", "colour" in cc.app.widget_text("appearance:status").lower(), cc.app.widget_text("appearance:status"))
    swatch("brass")
    check("a colour with nothing picked paints nothing", all(x["color"] is None for x in d.bodies))
    n = len(d.timeline())
    click((35, 0, 10))
    d.errors
    check("then a click paints the body at once", d.bodies[1]["color"] == "#c9a44c" and d.bodies[1]["appearance"] == "Brass", d.bodies[1])
    check("and says so", "Brass" in cc.app.widget_text("appearance:status"), cc.app.widget_text("appearance:status"))
    check("no feature", len(d.timeline()) == n)
    # The colour shows while the panel's open: the body's outlined, not covered.
    cc.app.mouse("move", 3, 3)
    cc.app.wait(60)
    shot = os.path.join(os.environ.get("TEMP", "/tmp"), "cc_appearance_open.png")
    cc.app.screenshot(shot)
    w, h = cc.app.view_size()
    x, y = cc.app.project((35, 0, 10))
    r, g, bl = cc.app.image_pixel(shot, x / w, y / h)
    check("the brass shows while it's open", r > bl + 30 and r > 120, (r, g, bl))
    sel = cc.app.selection()
    check("what's painted is outlined (its edges), not covered", sel and all(s["kind"] == "edge" for s in sel), sel[:3])
    swatch("copper")
    d.errors
    check("another colour repaints what was just painted", d.bodies[1]["appearance"] == "Copper", d.bodies[1])
    d.undo()
    d.errors
    check("one undo a colour", d.bodies[1]["appearance"] == "Brass", d.bodies[1])
    # Faces: the other way round, picked first, then a colour.
    cc.app.mouse("click", 5, 5, widget="appearance:target:faces")
    cc.app.wait(20)
    check("Faces: nothing painted carried over", cc.app.selection() == [])
    cc.app.key("Escape", widget="appearance:panel")
    cc.app.wait(40)
    cc.app.key("A")
    cc.app.wait(30)
    cc.app.mouse("click", 5, 5, widget="appearance:target:faces")
    click((-5, 0, 10))
    check("with no colour yet a click picks a face", cc.app.selection() and all(s["kind"] == "edge" for s in cc.app.selection()), cc.app.selection())
    check("nothing painted yet", len(d._definition().get("faceAppearance", [])) == 0)
    swatch("anodized_blue")
    d.errors
    check("then a colour paints it", len(d._definition().get("faceAppearance", [])) == 1)
    swatch("abs_red")
    d.errors
    faces = d._definition()["faceAppearance"]
    check("another on the same face: in its place", len(faces) == 1 and faces[0]["name"] == "ABS Red", faces)
    click((0, -10, 5))
    d.errors
    check("another face clicked: painted the same", len(d._definition()["faceAppearance"]) == 2, d._definition()["faceAppearance"])
    # A colour typed.
    cc.app.set_widget("appearance:hex", "#123456")
    cc.app.key("Return", widget="appearance:hex")
    cc.app.wait(30)
    d.errors
    check("a colour typed paints what was just painted", d._definition()["faceAppearance"][-1]["color"] == "#123456", d._definition()["faceAppearance"])
    cc.app.set_widget("appearance:hex", "nope")
    cc.app.key("Return", widget="appearance:hex")
    cc.app.wait(30)
    check("a bad one changes nothing, and says so", d._definition()["faceAppearance"][-1]["color"] == "#123456" and "#rrggbb" in cc.app.widget_text("appearance:status"))
    swatch("abs_green")
    d.errors
    if SHOTS:
        cc.app.wait(60)
        cc.app.screenshot(os.path.join(SHOTS, "appearance.png"), -1)
    swatch("none")
    d.errors
    cc.app.wait(30)
    check("No Appearance takes it off", len(d._definition().get("faceAppearance", [])) == 1, d._definition().get("faceAppearance"))
    cc.app.key("Escape", widget="appearance:panel")
    cc.app.wait(50)
    check("Esc closes", not cc.app.visible_widget("appearance:panel"))
    check("and keeps what was painted", d.bodies[1]["appearance"] == "Brass" and len(d._definition().get("faceAppearance", [])) == 1)
    # What was selected before is taken.
    click((-5, 0, 10))
    check("the view selects faces again", cc.app.selection()[0]["kind"] == "face", cc.app.selection())
    cc.app.key("A")
    cc.app.wait(30)
    swatch("steel")
    d.errors
    check("the selected face is taken", any(f["name"] == "Steel" for f in d._definition().get("faceAppearance", [])), d._definition().get("faceAppearance"))
    cc.app.mouse("click", 5, 5, widget="appearance:close")
    cc.app.wait(30)
    # A section's cut keeps the colours (their faces by number).
    sid = d.section("S", "XZ")
    d.errors
    cc.app.wait(60)
    check("a section over it doesn't upset it", not d.errors)
    d.delete_section(sid)
    d.errors


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

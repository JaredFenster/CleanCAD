# V hides the body under the cursor (Fusion's), as its browser eye does; Shift+V (Show All Bodies), the browser header's eye
# button and the Bodies row's menu bring them all back. Visibility is the view's, as the eye's: no undo step in the design.
#   QT_QPA_PLATFORM=offscreen cleancad --no-recover --size 1400x900 --python tests/app/hide_v_ui.py
# Prints RESULT {..., "ok": ...}.
import json
import traceback

import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def hover(world):
    x, y = cc.app.project(world)
    cc.app.mouse("move", x, y)
    cc.app.wait(20)
    return cc.app.hover()["model"]


def run():
    d = cc.Design("hide_v")
    s = d.sketch("a", "XY")
    s.rect((-30, -10), (-10, 10))
    d.extrude("one", s, "10 mm")
    s2 = d.sketch("b", "XY")
    s2.rect((10, -10), (30, 10))
    d.extrude("two", s2, "10 mm", op="new")
    s3 = d.sketch("c", "XY")
    s3.rect((50, -10), (70, 10))
    d.extrude("three", s3, "10 mm", op="new")
    d.errors
    cc.app.hide("sketches")
    cc.app.view("iso")
    cc.app.wait(80)
    names = [b["name"] for b in d.bodies]
    check("three bodies", names == ["Body1", "Body2", "Body3"], names)
    ids = {b["name"]: b["id"] for b in d.bodies}   # (the view's objects go by id)
    specs = {s["id"]: s for s in cc.app.command_specs()}
    check("the commands, with their keys", "V" in specs.get("toggle_visibility", {}).get("shortcuts", []) and
          "Shift+V" in specs.get("show_all_bodies", {}).get("shortcuts", []),
          (specs.get("toggle_visibility"), specs.get("show_all_bodies")))
    depth = d._doc.undo_depth

    h = hover((20, 0, 10))
    check("the mouse over Body2 hovers it", h and h["body"] == ids["Body2"], h)
    cc.app.triggered()
    cc.app.key("V")
    cc.app.wait(40)
    check("V runs Toggle Visibility", "toggle_visibility" in cc.app.triggered())
    check("V hides the hovered body", not cc.app.visible("Body2") and cc.app.visible("Body1") and cc.app.visible("Body3"),
          [cc.app.visible(n) for n in names])
    check("as its eye does: the browser's eye shows it hidden", not cc.app.visible("Body2"))
    check("it says so", "Body2" in cc.app.widget_text("prompt:text"), cc.app.widget_text("prompt:text"))
    check("no undo step in the design (the eye's way)", d._doc.undo_depth == depth, (d._doc.undo_depth, depth))
    h = hover((20, 0, 10))
    check("what's hidden can't be hovered", not h or h["body"] != ids["Body2"], h)
    check("the browser's Show All Bodies button shows", cc.app.visible_widget("browser:show_all_bodies"))

    # Another, hovered on a face of it: the body goes.
    hover((60, -10, 5))
    cc.app.key("V")
    cc.app.wait(40)
    check("V on another", not cc.app.visible("Body3") and cc.app.visible("Body1"))
    # Nothing under the cursor, nothing selected: nothing hidden, said.
    cc.app.mouse("move", 30, 30)
    cc.app.select([])
    cc.app.key("V")
    cc.app.wait(30)
    check("V over nothing hides nothing", cc.app.visible("Body1"))
    # The selected body, with nothing hovered.
    cc.app.select([{"body": ids["Body1"], "kind": "body", "index": -1}])
    cc.app.mouse("move", 30, 30)
    cc.app.key("V")
    cc.app.wait(30)
    check("V with nothing hovered hides what's selected", not cc.app.visible("Body1"), cc.app.selection())

    # Shift+V: all back.
    cc.app.triggered()
    cc.app.key("Shift+V")
    cc.app.wait(40)
    check("Shift+V runs Show All Bodies", "show_all_bodies" in cc.app.triggered())
    check("Shift+V shows every body again", all(cc.app.visible(n) for n in names), [cc.app.visible(n) for n in names])
    check("the button goes", not cc.app.visible_widget("browser:show_all_bodies"))
    check("sketches stay as they were (hidden)", not cc.app.visible("a"))

    # The browser's button.
    hover((20, 0, 10))
    cc.app.key("V")
    cc.app.wait(30)
    hover((-20, 0, 10))
    cc.app.key("V")
    cc.app.wait(30)
    check("two hidden", not cc.app.visible("Body1") and not cc.app.visible("Body2"))
    cc.app.triggered()
    cc.app.mouse("click", 5, 5, widget="browser:show_all_bodies")
    cc.app.wait(60)
    check("the header's eye button brings them all back", all(cc.app.visible(n) for n in names), [cc.app.visible(n) for n in names])
    check("as the command", "show_all_bodies" in cc.app.triggered())
    # The Bodies row's right-click menu.
    cc.app.hide("Body3")
    offered = cc.app.context_menu("browser:tree", row="bodies", entry="Show All Bodies")
    cc.app.wait(60)
    check("the Bodies folder's menu has Show All Bodies", any(i["text"] == "Show All Bodies" for i in offered) and cc.app.visible("Body3"), offered)
    # A body hidden by its eye comes back too, and the design's undo is untouched throughout.
    cc.app.hide("Body1")
    cc.app.key("Shift+V")
    cc.app.wait(30)
    check("one hidden by its eye comes back too", cc.app.visible("Body1"))
    check("still no undo step", d._doc.undo_depth == depth)
    d.undo()
    check("undo is the design's, not the eye's: the last feature goes", len(d.bodies) == 2, len(d.bodies))
    d.redo()


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

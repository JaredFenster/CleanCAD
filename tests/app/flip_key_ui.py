"""F flips in every dialog that has a flip: the extrude's Flip Direction (its value box only shown selected, not typed in yet),
the Mate's alignment (the focus in the view), a sketch Offset's Flip; typed into the value box it's an F there; with no dialog
open it's Fillet's, as before. cleancad --no-recover --size 1400x900 --python <this>
"""
import traceback

import cleancad as cc

checks = []
failed = []


def check(name, ok, detail=""):
    checks.append(name)
    print("CHECK", name, "ok" if ok else "FAILED", ascii(detail) if not ok else "", flush=True)
    if not ok:
        failed.append({"check": name, "detail": str(detail)[:400]})


def click(p):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(250)


def status():
    return cc.app.widget_text("prompt:text")


try:
    d = cc.Design("FlipKey")
    s = d.sketch("b", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("blk", s, 10)
    cc.app.view("home"); cc.app.fit(); cc.app.wait(300)

    # 1. Extrude on the block's top: F (the value box focused, its value only selected) flips; OK keeps it flipped.
    cc.app.command("extrude"); cc.app.wait(200)
    click((20, 15, 10))
    cc.app.set_widget("command:value_box", "4"); cc.app.wait(200)
    cc.app.triggered()
    cc.app.key("F"); cc.app.wait(300)
    check("extrude: F flips", "Flip Direction: on" in status(), status())
    check("extrude: F isn't Fillet then", "fillet" not in cc.app.triggered() and cc.app.ui_state()["feature"], cc.app.ui_state())
    check("extrude: the value box keeps its value", cc.app.widget_text("command:value_box") == "4", cc.app.widget_text("command:value_box"))
    cc.app.key("Return"); cc.app.wait(800)
    f = [t for t in d.timeline() if t[1] == "extrude"]
    check("extrude: committed", len(f) == 2, d.timeline())
    if len(f) == 2:
        data = d._feature(f[1][0])["data"]
        check("extrude: flipped in its data", data.get("flip") is True, data)
        check("extrude: cut into the block (flipped)", abs(d.bodies[0]["volume"] - 40 * 30 * 6) < 1, d.bodies[0]["volume"])

    # 2. F twice: back as it was.
    cc.app.command("extrude"); cc.app.wait(200)
    click((20, 15, 6))
    cc.app.key("F"); cc.app.wait(150)
    cc.app.key("F"); cc.app.wait(300)
    check("extrude: F again turns it back", "Flip Direction: off" in status(), status())
    cc.app.key("Escape"); cc.app.wait(300)

    # 3. Typed into, the value box takes the F as a letter (an expression may name a parameter).
    cc.app.command("extrude"); cc.app.wait(200)
    click((20, 15, 6))
    cc.app.type("2"); cc.app.wait(100)
    before = status()
    cc.app.key("F"); cc.app.wait(200)
    check("typing: F goes into the value box", cc.app.widget_text("command:value_box") == "2f", cc.app.widget_text("command:value_box"))
    check("typing: nothing flipped", "Flip Direction" not in status() or status() == before, status())
    cc.app.key("Escape"); cc.app.wait(300)
    check("typing: the dialog closed on Escape", not cc.app.ui_state()["feature"], cc.app.ui_state())

    # 4. No dialog open: F is Fillet's, as before.
    cc.app.triggered()
    cc.app.key("F"); cc.app.wait(300)
    check("no dialog: F runs Fillet", "fillet" in cc.app.triggered(), "")
    for _ in range(3):
        if not cc.app.ui_state()["feature"]:
            break
        cc.app.key("Escape"); cc.app.wait(150)

    # 5. A sketch's Offset dialog: F flips its Flip, and stays in the sketch.
    cc.app.edit_sketch(s); cc.app.wait(300)
    cc.app.sketch_tool("offset"); cc.app.wait(300)
    cc.app.triggered()
    cc.app.key("F"); cc.app.wait(300)
    check("sketch offset: F flips", "Flip: on" in status(), status())
    check("sketch offset: still in the sketch, no Fillet", cc.app.ui_state()["sketch"] and "fillet" not in cc.app.triggered(), cc.app.ui_state())
    cc.app.key("Escape"); cc.app.wait(200)
    cc.app.finish_sketch(); cc.app.wait(300)

    # 6. The Mate dialog: F turns its alignment (the focus in the view).
    a = cc.Design("FlipMate")
    k = a.sketch("plate", "XY")
    k.rect_center((0, 0), 60, 40)
    a.extrude("Plate", k, 5, op="component")
    plate = a.occurrences[0]["path"]
    a.ground(plate, True)
    p = a.sketch("pin", "XY")
    p.circle((0, 0), d="8 mm")
    a.extrude("Pin", p, 20, op="component")
    pin = [o["path"] for o in a.occurrences if o["path"] != plate][0]
    a.move_occurrence(pin, x=-15, y=35, z=12)
    cc.app.view("iso"); cc.app.fit(); cc.app.wait(300)
    cc.app.command("mate"); cc.app.wait(300)
    w = a.world(pin)
    click((w[3] + 1.5, w[7] + 1.5, w[11] + 20))
    click((-20, -10, 5))
    cc.app.wait(400)
    was = cc.app.widget_text("command:mate_alignment")
    cc.app.triggered()
    cc.app.key("F"); cc.app.wait(400)
    now = cc.app.widget_text("command:mate_alignment")
    check("mate: F turns the alignment", was != now and now in ("Aligned", "Anti-Aligned"), (was, now))
    check("mate: said so", "Mate Alignment" in status(), status())
    check("mate: F isn't Fillet there", "fillet" not in cc.app.triggered() and cc.app.ui_state()["feature"], cc.app.ui_state())
    cc.app.key("F"); cc.app.wait(400)
    check("mate: F again, back", cc.app.widget_text("command:mate_alignment") == was, cc.app.widget_text("command:mate_alignment"))
    cc.app.key("Escape"); cc.app.wait(300)
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
    traceback.print_exc()
print("RESULT", {"checks": len(checks), "failed": failed, "ok": not failed})
cc.app.quit()

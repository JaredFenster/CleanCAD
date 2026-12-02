"""Fusion's selection readout, bottom right: one face, its area; two parallel faces, the distance between their planes;
an edge, its length; nothing selected, nothing shown; off while a command's open.

    cleancad --no-recover --size 1400x900 --python tests/app/quick_measure_ui.py

Prints RESULT {..., "ok": true|false}."""
import json

import cleancad as cc

checks = {}


def click(p, mods=""):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y, modifiers=mods)
    cc.app.wait(150)


def readout():
    return cc.app.widget_text("measure:quick") if cc.app.visible_widget("measure:quick") else ""


try:
    d = cc.Design("quick")
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), 40, 30)
    d.extrude("Plate", s, 10)
    b = d.sketch("b", d.faces().normal("+Z").max("Z").first)
    b.rect_center((8, 0), 12, 12)
    d.extrude("Boss", b, 10, op="join")
    cc.app.view("iso")
    cc.app.fit()
    cc.app.wait(300)
    checks["nothing selected: nothing shown"] = readout() == ""
    click((-14, -8, 10))   # the plate's top
    text = readout()
    print("one face:", text, flush=True)
    checks["a face: its area"] = "Area" in text and "1056.000" in text   # 40 x 30 - 12 x 12
    click((8, 0, 20), "ctrl")   # the boss's top, added
    text = readout()
    print("two faces:", text, flush=True)
    checks["two parallel faces: the distance between their planes"] = "between the planes" in text and "10.000 mm" in text
    cc.app.command("fillet")
    cc.app.wait(200)
    checks["off while a dialog's open"] = readout() == ""
    cc.app.key("Escape")
    cc.app.wait(200)
    cc.app.select([])
    cc.app.mouse("click", 30, 30)   # empty space: the selection ends
    cc.app.wait(150)
    checks["cleared: gone"] = readout() == ""
    # A script's selection, of a query's Elements (as they come, 'topo' and no 'index'), shows the same.
    cc.app.select([d.faces().normal("+Z").min("Z").first])
    cc.app.wait(150)
    text = readout()
    print("scripted face:", text, flush=True)
    checks["cc.app.select(Element): picked and read out"] = cc.app.selection()[0].get("topo") is not None and "Area" in text
    cc.app.select([])
    cc.app.wait(100)
    checks["cc.app.select([]): gone"] = readout() == ""
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT", json.dumps({"checks": checks, "ok": all(checks.values())}))
cc.app.quit()

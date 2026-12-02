"""Insert Standard Part, as clicked: the families and their sizes, the cut of its hole, one undo step, edited again.

cleancad --no-recover --size 1400x900 --python tests/app/standard_parts_ui.py
"""
import json
import math
import traceback

import cleancad as cc

checks = []


def check(name, ok, info=""):
    checks.append((name, bool(ok), info))
    print(("ok   " if ok else "FAILED ") + name + ("  " + str(info) if info and not ok else ""), flush=True)


def until(fn, ms=6000):
    for _ in range(ms // 50):
        try:
            if fn():
                return True
        except Exception:
            pass
        cc.app.wait(50)
    return fn()


def cell_x(design, name):
    cells = json.loads(cc.app.widget_text("timeline"))["cells"]
    for c in cells:
        if c["name"] == name:
            return c["x"], c["y"]
    raise KeyError(name)


def scenario():
    d = cc.Design("fasteners")
    # A plate whose top is the XY plane: what a part on XY cuts into.
    d.box("Plate", 40, 40, 10, plane=d.plane("under", base="XY", offset=-10))
    pid = d.bodies[0]["id"]
    full = d.measure(pid)["volume"]
    cc.app.wait(300)

    # ---- Every family offers its own sizes.
    cc.app.command("insert_standard_part")
    cc.app.wait(200)
    check("the dialog", cc.app.visible_widget("command:family"))
    sizes = cc.Design.standard_part_sizes()
    cat = cc.Design.standard_part_catalog()
    for fam, label in (("Flanged Bearing", "bearing_number"), ("Shoulder Screw", "shoulder_diameter"), ("Clinch Nut (S / CLS)", "size")):
        cc.app.set_widget("command:family", fam)
        cc.app.wait(150)
        check(fam + ": its size list shown", cc.app.visible_widget("command:" + label))
    cc.app.set_widget("command:family", "Clinch Nut (S / CLS)")
    cc.app.wait(150)
    check("a clinch nut asks the sheet", cc.app.visible_widget("command:sheet_thickness"))
    check("and no length", not cc.app.visible_widget("command:length"))
    cc.app.set_widget("command:family", "Ball Bearing")
    cc.app.wait(150)
    check("a bearing can be shielded", cc.app.visible_widget("command:shielded_zz"))
    check("the cut's fields wait for the check", not cc.app.visible_widget("command:fit"))

    # A button head can be counterbored, as a socket head.
    cc.app.set_widget("command:family", "Button Head Screw")
    cc.app.wait(150)
    cc.app.set_widget("command:cut_its_hole", True)
    cc.app.wait(150)
    check("a button head's counterbore", cc.app.visible_widget("command:counterbore"))
    cc.app.set_widget("command:cut_its_hole", False)
    cc.app.wait(150)

    # ---- A flat head screw cutting its countersunk hole.
    cc.app.set_widget("command:family", "Flat Head Screw")
    cc.app.wait(150)
    cc.app.set_widget("command:size", "M3")
    cc.app.set_widget("command:length", "8 mm")
    cc.app.set_widget("command:cut_its_hole", True)
    cc.app.wait(150)
    check("the cut's fields shown", cc.app.visible_widget("command:fit") and cc.app.visible_widget("command:into_bodies"))
    check("no counterbore for a flat head", not cc.app.visible_widget("command:counterbore"))
    n = len(d.timeline())
    cc.app.key("Return")
    check("a screw and its hole", until(lambda: len(d.timeline()) == n + 2), d.timeline())
    R, r = 6.72 / 2, 3.4 / 2
    h = R - r
    want = math.pi * h / 3 * (R * R + R * r + r * r) + math.pi * r * r * (8 - h)
    check("the countersunk hole cut", until(lambda: abs(full - d.measure(pid)["volume"] - want) < 1e-3 * want),
          (full - d.measure(pid)["volume"], want, d.errors))
    check("no errors", not d.errors, d.errors)
    names = [t[0] for t in d.timeline()]
    part = names[-2]
    check("the hole named for the part", names[-1] == part + " Hole", names)
    check("90 degree cone in the plate", len(d.faces(pid).type("cone")) == 1)

    # ---- One undo step takes both.
    cc.app.key("Ctrl+Z")
    check("undone together", until(lambda: len(d.timeline()) == n and abs(d.measure(pid)["volume"] - full) < 1e-6), d.timeline())
    cc.app.key("Ctrl+Y")
    check("redone together", until(lambda: len(d.timeline()) == n + 2), d.timeline())
    cc.app.wait(300)

    # ---- Edited from the timeline: a bigger size, the hole follows; the cut taken off.
    x, y = cell_x(d, part)
    cc.app.mouse("double", x, y, widget="timeline")
    cc.app.wait(300)
    check("edit opens with the cut on", cc.app.visible_widget("command:fit"))
    cc.app.set_widget("command:size", "M4")
    cc.app.wait(150)
    cc.app.key("Return")
    R4, r4 = 8.96 / 2, 4.5 / 2
    h4 = R4 - r4
    want4 = math.pi * h4 / 3 * (R4 * R4 + R4 * r4 + r4 * r4) + math.pi * r4 * r4 * (8 - h4)
    check("the hole follows the size", until(lambda: abs(full - d.measure(pid)["volume"] - want4) < 1e-3 * want4),
          (full - d.measure(pid)["volume"], want4, d.errors))
    cc.app.wait(300)
    x, y = cell_x(d, part)
    cc.app.mouse("double", x, y, widget="timeline")
    cc.app.wait(300)
    cc.app.set_widget("command:cut_its_hole", False)
    cc.app.wait(150)
    cc.app.key("Return")
    check("cut taken off: the hole's gone", until(lambda: len(d.timeline()) == n + 1 and abs(d.measure(pid)["volume"] - full) < 1e-6),
          d.timeline())

    # ---- A shielded bearing sunk in its seat, into the plate picked.
    cc.app.wait(300)
    cc.app.command("insert_standard_part")
    cc.app.wait(200)
    cc.app.set_widget("command:family", "Ball Bearing")
    cc.app.wait(150)
    cc.app.set_widget("command:bearing_number", "684")
    cc.app.set_widget("command:shielded_zz", True)
    cc.app.set_widget("command:cut_its_hole", True)
    cc.app.wait(150)
    cc.app.key("Return")
    seat = math.pi / 4 * 9 * 9 * 4
    check("684ZZ seat: 9 x 4", until(lambda: abs(full - d.measure(pid)["volume"] - seat) < 1e-3 * seat),
          (full - d.measure(pid)["volume"], seat, d.errors))
    f = [x for x in d._definition()["features"] if x["type"] == "standard_part"][-1]
    check("its size has the shield", f["data"]["size"] == "684ZZ", f["data"])
    check("no errors at the end", not d.errors, d.errors)


try:
    scenario()
except Exception:
    traceback.print_exc()
    checks.append(("scenario ran", False, "exception"))
bad = [c for c in checks if not c[1]]
print("RESULT " + json.dumps({"ok": not bad, "passed": len(checks) - len(bad), "failed": [c[0] for c in bad]}), flush=True)
cc.app.quit()

"""A flange over part of an edge, and a bend's line at the bend's centre, as clicked.

cleancad --no-recover --size 1400x900 --python tests/app/sheet_extent_ui.py
"""
import json
import math
import os
import traceback

import cleancad as cc

checks = []


def check(name, ok, info=""):
    checks.append((name, bool(ok), info))
    print(("ok   " if ok else "FAILED ") + name + ("  " + str(info) if info and not ok else ""), flush=True)


def until(fn, ms=4000):
    for _ in range(ms // 50):
        if fn():
            return True
        cc.app.wait(50)
    return fn()


def click(p):
    cc.app.mouse("move", p[0], p[1])
    cc.app.wait(50)
    cc.app.mouse("click", p[0], p[1])
    cc.app.wait(100)


def wall_y(d):
    return d.faces("Body1").normal("+X").max("X").first.c[1]


def scenario():
    shots = os.environ.get("CLEANCAD_SHOTS", "")
    T, R = 2.0, 1.0
    d = cc.Design("extent")
    d.sheet_rule("R", thickness=T, bend_radius=R)
    s = d.sketch("sk", "XY")
    s.rect((0, 0), (80, 65))
    d.flange("Base", s)
    cc.app.view("home")
    cc.app.wait(200)

    # ---- Flange: the extent's fields come and go with it.
    cc.app.command("flange")
    cc.app.wait(100)
    check("Extent is offered", cc.app.visible_widget("command:extent"))
    check("full edge: no width", not cc.app.visible_widget("command:width") and not cc.app.visible_widget("command:offset_1"))
    click(cc.app.project((80, 32.5, T)))
    cc.app.set_widget("command:height", "28 mm")
    cc.app.set_widget("command:extent", "Symmetric")
    cc.app.wait(100)
    check("symmetric: a width", cc.app.visible_widget("command:width") and not cc.app.visible_widget("command:offset_1"))
    cc.app.set_widget("command:width", "36 mm")
    cc.app.wait(300)
    if shots:
        cc.app.mouse("move", 3, 3)
        cc.app.wait(300)
        cc.app.screenshot(os.path.join(shots, "sheet_extent_dialog.png"))
        cc.app.grab_widget("command:scroll", os.path.join(shots, "sheet_extent_panel.png"))
    cc.app.key("Return")
    plate = 80 * 65 * T
    full = math.pi / 4 * ((R + T) ** 2 - R ** 2) * 65 + 28 * T * 65
    check("a 36 mm wall centred on the 65 mm edge",
          until(lambda: len(d.timeline()) == 4 and abs(d.bodies[0]["volume"] - plate - full * 36 / 65) < 1),
          (d.bodies[0]["volume"] - plate, full * 36 / 65, d.errors))
    check("centred", abs(wall_y(d) - 32.5) < 1e-6, wall_y(d))
    data = d._feature(d.timeline()[-1][0])["data"]
    # (Its dimensions are model parameters, d<n>, as every feature's.)
    check("its data", data.get("extent") == "symmetric" and abs(d.params.get(data.get("width"), 0) - 36) < 1e-9 and "offset1" not in data, data)
    if shots:
        cc.app.mouse("move", 3, 3)
        cc.app.wait(100)
        cc.app.screenshot(os.path.join(shots, "sheet_extent.png"))

    # Edited from the timeline: its extent and width come back; Two Offsets from there.
    n = len(d.timeline())
    cc.app.mouse("double", 20 + 30 * (n - 1), 18, widget="timeline")
    cc.app.wait(300)
    check("edit shows its extent", cc.app.widget_text("command:extent") == "Symmetric", cc.app.widget_text("command:extent"))
    check("edit shows its width", cc.app.widget_text("command:width").startswith("36"), cc.app.widget_text("command:width"))
    cc.app.set_widget("command:extent", "Two Offsets")
    cc.app.wait(100)
    check("offsets: two of them and the other end",
          cc.app.visible_widget("command:offset_1") and cc.app.visible_widget("command:offset_2") and cc.app.visible_widget("command:from_the_other_end")
          and not cc.app.visible_widget("command:width"))
    cc.app.set_widget("command:offset_1", "5 mm")
    cc.app.set_widget("command:offset_2", "24 mm")
    cc.app.wait(300)
    if shots:
        cc.app.grab_widget("command:scroll", os.path.join(shots, "sheet_extent_offsets_panel.png"))
    cc.app.key("Return")
    check("two offsets", until(lambda: abs(wall_y(d) - 32.5) > 5 and not d.errors), (wall_y(d), d.errors))
    check("36 mm left between them", abs(d.bodies[0]["volume"] - plate - full * 36 / 65) < 1, d.bodies[0]["volume"] - plate)

    # ---- Bend at its centre line.
    e = cc.Design("bend")
    e.sheet_rule("R", thickness=2, bend_radius=2)
    t = e.sketch("sk", "XY")
    t.rect((0, 0), (80, 50))
    e.flange("Base", t)
    top = e.faces("Body1").normal("+Z").max("Z").first
    q = e.sketch("line", top)
    q.line((60, -5), (60, 55))
    cc.app.view("home")
    cc.app.wait(200)
    cc.app.command("bend")
    cc.app.wait(100)
    check("Bend Position is offered", cc.app.visible_widget("command:bend_position"))
    click(cc.app.project((20, 25, 2)))
    click(cc.app.project((60, 25, 2)))
    cc.app.set_widget("command:bend_position", "Bend Center")
    cc.app.wait(300)
    cc.app.key("Return")
    allow = math.pi / 2 * (2 + 0.44 * 2)
    check("bent about the line's middle", until(lambda: e.bodies[0]["bbox"][1][2] > 10 and abs(e.bodies[0]["bbox"][1][0] - (60 - allow / 2 + 4)) < 0.02),
          (e.bodies[0]["bbox"], e.errors))
    bend = [x[0] for x in e.timeline() if x[1] == "sheet_bend"][0]
    check("its data", e._feature(bend)["data"].get("at") == "center", e._feature(bend)["data"])
    if shots:
        cc.app.mouse("move", 3, 3)
        cc.app.wait(100)
        cc.app.screenshot(os.path.join(shots, "sheet_bend_center.png"))


try:
    scenario()
except Exception:
    traceback.print_exc()
    checks.append(("scenario ran", False, "exception"))
bad = [c for c in checks if not c[1]]
print("RESULT " + json.dumps({"ok": not bad, "passed": len(checks) - len(bad), "failed": [c[0] for c in bad]}), flush=True)
cc.app.quit()

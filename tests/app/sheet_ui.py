"""The Sheet Metal tab, as clicked.

cleancad --no-recover --size 1400x900 --python tests/app/sheet_ui.py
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


def scenario():
    shots = os.environ.get("CLEANCAD_SHOTS", "")
    d = cc.Design("sheet")
    # ---- A rule.
    cc.app.command("sheet_metal_rules")
    cc.app.wait(100)
    cc.app.set_widget("command:thickness", "2 mm")
    cc.app.set_widget("command:bend_radius", "3 mm")
    cc.app.wait(100)
    cc.app.key("Return")
    check("the rule is a feature", until(lambda: any(t[1] == "sheet_rule" for t in d.timeline())), d.timeline())

    # ---- A plate from a clicked profile.
    s = d.sketch("sk", "XY")
    s.rect((0, 0), (80, 50))
    cc.app.view("top")
    cc.app.wait(200)
    cc.app.command("flange")
    cc.app.wait(100)
    click(cc.app.project((40, 25, 0)))
    cc.app.key("Return")
    check("a plate from a profile", until(lambda: d.bodies and abs(d.bodies[0]["volume"] - 8000) < 1), (d.bodies, d.errors))

    # ---- A wall on a clicked edge.
    cc.app.view("home")
    cc.app.wait(200)
    cc.app.command("flange")
    cc.app.wait(100)
    click(cc.app.project((80, 25, 2)))
    cc.app.wait(100)
    cc.app.set_widget("command:height", "30 mm")
    cc.app.wait(300)
    cc.app.key("Return")
    check("a wall on an edge", until(lambda: d.bodies and d.bodies[0]["bbox"][1][2] > 30), (d.bodies[0]["bbox"], d.errors))
    check("no errors", not d.errors, d.errors)
    if shots:
        cc.app.mouse("move", 3, 3)
        cc.app.wait(100)
        cc.app.screenshot(os.path.join(shots, "sheet_flange.png"))

    # Its dialog comes back on a double-click, with the height.
    n = len(d.timeline())
    cc.app.mouse("double", 20 + 30 * (n - 1), 18, widget="timeline")
    cc.app.wait(200)
    check("edit shows its height", cc.app.widget_text("command:height").startswith("30"), cc.app.widget_text("command:height"))
    cc.app.set_widget("command:height", "20 mm")
    cc.app.wait(300)
    cc.app.key("Return")
    check("the edit takes", until(lambda: abs(d.bodies[0]["bbox"][1][2] - 25) < 0.1), d.bodies[0]["bbox"])
    cc.app.wait(200)

    # ---- Unfold: the largest flat face stays by default.
    cc.app.command("unfold")
    cc.app.wait(100)
    cc.app.key("Return")
    k = 0.44
    allow = math.pi / 2 * (3 + k * 2)
    check("unfold", until(lambda: abs(d.bodies[0]["bbox"][1][2] - d.bodies[0]["bbox"][0][2] - 2) < 0.01), (d.bodies[0]["bbox"], d.errors))
    b = d.bodies[0]["bbox"]
    check("the flat length", abs(b[1][0] - b[0][0] - (80 + allow + 20)) < 0.02, b)
    if shots:
        cc.app.mouse("move", 3, 3)
        cc.app.wait(100)
        cc.app.screenshot(os.path.join(shots, "sheet_flat.png"))

    # ---- Refold.
    cc.app.command("refold_faces")
    cc.app.wait(100)
    cc.app.key("Return")
    check("refold", until(lambda: d.bodies[0]["bbox"][1][2] > 20), d.bodies[0]["bbox"])

    # ---- A flat pattern beside it.
    cc.app.command("create_flat_pattern")
    cc.app.wait(100)
    cc.app.key("Return")
    check("flat pattern", until(lambda: len(d.bodies) == 2), d.bodies)

    # ---- Bend.
    e = cc.Design("bend")
    e.sheet_rule("R", thickness=2, bend_radius=2)
    t = e.sketch("sk", "XY")
    t.rect((0, 0), (80, 50))
    e.flange("Base", t)
    top = e.faces("Body1").normal("+Z").max("Z").first
    q = e.sketch("line", top)
    l = q.line((60, -5), (60, 55))
    cc.app.view("home")
    cc.app.wait(200)
    cc.app.command("bend")
    cc.app.wait(100)
    click(cc.app.project((20, 25, 2)))                # the face; a lone pick moves on to the next field
    click(cc.app.project((60, 25, 2)))                # the line on it
    cc.app.wait(300)
    cc.app.key("Return")
    check("bend", until(lambda: e.bodies[0]["bbox"][1][2] > 10), (e.bodies[0]["bbox"], e.errors))

    # ---- Contour flange.
    f = cc.Design("contour")
    f.sheet_rule("R", thickness=2, bend_radius=2)
    u = f.sketch("sk", "XY")
    m = u.line((0, 0), (40, 0))
    v = u.line(m.p1, (40, 30))
    cc.app.view("top")
    cc.app.wait(200)
    cc.app.command("contour_flange")
    cc.app.wait(100)
    click(cc.app.project((20, 0, 0)))
    click(cc.app.project((40, 15, 0)))
    cc.app.set_widget("command:width", "25 mm")
    cc.app.wait(200)
    cc.app.key("Return")
    check("contour flange", until(lambda: f.bodies and abs(f.bodies[0]["bbox"][1][2] - 25) < 0.01), (f.bodies, f.errors))

    pending = cc.app.pending_commands()
    check("nothing on the Sheet Metal tab is pending", not [p for p in pending if p in ("flange", "contour_flange", "bend", "unfold", "refold_faces", "create_flat_pattern", "sheet_metal_rules") or p.startswith("sheet_metal_")], pending)
    print("still pending: " + ", ".join(pending), flush=True)


try:
    scenario()
except Exception:
    traceback.print_exc()
    checks.append(("scenario ran", False, "exception"))
bad = [c for c in checks if not c[1]]
print("RESULT " + json.dumps({"ok": not bad, "passed": len(checks) - len(bad), "failed": [c[0] for c in bad]}), flush=True)
cc.app.quit()

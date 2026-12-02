"""The Surface tab, as clicked. Surfaces draw from both sides and pick; each dialog works.

cleancad --no-recover --size 1400x900 --python tests/app/surface_ui.py
"""
import json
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


def scenario():
    shots = os.environ.get("CLEANCAD_SHOTS", "")
    d = cc.Design("surface")
    s = d.sketch("sk", "XY")
    l = s.line((-20, 0), (20, 0))
    cc.app.view("home")
    cc.app.wait(200)
    mid = cc.app.project((0, 0, 0))

    # ---- Extrude: click the sketch line, set the distance, Enter.
    cc.app.command("surface_extrude")
    cc.app.wait(100)
    cc.app.mouse("move", mid[0], mid[1])
    cc.app.mouse("click", mid[0], mid[1])
    cc.app.wait(100)
    cc.app.set_widget("command:distance", "30 mm")
    cc.app.wait(200)
    cc.app.key("Return")
    check("surface extrude from a click", until(lambda: d.bodies and d.bodies[0]["kind"] == "surface"), (d.bodies, d.errors))
    check("its size", abs(d.bodies[0]["area"] - 1200) < 1, d.bodies[0]["area"])
    cc.app.wait(200)

    # ---- Seen from both sides: pixels at its middle, front and back.
    cc.app.mouse("move", 3, 3)
    cc.app.view("front")
    cc.app.wait(150)
    a = shots and os.path.join(shots, "surface_front.png")
    if a:
        cc.app.screenshot(a)
    p = cc.app.project((0, 0, 15))
    hit = cc.app.pick(p[0], p[1])
    check("picks from the front", hit and hit["body"] == d.bodies[0]["id"], hit)
    cc.app.view("back")
    cc.app.wait(150)
    if shots:
        cc.app.screenshot(os.path.join(shots, "surface_back.png"))
    p = cc.app.project((0, 0, 15))
    hit = cc.app.pick(p[0], p[1])
    check("picks from the back", hit and hit["body"] == d.bodies[0]["id"], hit)
    cc.app.view("home")
    cc.app.wait(100)

    # ---- Edit from the timeline.
    n = len(d.timeline())
    cc.app.mouse("double", 20 + 30 * (n - 1), 18, widget="timeline")
    cc.app.wait(200)
    check("the dialog comes back with its value", cc.app.widget_text("command:distance").startswith("30"), cc.app.widget_text("command:distance"))
    cc.app.set_widget("command:distance", "40 mm")
    cc.app.wait(200)
    cc.app.key("Return")
    check("edit takes", until(lambda: abs(d.bodies[0]["area"] - 1600) < 1), d.bodies[0]["area"])

    # ---- Thicken it, through its own tab's command.
    cc.app.wait(300)
    cc.app.select([])
    cc.app.command("surface_thicken")
    cc.app.wait(200)
    q = cc.app.project((0, 0, 20))
    cc.app.mouse("move", q[0], q[1])
    cc.app.mouse("click", q[0], q[1])
    cc.app.wait(100)
    cc.app.key("Return")
    check("surface tab's thicken makes a solid", until(lambda: any(b["kind"] == "solid" for b in d.bodies)), (d.bodies, d.errors))

    # ---- Patch: a circle filled.
    e = cc.Design("patch")
    t = e.sketch("sk", "XY")
    c = t.circle((0, 0), d="40 mm")
    cc.app.view("top")
    cc.app.wait(200)
    edge = cc.app.project((20, 0, 0))
    cc.app.command("surface_patch")
    cc.app.wait(100)
    cc.app.mouse("move", edge[0], edge[1])
    cc.app.mouse("click", edge[0], edge[1])
    cc.app.wait(100)
    cc.app.key("Return")
    check("patch", until(lambda: e.bodies and abs(e.bodies[0]["area"] - 1256.6) < 1), (e.bodies, e.errors))

    # ---- Trim: by plane; Keep picked in the dialog.
    f = cc.Design("trim")
    g = f.sketch("sk", "XY")
    m = g.line((0, 0), (40, 0))
    f.surface_extrude("E", [g.ref(m)], 20)
    f.plane("Cutter", base="YZ", offset=30)
    f.datum_extent("Cutter", [-50, 50, -50, 50])
    cc.app.show("Cutter")
    cc.app.view("home")
    cc.app.wait(200)
    cc.app.command("surface_trim")
    cc.app.wait(100)
    s1 = cc.app.project((20, 0, 10))
    cc.app.mouse("move", s1[0], s1[1])
    cc.app.mouse("click", s1[0], s1[1])     # the surface
    cc.app.wait(100)
    cc.app.key("Tab")                       # on to Trim Tool
    cc.app.wait(100)
    pl = cc.app.project((30, 45, 45))
    cc.app.mouse("move", pl[0], pl[1])
    cc.app.mouse("click", pl[0], pl[1])     # the plane, clear of the surface
    cc.app.wait(100)
    cc.app.set_widget("command:keep", "Smaller Piece")
    cc.app.wait(200)
    cc.app.key("Return")
    check("trim keeps what was asked", until(lambda: abs(f.bodies[0]["area"] - 200) < 1), (f.bodies[0]["area"], f.errors))

    # ---- Stitch and Unstitch.
    h = cc.Design("stitch")
    h.box("B", 10, 10, 10)
    cc.app.view("home")
    cc.app.wait(150)
    cc.app.command("surface_unstitch")
    cc.app.wait(100)
    q = cc.app.project((0, 0, 10))
    cc.app.mouse("move", q[0], q[1])
    cc.app.mouse("click", q[0], q[1])
    cc.app.wait(100)
    cc.app.key("Return")
    check("unstitch", until(lambda: len(h.bodies) == 6), (h.bodies, h.errors))
    h.stitch("St", [b["name"] for b in h.bodies])
    check("stitched back it's a solid", len(h.bodies) == 1 and h.bodies[0]["kind"] == "solid" and abs(h.bodies[0]["volume"] - 1000) < 1e-3, h.bodies)

    pending = cc.app.pending_commands()
    check("nothing on the Surface tab is pending", not [p for p in pending if p.startswith("surface_")], pending)


try:
    scenario()
except Exception:
    traceback.print_exc()
    checks.append(("scenario ran", False, "exception"))
bad = [c for c in checks if not c[1]]
print("RESULT " + json.dumps({"ok": not bad, "passed": len(checks) - len(bad), "failed": [c[0] for c in bad]}), flush=True)
cc.app.quit()

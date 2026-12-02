"""A projected line clicked, then M: a midline (dash-dot, still the projection's purple); X: construction; again: back. Sketch
Mirror with one midline in the sketch opens with it as the Mirror Line, the objects to pick; OK mirrors about it. Shots light
and dark.
cleancad --no-recover --size 1400x900 --python <this>
"""
import json
import os
import traceback

import cleancad as cc

SHOTS = os.environ.get("CLEANCAD_SHOTS", ".")
checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if ok or detail is None else ascii(detail)[:600], flush=True)


def click_px(x, y, wait=300):
    cc.app.mouse("move", x, y)
    cc.app.wait(40)
    cc.app.mouse("click", x, y)
    cc.app.wait(wait)


def curve(p, cid):
    return next(c for c in p.curves if c["id"] == cid)


def run(theme):
    cc.app.theme(theme)
    d = cc.Design("lt_" + theme)
    s = d.sketch("b", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("blk", s, 10)
    p = d.sketch("p", d.faces().normal("+Z").max("Z").first)
    p.project(d.bodies[0]["id"], outline=True)
    lines = [c for c in p.curves if c.get("projected") and c["type"] == "line"]
    pts = p.points
    # The projected line along the block's left side (x = 0 in the world).
    left = None
    for c in lines:
        a, b = p.to_world(pts[c["p0"]]), p.to_world(pts[c["p1"]])
        if abs(a[0]) < 1e-6 and abs(b[0]) < 1e-6:
            left = c
    check(theme + ": a projected line on the left side", left is not None, lines)
    cid = left["id"]
    cc.app.edit_sketch(p)
    cc.app.wait(900)
    cc.app.sketch_tool("select")
    click_px(*cc.app.project((0, 15, 10)))
    cc.app.key("M")
    cc.app.wait(500)
    check(theme + ": M: a midline", curve(p, cid)["construction"], curve(p, cid))
    cc.app.mouse("move", 5, 5)
    cc.app.wait(300)
    cc.app.screenshot(os.path.join(SHOTS, "projection_midline_%s.png" % theme))
    # Mirror: the one midline is its line.
    p.circle((10, 15), d="6 mm")
    cc.app.wait(300)
    cc.app.sketch_tool("mirror")
    cc.app.wait(400)
    check(theme + ": Mirror opened asking for the objects", "Select the curves" in (cc.app.widget_text("prompt:text") or ""),
          cc.app.widget_text("prompt:text"))
    circ = [c for c in p.curves if c["type"] == "circle"][0]
    click_px(*cc.app.project((13, 15, 10)))
    cc.app.key("Return")
    cc.app.wait(800)
    circles = [c for c in p.curves if c["type"] == "circle"]
    centres = sorted(round(p.to_world(pts_[c["center"]])[0], 3) for c in circles for pts_ in [p.points])
    check(theme + ": mirrored about it (x = -10)", centres == [-10.0, 10.0], centres)
    cc.app.sketch_tool("select")
    click_px(*cc.app.project((0, 15, 10)))
    cc.app.key("M")
    cc.app.wait(500)
    check(theme + ": M again: back to a plain projected line", not curve(p, cid)["construction"], curve(p, cid))
    cc.app.key("X")
    cc.app.wait(500)
    check(theme + ": X: construction", curve(p, cid)["construction"], curve(p, cid))
    cc.app.key("Escape")
    cc.app.mouse("move", 5, 5)
    cc.app.wait(300)
    cc.app.screenshot(os.path.join(SHOTS, "projection_construction_%s.png" % theme))
    cc.app.key("Escape")
    cc.app.finish_sketch()
    cc.app.wait(300)


try:
    for t in ("light", "dark"):
        run(t)
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

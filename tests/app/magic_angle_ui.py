"""The Dimension tool's magic angle (SolidWorks'): a line clicked, then one of its ends: four arrows stand at that end (+X, +Y,
-X, -Y of the sketch); the one clicked is the direction the line's angle is measured from, read along the line away from the
end, drawn there (data "vertex"); a click places it and a typed value drives it. Also the hole's drill stretching with its
depth arrow while it's dragged, as Extrude's tool does. Shots light and dark.
cleancad --no-recover --size 1400x900 --python <this>
"""
import json
import math
import os
import traceback

import cleancad as cc

SHOTS = os.environ.get("CLEANCAD_SHOTS", ".")
checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if ok or detail is None else ascii(detail)[:600], flush=True)


def editor():
    return cc.app.ui_state().get("sketch_editor") or {}


def click_px(x, y, wait=300):
    cc.app.mouse("move", x, y)
    cc.app.wait(40)
    cc.app.mouse("click", x, y)
    cc.app.wait(wait)


def magic(theme):
    cc.app.theme(theme)
    d = cc.Design("magic_" + theme)
    s = d.sketch("s", "XY")
    c, sn = math.cos(math.radians(30)), math.sin(math.radians(30))
    l = s.line((10, 10), (10 + 40 * c, 10 + 40 * sn))
    cc.app.edit_sketch(s)
    cc.app.wait(900)
    cc.app.command("snap_to_grid")
    cc.app.sketch_tool("dimension")
    cc.app.wait(200)
    mid = cc.app.project((10 + 20 * c, 10 + 20 * sn, 0))
    click_px(*mid)
    end = cc.app.project((10, 10, 0))
    click_px(*end)
    m = editor().get("magic_angle")
    check(theme + ": four arrows at the end", m and m.get("point") == str(l.p0) and len(m.get("arrows", [])) == 4, m)
    if not m or len(m.get("arrows", [])) != 4:
        return
    # +Y's arrow hovered: lit; shot.
    ax, ay = m["arrows"][1]
    cc.app.mouse("move", ax, ay)
    cc.app.wait(200)
    check(theme + ": the arrow under the cursor lit", editor()["magic_angle"]["hover"] == 1, editor()["magic_angle"])
    cc.app.screenshot(os.path.join(SHOTS, "magic_arrows_%s.png" % theme))
    cc.app.mouse("click", ax, ay)
    cc.app.wait(300)
    check(theme + ": +Y taken", editor()["magic_angle"]["dir"] == 1, editor()["magic_angle"])
    # Placed up and left of the end, between the line and +Y.
    px, py = cc.app.project((10 + 12 * math.cos(math.radians(60)), 10 + 12 * math.sin(math.radians(60)), 0))
    cc.app.mouse("move", px, py)
    cc.app.wait(200)
    prev = editor().get("dimension_preview")
    check(theme + ": the preview is the angle to Y", prev and prev["type"] == "angle" and prev["refs"][1] == "Y", prev)
    cc.app.mouse("click", px, py)
    cc.app.wait(400)
    cc.app.type("45")
    cc.app.key("Return")
    cc.app.wait(800)
    dims = [k for k in s._data().get("dimensions", []) if k["type"] == "angle"]
    check(theme + ": one angle stored, drawn at the end", len(dims) == 1 and dims[0].get("vertex") == str(l.p0), dims)
    meas = [k for k in s.dimensions if k["type"] == "angle"]
    check(theme + ": it reads 45 deg", meas and abs(math.degrees(meas[0]["value"]) - 45) < 1e-6, meas)
    p0, p1 = s.points[str(l.p0)], s.points[str(l.p1)]
    ang = math.degrees(math.atan2(p1[1] - p0[1], p1[0] - p0[0]))
    check(theme + ": the line now 45 deg off +Y (at 45 from +X)", abs(ang - 45) < 1e-6, (p0, p1, ang))
    cc.app.sketch_tool("select")
    cc.app.mouse("move", 5, 5)
    cc.app.wait(300)
    cc.app.screenshot(os.path.join(SHOTS, "magic_placed_%s.png" % theme))
    # A click away while the arrows are up: they go, nothing made.
    cc.app.sketch_tool("dimension")
    click_px(*cc.app.project(((p0[0] + p1[0]) / 2, (p0[1] + p1[1]) / 2, 0)))
    click_px(*cc.app.project((p1[0], p1[1], 0)))
    check(theme + ": arrows at the other end", (editor().get("magic_angle") or {}).get("point") == str(l.p1), editor().get("magic_angle"))
    click_px(*cc.app.project((-30, -30, 0)))
    check(theme + ": a click away: no arrows", editor().get("magic_angle") is None, editor().get("magic_angle"))
    check(theme + ": still one angle", len([k for k in s._data().get("dimensions", []) if k["type"] == "angle"]) == 1)
    cc.app.key("Escape")
    cc.app.finish_sketch()
    cc.app.wait(300)


def hole_drag():
    cc.app.theme("light")
    d = cc.Design("holedrag")
    s = d.sketch("s", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("blk", s, "20 mm")
    cc.app.view("home")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.command("hole")
    cc.app.wait(400)
    click_px(*cc.app.project((20, 15, 20)), 1500)
    cc.app.set_widget("command:value_box", "6")
    cc.app.wait(1200)
    st = cc.app.ui_state().get("feature_dialog") or {}
    fr, h = st.get("frame"), st.get("arrow")
    check("hole: an arrow to drag", fr and h, st)
    if not (fr and h):
        return
    cc.app.mouse("move", h[0], h[1])
    cc.app.mouse("press", h[0], h[1])
    for i, L in enumerate((7, 9, 12, 15)):
        x, y = cc.app.project(tuple(fr[k] + fr[3 + k] * L for k in range(3)))
        cc.app.mouse("drag", x, y)
        cc.app.wait(30)
        cc.app.screenshot(os.path.join(SHOTS, "hole_drag_%d.png" % i))
    st = cc.app.ui_state().get("feature_dialog") or {}
    print("DRAG STATE", {k: st.get(k) for k in ("dragging", "values", "drag_step")}, flush=True)
    check("hole: dragging", st.get("dragging"), st)
    cc.app.mouse("release", x, y)
    cc.app.wait(600)
    cc.app.key("Escape")


try:
    for t in ("light", "dark"):
        magic(t)
    hole_drag()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

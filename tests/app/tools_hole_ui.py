"""Hole on Extrude's pattern (SolidCraft's): a click on a face places a hole there; a shown sketch point on that face within
8 px of the click takes it exactly; a round edge clicked is its centre; the depth arrow on the zoom's steps, never below one;
compact fields; the drill previewed alone, red (X-rayed), over the body as it is; OK cuts. Clearance holes kept.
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
    print("CHECK", name, "ok" if ok else "FAILED", "" if ok or detail is None else ascii(detail)[:500], flush=True)


def state():
    return cc.app.ui_state().get("feature_dialog") or {}


def text(name):
    try:
        return cc.app.widget_text(name)
    except Exception:
        return None


def num(t):
    try:
        return float(str(t).split()[0])
    except Exception:
        return None


def click_px(x, y, wait=400, modifiers=None):
    cc.app.mouse("move", x, y)
    cc.app.wait(40)
    if modifiers:
        cc.app.mouse("click", x, y, modifiers=modifiers)
    else:
        cc.app.mouse("click", x, y)
    cc.app.wait(wait)


def holes(d):
    return [f for f in d._definition()["features"] if f["type"] == "hole"]


def run():
    d = cc.Design("hole")
    s = d.sketch("s", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("blk", s, "20 mm")
    c = d.sketch("c", d.faces().normal("+Z").max("Z").first)
    c.circle((30, 20), d="3 mm")
    d.extrude("pin", c, "-20 mm", op="cut")
    p = d.sketch("p", d.faces().normal("+Z").max("Z").first)
    p.point((10, 10))
    cc.app.show("p")
    cc.app.view("top")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.command("hole")
    cc.app.wait(400)
    check("compact: Face, Select", "Select" in (text("command:face") or ""), text("command:face"))
    # A click 5 px off the sketch point: the hole goes on the point exactly.
    x, y = cc.app.project((10, 10, 20))
    click_px(x + 4, y - 3, 1500)
    st = state()
    print("STATE", st, flush=True)
    check("1 selected", "1 selected" in (text("command:face") or ""), text("command:face"))
    check("the depth arrow, at the point", st.get("frame") and abs(st["frame"][0] - 10) < 1e-3 and abs(st["frame"][1] - 10) < 1e-3, st.get("frame"))
    check("the drill previewed alone, X-rayed", st.get("tool_only") and st.get("tool_edges", 0) > 0, st)
    cc.app.view("home")
    cc.app.wait(400)
    cc.app.screenshot(os.path.join(SHOTS, "tools_hole_preview.png"))
    cc.app.grab_panel("command:panel", os.path.join(SHOTS, "tools_hole_panel.png"))
    # The depth dragged up past the face: never below a step.
    st = state()
    fr, h = st.get("frame"), st.get("arrow")
    cc.app.mouse("move", h[0], h[1])
    cc.app.mouse("press", h[0], h[1])
    for L in (8, 4, 1, -3, -8):
        x, y = cc.app.project(tuple(fr[i] + fr[3 + i] * L for i in range(3)))
        cc.app.mouse("drag", x, y)
        cc.app.wait(80)
    v = state().get("values", {})
    step = state().get("drag_step")
    cc.app.mouse("release", x, y)
    cc.app.wait(400)
    check("the depth stays above zero (a step)", num(v.get("depth")) is not None and abs(num(v["depth"]) - step) < 1e-6, (v, step))
    cc.app.set_widget("command:value_box", "8")
    cc.app.wait(500)
    # A plain click elsewhere: the one hole moves there (SolidCraft's single placement), the round edge's centre.
    cc.app.view("top")
    cc.app.wait(300)
    x, y = cc.app.project((31.5, 20, 20))
    click_px(x, y, 800)
    st = state()
    check("a new click: still one place", "1 selected" in (text("command:face") or ""), text("command:face"))
    check("moved to the round edge's centre", st.get("frame") and abs(st["frame"][0] - 30) < 1e-3 and abs(st["frame"][1] - 20) < 1e-3, st.get("frame"))
    check("the status says how to add more", "shift" in (cc.app.widget_text("prompt:text") or "").lower(), cc.app.widget_text("prompt:text"))
    # Shift-click: a second place (several holes at once), on the sketch point again.
    x, y = cc.app.project((10, 10, 20))
    click_px(x + 4, y - 3, 1200, modifiers="shift")
    check("Shift-click: two places", "2 selected" in (text("command:face") or ""), text("command:face"))
    cc.app.key("Return")
    cc.app.wait(1500)
    hs = holes(d)
    at = hs[0]["data"].get("at", []) if hs else []
    print("AT", at, flush=True)
    check("OK: one hole feature, two places", len(hs) == 1 and len(at) == 2, hs)
    check("the first at the round edge's centre", at and abs(at[0][0] - 30) < 1e-6 and abs(at[0][1] - 20) < 1e-6, at)
    check("the second exactly on the sketch point", len(at) > 1 and abs(at[1][0] - 10) < 1e-6 and abs(at[1][1] - 10) < 1e-6 and abs(at[1][2] - 20) < 1e-6, at)
    want = 40 * 30 * 20 - math.pi * 1.5 ** 2 * 20 - math.pi * 3 ** 2 * 8 - (math.pi * 3 ** 2 * 8 - math.pi * 1.5 ** 2 * 8)
    vol = sum(b["volume"] for b in d.bodies)
    check("cut (with its drill points)", vol < 40 * 30 * 20 - math.pi * 1.5 ** 2 * 20 - 300, (vol, want))

    # A clearance hole still offered (CleanCAD's): Hole Tap Type Clearance, its size and fit.
    cc.app.command("hole")
    cc.app.wait(300)
    cc.app.set_widget("command:hole_tap_type", "Clearance")
    cc.app.wait(200)
    check("Clearance kept, with its fit", cc.app.visible_widget("command:fit") and cc.app.visible_widget("command:size"))
    cc.app.key("Escape")


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

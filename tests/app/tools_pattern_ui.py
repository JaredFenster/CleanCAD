"""Patterns and Mirror on Extrude's pattern (SolidCraft's): compact fields; a rectangular pattern's spacing arrow from the
objects along Direction (signed, on the zoom's steps), a second for Distance 2 once there's a Direction 2; a sketch clicked for
the objects says why not and what to do; a circular pattern's dial in 5 degree steps; Pattern Type (Bodies, Features, Faces)
kept, each type's picks kept apart. cleancad --no-recover --size 1400x900 --python <this>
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


def click(p, wait=400):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.wait(40)
    cc.app.mouse("click", x, y)
    cc.app.wait(wait)


def drag(which, frame_key, lengths):
    st = state()
    fr, h = st.get(frame_key), st.get("arrow" if which == 1 else "arrow2")
    cc.app.mouse("move", h[0], h[1])
    cc.app.wait(60)
    cc.app.mouse("press", h[0], h[1])
    for L in lengths:
        x, y = cc.app.project(tuple(fr[i] + fr[3 + i] * L for i in range(3)))
        cc.app.mouse("drag", x, y)
        cc.app.wait(80)
    cc.app.wait(150)
    v = dict(state().get("values", {}))
    cc.app.mouse("release", x, y)
    cc.app.wait(500)
    return v


def run():
    d = cc.Design("pat")
    s = d.sketch("s", "XY")
    s.rect((0, 0), (10, 10))
    d.extrude("cube", s, "10 mm")
    k = d.sketch("k", "XY")
    k.circle((-30, -30), d="6 mm")
    cc.app.show("k")
    cc.app.view("home")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.command("rectangular_pattern")
    cc.app.wait(400)
    check("Bodies first, compact", text("command:pattern_type") == "Bodies" and "Select" in (text("command:objects") or ""),
          (text("command:pattern_type"), text("command:objects")))
    # A sketch clicked for the objects: why not, what to do.
    click((-30, -30, 0))
    check("a sketch: why not, and what to do instead", "sketch" in (text("command:note") or "").lower() and "Pattern" in (text("command:note") or ""),
          text("command:note"))
    click((5, 5, 10))
    check("the body taken", "1 selected" in (text("command:objects") or ""), text("command:objects"))
    cc.app.mouse("click", 5, 5, widget="command:direction")   # (a multi field keeps the clicks: Direction clicked into)
    cc.app.wait(200)
    click((5, 0, 10))   # the cube's front top edge, along X: Direction
    st = state()
    print("STATE", st, flush=True)
    check("Direction picked: the spacing arrow from the body along it", st.get("arrow") is not None and st.get("frame") and
          abs(abs(st["frame"][3]) - 1) < 1e-6, st.get("frame"))
    cc.app.screenshot(os.path.join(SHOTS, "tools_pattern_arrow.png"))
    fr = st["frame"]
    sign = 1 if fr[3] > 0 else -1
    v = drag(1, "frame", [18, 24, 27.3])
    step = state().get("drag_step")
    sp = num(v.get("spacing"))
    check("dragged: the spacing on the steps", sp is not None and abs(sp / step - round(sp / step)) < 1e-6 and 22 <= sp <= 32, (v, step))
    v = drag(1, "frame", [10, 0, -6, -12])
    check("signed: through zero, the other way", num(v.get("spacing")) is not None and num(v["spacing"]) < 0, v)
    cc.app.set_widget("command:value_box", "25")
    cc.app.wait(400)
    # Direction 2: its own arrow for Distance 2.
    cc.app.mouse("click", 5, 5, widget="command:direction_2")
    cc.app.wait(200)
    click((10, 5, 10))   # the right top edge, along Y
    st = state()
    check("Direction 2: a second arrow", st.get("arrow2") is not None and st.get("frame2") and abs(abs(st["frame2"][4]) - 1) < 1e-6, st)
    cc.app.set_widget("command:quantity_2", 2)
    cc.app.wait(300)
    v = drag(2, "frame2", [20, 26, 30.2])
    sp2 = num(v.get("spacing2"))
    check("the second arrow sets Distance 2", sp2 is not None and 26 <= sp2 <= 34, v)
    cc.app.screenshot(os.path.join(SHOTS, "tools_pattern_two.png"))
    cc.app.grab_panel("command:panel", os.path.join(SHOTS, "tools_pattern_panel.png"))
    cc.app.set_widget("command:value_box_2", "30")
    cc.app.key("Return")
    cc.app.wait(1500)
    check("OK: 3 x 2 cubes", len(d.bodies) == 6, [b["name"] for b in d.bodies])

    # Circular: the dial in 5 degree steps.
    cc.app.command("circular_pattern")
    cc.app.wait(300)
    check("circular: the dial steps 5 degrees", state().get("dial_step") == 5, state())
    cc.app.key("Escape")
    cc.app.wait(200)
    cc.app.command("mirror")
    cc.app.wait(300)
    check("mirror: compact", state().get("compact") and "Select" in (text("command:objects") or ""), text("command:objects"))
    cc.app.key("Escape")


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

"""Revolve on Extrude's pattern (SolidCraft's): the lone profile of the last sketch taken; the angle's handle on an arc round the
axis through the profile, snapping to 5 degrees (Alt or Ctrl free); at Full a whole turn, dragged it's an Angle; Symmetric a
handle at each end (either sets the whole angle), Two Sides a second for Angle 2; compact fields; the join's preview is its
tool alone; a profile inside a body revolves to a Cut by itself. cleancad --no-recover --size 1400x900 --python <this>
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


def deg(t):
    try:
        return float(t.split()[0])
    except Exception:
        return None


def click(p, wait=300):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.wait(40)
    cc.app.mouse("click", x, y)
    cc.app.wait(wait)


def on_arc(arc, angle, scale=1.0):
    """The screen point of the arc at that angle (degrees)."""
    c, a, u, r = arc["centre"], arc["axis"], arc["zero"], arc["radius"] * scale
    w = (a[1] * u[2] - a[2] * u[1], a[2] * u[0] - a[0] * u[2], a[0] * u[1] - a[1] * u[0])
    t = math.radians(angle)
    p = tuple(c[i] + r * (math.cos(t) * u[i] + math.sin(t) * w[i]) for i in range(3))
    return cc.app.project(p)


def drag_handle(which, path, modifiers=""):
    st = state()
    h = st.get("arrow" if which == 1 else "arrow2")
    cc.app.mouse("move", h[0], h[1])
    cc.app.wait(60)
    cc.app.mouse("press", h[0], h[1])
    cc.app.wait(60)
    for p in path:
        cc.app.mouse("drag", p[0], p[1], modifiers=modifiers)
        cc.app.wait(60)
    cc.app.wait(150)
    v = state().get("values", {})
    cc.app.mouse("release", path[-1][0], path[-1][1], modifiers=modifiers)
    cc.app.wait(400)
    return v


def run():
    d = cc.Design("rev")
    s = d.sketch("s", "XZ")
    s.rect((5, 0), (10, 10))
    ax = s.line((0, 0), (0, 20))
    s.construction(ax)
    cc.app.view("iso")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.command("revolve")
    cc.app.wait(500)
    st = state()
    check("the lone profile taken: 1 selected", "1 selected" in (text("command:profiles") or ""), text("command:profiles"))
    check("compact fields", st.get("compact") and vis("command:profiles:clear"), st)
    # The axis: the construction line (Axis is the field waiting).
    click((0, 0, 15))
    st = state()
    check("the axis taken", "Curve" in (text("command:axis") or "") or "Line" in (text("command:axis") or ""), text("command:axis"))
    check("Full: the arc's handle, its box a whole turn", st.get("arrow") and deg(text("command:value_box")) == 360, (st, text("command:value_box")))
    arc = st.get("arc")
    check("the arc goes through the profile's middle (7.5 out)", arc and abs(arc["radius"] - 7.5) < 0.01, arc)
    cc.app.screenshot(os.path.join(SHOTS, "tools_revolve_full.png"))
    # Typed by the handle at Full: an Angle.
    cc.app.type("120")
    cc.app.wait(400)
    v = state().get("values", {})
    check("typed at Full: an Angle of 120", v.get("extent") == "angle" and deg(v.get("angle", "")) == 120, v)
    cc.app.set_widget("command:type", "Full")
    cc.app.wait(400)
    # Dragged back from a whole turn to near 92: an Angle, in steps of 5.
    path = [on_arc(arc, a) for a in (350, 300, 250, 200, 150, 120, 100, 93)]
    v = drag_handle(1, path)
    check("dragged: Type turns to Angle", text("command:type") == "Angle", text("command:type"))
    a = deg(v.get("angle", ""))
    check("snapped to 5 degrees", a is not None and abs(a / 5 - round(a / 5)) < 1e-6 and 80 <= a <= 100, v)
    cc.app.screenshot(os.path.join(SHOTS, "tools_revolve_angle.png"))
    # Alt: free (tenths).
    st = state()
    v = drag_handle(1, [on_arc(arc, a) for a in (85, 75, 72.3)], modifiers="alt")
    a = deg(v.get("angle", ""))
    check("Alt: free (not on a 5)", a is not None and abs(a / 5 - round(a / 5)) > 1e-3, v)
    # Symmetric: a handle at each end; the second dragged to -45 makes it 90 in all.
    cc.app.set_widget("command:direction", "Symmetric")
    cc.app.wait(500)
    st = state()
    check("Symmetric: two handles", st.get("arrow") and st.get("arrow2"), st)
    arc = st.get("arc")
    v = drag_handle(2, [on_arc(arc, a) for a in (-40, -44, -46)])
    check("the second handle at -45: 90 in all", deg(v.get("angle", "")) == 90, v)
    cc.app.screenshot(os.path.join(SHOTS, "tools_revolve_symmetric.png"))
    # Two Sides: the second handle is Angle 2.
    cc.app.set_widget("command:direction", "Two Sides")
    cc.app.wait(500)
    st = state()
    arc = st.get("arc")
    check("Two Sides: two handles", st.get("arrow") and st.get("arrow2"), st)
    v = drag_handle(2, [on_arc(arc, a) for a in (-50, -55, -61)])
    check("the second handle sets Angle 2 (60)", deg(v.get("angle2", "")) == 60, v)
    cc.app.screenshot(os.path.join(SHOTS, "tools_revolve_two.png"))
    cc.app.set_widget("command:direction", "One Side")
    cc.app.set_widget("command:value_box", "90")
    cc.app.wait(400)
    cc.app.key("Return")
    cc.app.wait(1200)
    vol = sum(b["volume"] for b in d.bodies)
    want = math.pi / 4 * (10 ** 2 - 5 ** 2) * 10   # a quarter of a ring 5..10 by 10
    check("OK: a quarter turn", abs(vol - want) < 1, (vol, want))

    # Edited from the timeline: "Edit Revolve", the handle back where its angle is.
    cc.app.mouse("double", 20 + 30 * 1, 18, widget="timeline")
    cc.app.wait(800)
    st = state()
    check("edited: titled Edit Revolve", st.get("title") == "Edit Revolve", st.get("title"))
    check("edited: its handle shown", st.get("arrow") is not None, st)
    cc.app.key("Escape")
    cc.app.wait(300)

    # A join's preview is its tool alone; a profile inside a body: Cut by itself.
    e = cc.Design("revcut")
    b = e.sketch("b", "XY")
    b.rect((-20, -20), (20, 20))
    e.extrude("blk", b, "30 mm")
    k = e.sketch("k", "XZ")
    k.rect((5, 10), (8, 15))
    ax2 = k.line((0, 0), (0, 50))   # (on past the block's top, to be clicked there)
    k.construction(ax2)
    cc.app.view("iso")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.command("revolve")
    cc.app.wait(500)
    click((0, 0, 45))
    cc.app.wait(2500)
    st = state()
    print("STATE", st, flush=True)
    check("a profile inside the block: Cut by itself", text("command:operation") == "Cut", text("command:operation"))
    check("the cut previewed as its tool alone (X-rayed)", st.get("tool_only") and st.get("tool_edges", 0) > 0, st)
    cc.app.screenshot(os.path.join(SHOTS, "tools_revolve_cut.png"))
    v0 = sum(x["volume"] for x in e.bodies)
    cc.app.key("Return")
    cc.app.wait(1500)
    v1 = sum(x["volume"] for x in e.bodies)
    want = math.pi * (8 ** 2 - 5 ** 2) * 5
    check("OK cuts the ring out", abs((v0 - v1) - want) < 1, (v0, v1, want))


def vis(name):
    return cc.app.visible_widget(name)


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

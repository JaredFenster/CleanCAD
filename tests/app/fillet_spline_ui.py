"""Fillet's Spline radius type (SolidCraft's, docs/solidcraft/solid-tools.md 13): Type Spline beside Variable shows Swap Ends,
three Control Radius rows and End Radius (no mid rows); a new spline starts on the line from Radius to End Radius; in the view a
handle per control radius at its place on the first edge (1/6, 1/2, 5/6; swapped, from the far end), a radius arrow each as
the Variable type's mid points (on the zoom's steps, never below one), the radius curve and its control polygon. OK sends
"kind": "spline", "radii", "swap_ends"; edited, the controls come back in their rows.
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


def mid_of(arrow):
    return ((arrow[0] + arrow[2]) / 2, (arrow[1] + arrow[3]) / 2)


def drag(from_px, points, wait=80):
    cc.app.mouse("move", from_px[0], from_px[1])
    cc.app.wait(60)
    cc.app.mouse("press", from_px[0], from_px[1])
    cc.app.wait(60)
    x = y = None
    for p in points:
        x, y = cc.app.project(p)
        cc.app.mouse("drag", x, y)
        cc.app.wait(wait)
    cc.app.wait(150)
    st = state()
    cc.app.mouse("release", x, y)
    cc.app.wait(500)
    return st


def run():
    d = cc.Design("filspl")
    s = d.sketch("s", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("blk", s, "20 mm")
    v0 = d.bodies[0]["volume"]
    cc.app.view("home")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.command("fillet")
    cc.app.wait(400)
    click((20, 0, 20))
    check("constant: no spline rows", not cc.app.visible_widget("command:control_radius_1") and not cc.app.visible_widget("command:swap_ends"))
    cc.app.set_widget("command:radius_type", "Spline")
    cc.app.wait(600)
    check("Spline: Swap Ends, three Control Radius rows, End Radius",
          all(cc.app.visible_widget(w) for w in ("command:swap_ends", "command:control_radius_1", "command:control_radius_2",
                                                 "command:control_radius_3", "command:end_radius")))
    check("no mid rows (Variable's)", not cc.app.visible_widget("command:add_mid_radius"))
    st = state()
    hs = st.get("spline_handles", [])
    print("HANDLES", hs, flush=True)
    rad = [num(h.get("radius")) for h in hs]
    check("a new spline: its controls on the line from Radius to End Radius",
          len(rad) == 3 and all(r is not None for r in rad) and abs(rad[0] - 2 - 2 / 6) < 1e-3 and abs(rad[1] - 3) < 1e-3 and
          abs(rad[2] - 2 - 10 / 6) < 1e-3, rad)
    xs = sorted(h["frame"][0] for h in hs if h.get("frame"))
    check("three handles at 1/6, 1/2, 5/6 of the edge", len(xs) == 3 and all(abs(a - b) < 1e-3 for a, b in zip(xs, [40 / 6, 20, 200 / 6])), xs)
    check("each with its arrow", len(hs) == 3 and all(h.get("arrow") for h in hs), hs)
    check("the start and end arrows too", st.get("arrow") and st.get("arrow2"), st)
    rs = st.get("spline_radii", [])
    check("the radius along the edge: the spline (3 at the middle)", len(rs) == 9 and abs(rs[4] - 3) < 1e-6 and abs(rs[0] - 2) < 1e-6
          and abs(rs[8] - 4) < 1e-6, rs)
    cc.app.screenshot(os.path.join(SHOTS, "fillet_spline_view.png"))
    cc.app.grab_panel("command:panel", os.path.join(SHOTS, "fillet_spline_panel.png"))
    # The middle control's arrow dragged out: its radius on the steps, never below one.
    h = hs[1] if len(hs) == 3 else {}
    fr = h.get("frame")
    if fr and h.get("arrow"):
        st = drag(mid_of(h["arrow"]), [tuple(fr[i] + fr[3 + i] * L for i in range(3)) for L in (4, 5, 6)])
        r = num(st.get("spline_handles", [{}, {}])[1].get("radius"))
        step = st.get("drag_step")
        check("its control radius dragged: on the steps", r is not None and r > 3 and step and abs(r / step - round(r / step)) < 1e-6, (r, step))
        check("the row follows", num(text("command:control_radius_2")) == r, (text("command:control_radius_2"), r))
        st = drag(mid_of(state()["spline_handles"][1]["arrow"]), [tuple(fr[i] + fr[3 + i] * L for i in range(3)) for L in (1, -2, -6)])
        r = num(st.get("spline_handles", [{}, {}])[1].get("radius"))
        check("never below a step", r is not None and abs(r - st.get("drag_step")) < 1e-6, (r, st.get("drag_step")))
    else:
        check("the middle handle shown", False, hs)
    # Typed, then Swap Ends: the handles go from the far end.
    cc.app.set_widget("command:control_radius_1", "5 mm")
    cc.app.set_widget("command:control_radius_2", "4 mm")
    cc.app.set_widget("command:control_radius_3", "3 mm")
    cc.app.set_widget("command:value_box", "2")
    cc.app.set_widget("command:value_box_2", "2.5")
    cc.app.wait(400)
    x0 = (state().get("spline_handles") or [{}])[0].get("frame", [None])[0]
    cc.app.set_widget("command:swap_ends", True)
    cc.app.wait(600)
    st = state()
    x1 = (st.get("spline_handles") or [{}])[0].get("frame", [None])[0]
    check("Swap Ends: the first control from the other end", x0 is not None and x1 is not None and abs((x0 + x1) - 40) < 1e-3, (x0, x1))
    cc.app.wait(2500)
    check("previews without a problem", not (text("command:problem") or "").strip(), text("command:problem"))
    cc.app.key("Return")
    cc.app.wait(2000)
    fil = [f for f in d._definition()["features"] if f["type"] == "fillet"]
    data = fil[0]["data"] if fil else {}
    print("DATA", data, flush=True)
    check("OK: kind spline, three control radii, swapped",
          data.get("kind") == "spline" and [round(d.params.get(r, num(r) or -1), 6) for r in data.get("radii", [])] == [5, 4, 3]
          and data.get("swap_ends") is True, data)
    tl = d.timeline()
    check("built", tl[-1][2] == "ok" and d.bodies[0]["volume"] < v0, tl)
    cc.app.mouse("double", 20 + 30 * (len(tl) - 1), 18, widget="timeline")
    cc.app.wait(1000)
    check("edited: Spline", text("command:radius_type") == "Spline", text("command:radius_type"))
    check("edited: the controls back in their rows",
          [num(text("command:control_radius_%d" % k)) for k in (1, 2, 3)] == [5, 4, 3],
          [text("command:control_radius_%d" % k) for k in (1, 2, 3)])
    cc.app.key("Escape")


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

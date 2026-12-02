"""Fillet's Variable Radius (SolidCraft's, docs/solidcraft/solid-tools.md 13): Radius at the first edge's start and End Radius at
its end, each an arrow in the view; Add Mid Radius rows [position][radius][x] (the first at 0.5, the next halfway from the
furthest to the end); in the view a dot per mid point that slides along the edge (hundredths) and a radius arrow per point (on
the zoom's steps, never below one). OK builds the law; edited, the mid radii come back in their rows.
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
    d = cc.Design("filvar")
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
    check("constant: no Add Mid Radius", not cc.app.visible_widget("command:add_mid_radius"))
    cc.app.set_widget("command:radius_type", "Variable")
    cc.app.wait(500)
    st = state()
    f1, f2 = st.get("frame"), st.get("frame2")
    check("Variable: an arrow at each end of the edge", st.get("arrow") and st.get("arrow2") and f1 and f2 and
          sorted([round(f1[0]), round(f2[0])]) == [0, 40], (f1, f2))
    check("Add Mid Radius shown", cc.app.visible_widget("command:add_mid_radius"))
    cc.app.mouse("click", 5, 5, widget="command:add_mid_radius")
    cc.app.wait(400)
    st = state()
    mids = st.get("mids", [])
    check("a mid radius at 0.5", st.get("mid_count") == 1 and mids and abs(mids[0]["at"] - 0.5) < 1e-9, mids)
    check("its row", cc.app.visible_widget("command:mid_at_0") and cc.app.visible_widget("command:mid_radius_0"))
    check("its dot and arrow in the view", mids and mids[0].get("slide") and mids[0].get("arrow"), mids)
    check("at the edge's middle", mids and mids[0].get("frame") and abs(mids[0]["frame"][0] - 20) < 1e-6, mids)
    cc.app.screenshot(os.path.join(SHOTS, "fillet_variable_view.png"))
    cc.app.grab_panel("command:panel", os.path.join(SHOTS, "fillet_variable_panel.png"))
    # The dot slid along the edge to x = 30: a quarter further, in hundredths.
    if mids and mids[0].get("slide"):
        st = drag(mids[0]["slide"], [(24, 0, 20), (28, 0, 20), (30, 0, 20)])
        at = state()["mids"][0]["at"]
        check("slid: a quarter along, in hundredths", abs(abs(at - 0.5) - 0.25) < 0.011 and abs(at * 100 - round(at * 100)) < 1e-6, at)
        fr = state()["mids"][0].get("frame")
        check("its arrow went with it (x = 30)", fr and abs(fr[0] - 30) < 0.5, fr)
    # Its radius arrow dragged out: on the steps, above zero.
    m = state()["mids"][0]
    fr = m.get("frame")
    if fr and m.get("arrow"):
        st = drag(mid_of(m["arrow"]), [tuple(fr[i] + fr[3 + i] * L for i in range(3)) for L in (3, 4, 5)])
        r = num(st.get("mids", [{}])[0].get("radius"))
        step = st.get("drag_step")
        check("its radius dragged: on the steps", r is not None and r > 0 and step and abs(r / step - round(r / step)) < 1e-6, (r, step))
        st = drag(mid_of(state()["mids"][0]["arrow"]), [tuple(fr[i] + fr[3 + i] * L for i in range(3)) for L in (1, -2, -6)])
        r = num(st.get("mids", [{}])[0].get("radius"))
        check("never below a step", r is not None and abs(r - st.get("drag_step")) < 1e-6, (r, st.get("drag_step")))
    # A second: halfway from the furthest to the end; then taken out by its x.
    cc.app.mouse("click", 5, 5, widget="command:add_mid_radius")
    cc.app.wait(300)
    mids = state().get("mids", [])
    furthest = mids[0]["at"] if mids else 0
    check("the next: halfway to the end", len(mids) == 2 and abs(mids[1]["at"] - min(0.99, (furthest + 1) / 2)) < 0.006, mids)
    cc.app.mouse("click", 5, 5, widget="command:mid_remove_0")
    cc.app.wait(300)
    mids = state().get("mids", [])
    check("its x takes it out (the other moves up)", len(mids) == 1 and abs(mids[0]["at"] - min(0.99, (furthest + 1) / 2)) < 0.006, mids)
    cc.app.set_widget("command:mid_at_0", "0.5")
    cc.app.set_widget("command:mid_radius_0", "3 mm")
    cc.app.set_widget("command:value_box", "2")
    cc.app.set_widget("command:value_box_2", "4")
    cc.app.wait(2500)
    check("previews without a problem", not (text("command:problem") or "").strip(), text("command:problem"))
    cc.app.key("Return")
    cc.app.wait(2000)
    fil = [f for f in d._definition()["features"] if f["type"] == "fillet"]
    pts = fil[0]["data"].get("points", []) if fil else []
    check("OK: its law (one mid point at 0.5)", len(pts) == 1 and abs(pts[0]["at"] - 0.5) < 1e-9, fil[0]["data"] if fil else None)
    tl = d.timeline()
    check("built", tl[-1][2] == "ok" and d.bodies[0]["volume"] < v0, tl)
    cc.app.mouse("double", 20 + 30 * (len(tl) - 1), 18, widget="timeline")
    cc.app.wait(1000)
    st = state()
    check("edited: the mid radius back in its row", st.get("mid_count") == 1 and (text("command:mid_radius_0") or "").startswith("3"),
          (st.get("mids"), text("command:mid_radius_0")))
    check("edited: Variable", text("command:radius_type") == "Variable", text("command:radius_type"))
    cc.app.key("Escape")


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

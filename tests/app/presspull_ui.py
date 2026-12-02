"""Press Pull (Q) routed on what's selected, as SolidCraft's: an edge, Fillet; a fillet's face, that fillet reopened ("Edit
Fillet"); another curved face, Offset Face (its arrow at the click, out along the face's normal there); a flat face, a profile
or nothing, Extrude titled Press Pull; and with nothing selected, a first click on an edge goes on to Fillet with it.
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


def click(p, wait=400):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.wait(40)
    cc.app.mouse("click", x, y)
    cc.app.wait(wait)


def q_on(p):
    """Nothing open: p clicked (selected), then Q."""
    cc.app.key("Escape")
    cc.app.wait(150)
    cc.app.select([])
    if p is not None:
        click(p)
    cc.app.key("Q")
    cc.app.wait(800)
    return state()


def run():
    d = cc.Design("pp")
    s = d.sketch("s", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("blk", s, "20 mm")
    d.fillet("Round", d.edges().parallel("Z").max("X").min("Y"), "5 mm")
    c = d.sketch("c", d.faces().normal("+Z").max("Z").first)
    c.circle((12, 12), d="10 mm")
    d.extrude("boss", c, "10 mm")
    cc.app.view("home")
    cc.app.fit()
    cc.app.wait(400)
    v0 = sum(b["volume"] for b in d.bodies)

    st = q_on((20, 0, 20))   # the top front edge
    check("an edge: Fillet, with it", st.get("type") == "fillet" and "1 selected" in (text("command:edges_faces") or ""),
          (st.get("type"), text("command:edges_faces")))
    # The fillet's round face (the corner at x 40, y 0): that fillet reopened.
    r = 5 * (1 - math.sqrt(0.5))
    st = q_on((40 - r, r, 10))
    check("a fillet's face: Edit Fillet", st.get("title") == "Edit Fillet", st.get("title"))
    cc.app.screenshot(os.path.join(SHOTS, "presspull_fillet_face.png"))
    # The boss's round side: Offset Face, its arrow at the click, out along the face.
    a = math.radians(-60)
    at = (12 + 5 * math.cos(a), 12 + 5 * math.sin(a), 25)
    st = q_on(at)
    check("a curved face: Offset Face", st.get("title") == "Offset Face", st.get("title"))
    cc.app.wait(400)
    st = state()
    fr = st.get("frame")
    check("its arrow at the click, along the face's normal there",
          fr and math.dist(fr[:3], at) < 0.6 and abs(fr[3] - math.cos(a)) < 0.05 and abs(fr[4] - math.sin(a)) < 0.05, (fr, at))
    cc.app.screenshot(os.path.join(SHOTS, "presspull_offset.png"))
    # A flat face (the front): Extrude, titled Press Pull.
    st = q_on((20, 0, 8))
    check("a flat face: Press Pull (Extrude)", st.get("title") == "Press Pull" and st.get("type") == "extrude", (st.get("title"), st.get("type")))
    print("PROFILES", text("command:profiles_faces"), state(), flush=True)
    cc.app.set_widget("command:value_box", "3")
    cc.app.wait(800)
    cc.app.grab_panel("command:panel", os.path.join(SHOTS, "presspull_panel.png"))
    cc.app.screenshot(os.path.join(SHOTS, "presspull_flat.png"))
    cc.app.key("Return")
    cc.app.wait(1500)
    v1 = sum(b["volume"] for b in d.bodies)
    check("pulled up 3", v1 > v0 + 1000, (v0, v1))
    # Nothing selected: Press Pull; a first click on an edge goes on to Fillet with it.
    st = q_on(None)
    check("nothing selected: Press Pull", st.get("title") == "Press Pull", st.get("title"))
    click((0, 15, 20), 900)   # the top left edge
    st = state()
    check("then an edge clicked: Fillet, with it", st.get("type") == "fillet" and "1 selected" in (text("command:edges_faces") or ""),
          (st.get("type"), text("command:edges_faces")))
    cc.app.key("Escape")


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

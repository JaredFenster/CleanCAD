"""Create > Helix: its dialog (Plane, centre, Diameter, Pitch, Height on an arrow up the axis, Taper, Left Handed), OK; the curve
listed under Construction and drawn; picked in the view as the Sweep dialog's Path, the profile going round the axis with it
(every point its distance from the axis); edited again from the timeline, the sweep following.
cleancad --no-recover --size 1400x900 --python <this>
"""
import json
import math
import os
import tempfile
import traceback

import numpy as np

import cleancad as cc

SHOTS = os.environ.get("CLEANCAD_SHOTS") or os.path.join(tempfile.gettempdir(), "cleancad_helix_ui")
os.makedirs(SHOTS, exist_ok=True)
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
    cc.app.wait(60)
    cc.app.mouse("click", x, y)
    cc.app.wait(wait)


def drag(frame_key, lengths):
    st = state()
    fr, h = st.get(frame_key), st.get("arrow")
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
    cc.app.wait(400)
    return v


def radial(d, body):
    pts, _ = cc.scan.arrays(d, body)
    r = np.hypot(pts[:, 0], pts[:, 1])
    return float(r.min()), float(r.max())


def run():
    d = cc.Design("helix_ui")
    cc.app.view("home")
    cc.app.wait(200)
    cc.app.command("helix")
    cc.app.wait(400)
    st = state()
    check("the dialog opens, titled Helix", st.get("title") == "Helix", st.get("title"))
    for f in ("command:diameter", "command:pitch", "command:height", "command:taper_angle", "command:left_handed"):
        check("field " + f, cc.app.visible_widget(f), f)
    cc.app.set_widget("command:diameter", "10 mm")
    cc.app.set_widget("command:pitch", "4 mm")
    cc.app.set_widget("command:height", "12 mm")
    cc.app.wait(800)
    st = state()
    fr = st.get("frame")
    check("its arrow stands at the base, up the axis", fr is not None and abs(fr[5] - 1) < 1e-6 and abs(fr[2]) < 1e-6, fr)
    v = drag("frame", [14, 18, 20])
    check("the arrow drags the height", num(v.get("height")) is not None and abs(num(v["height"]) - 20) < 2.5, v)
    cc.app.set_widget("command:height", "20 mm")
    cc.app.wait(1200)
    check("previewed on XY before a plane is picked", state().get("previewing") is True, state().get("previewing"))
    shot = cc.app.screenshot(os.path.join(SHOTS, "helix_dialog.png"))
    # Drawn where it will be, in the datums' amber: somewhere near a point of it (a quarter turn up, at the back).
    w, h = cc.app.view_size()
    amber = 0
    for k in range(8):
        a = math.radians(45 * k)
        x, y = cc.app.project((5 * math.cos(a), 5 * math.sin(a), 4 * (2 + k / 8)))
        for dx in range(-3, 4):
            for dy in range(-3, 4):
                r, g, b = cc.app.image_pixel(shot, (x + dx) / w, (y + dy) / h)
                if r - b > 60:
                    amber += 1
                    break
            else:
                continue
            break
    check("the curve drawn amber while the dialog's open", amber >= 6, amber)
    cc.app.mouse("click", 5, 5, widget="command:ok")
    cc.app.wait(800)
    tl = d.timeline()
    check("OK adds it to the timeline", any(t[1] == "helix" and t[2] == "ok" for t in tl), tl)
    hs = d.helices
    check("one helix, 5 turns of 4 mm on 10 mm", len(hs) == 1 and abs(hs[0]["length"] - 5 * math.hypot(math.pi * 10, 4)) < 1e-6,
          hs and hs[0]["length"])
    rows = cc.app.rows("browser:tree")
    check("the browser lists it under Construction", any(str(r.get("key", "")).startswith("helix:") for r in rows),
          [r.get("key") for r in rows])

    # A profile through the axis at its start, then Sweep with the helix clicked as the Path.
    s = d.sketch("prof", "XZ")
    s.rect((4.0, -0.6), (6.0, 0.6))
    cc.app.show("prof")
    cc.app.view("home")
    cc.app.fit()
    cc.app.wait(400)
    cc.app.command("sweep")
    cc.app.wait(400)
    click((5.5, 0, 0))   # the profile
    cc.app.mouse("click", 5, 5, widget="command:path")
    cc.app.wait(200)
    a = math.radians(100)
    click((5 * math.cos(a), 5 * math.sin(a), 4 * 100 / 360))   # a point on the helix
    path = text("command:path")
    check("the helix is picked as the path", path and path != "Select", path)
    cc.app.wait(2500)
    cc.app.screenshot(os.path.join(SHOTS, "helix_sweep_dialog.png"))
    cc.app.mouse("click", 5, 5, widget="command:ok")
    cc.app.wait(3000)
    tl = d.timeline()
    sw = [t for t in tl if t[1] == "sweep"]
    check("the sweep builds", sw and sw[0][2] == "ok", tl)
    if d.bodies:
        lo, hi = radial(d, d.bodies[0])
        check("every point keeps its distance from the axis (4..6)", abs(lo - 4) < 1e-4 and abs(hi - 6) < 1e-4, (lo, hi))
        check("its volume: the section's area round its centre, 5 turns",
              abs(d.bodies[0]["volume"] - 2.0 * 1.2 * 2 * math.pi * 5 * 5) < 1e-3 * 120, d.bodies[0]["volume"])
    check("the helix is hidden once swept along", not cc.app.visible("helix:" + hs[0]["id"]) if hs else False,
          (hs and hs[0]["id"], d._definition()["features"][-1]["data"].get("path")))

    # Edited again from the timeline: its values back, a new pitch, the sweep follows.
    index = [t[0] for t in d.timeline()].index(hs[0]["name"])
    cc.app.mouse("double", 20 + 30 * index, 18, widget="timeline")
    cc.app.wait(600)
    st = state()
    check("editing: titled Edit Helix, its values back", st.get("title") == "Edit Helix" and num(text("command:diameter")) == 10,
          (st.get("title"), text("command:diameter")))
    cc.app.set_widget("command:pitch", "5 mm")
    cc.app.wait(600)
    cc.app.mouse("click", 5, 5, widget="command:ok")
    cc.app.wait(3000)
    hs = d.helices
    check("the edit took", hs and abs(hs[0]["length"] - 4 * math.hypot(math.pi * 10, 5)) < 1e-6, hs and hs[0]["length"])
    check("the sweep followed", all(t[2] == "ok" for t in d.timeline()) and d.bodies and
          abs(d.bodies[0]["volume"] - 2.0 * 1.2 * 2 * math.pi * 5 * 4) < 1e-3 * 100, d.timeline())
    cc.app.screenshot(os.path.join(SHOTS, "helix_swept.png"))


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

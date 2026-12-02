"""Create > Gear: its dialog (Fusion's Spur Gear script's fields: Module, Number of Teeth, Pressure Angle, Gear Thickness,
Backlash, Root Fillet Radius, Hole Diameter; and Type: Spur / Helical / Internal / Internal Helical with Helix Angle,
Herringbone, Left Handed and Rim Diameter shown for those), previewed on XY at once, its thickness on an arrow up the plane's
normal, OK; the gear's sizes as built; edited again from the timeline, its values back and a new tooth count taken.
cleancad --no-recover --size 1400x900 --python <this>
"""
import json
import math
import os
import tempfile
import traceback

import cleancad as cc

SHOTS = os.environ.get("CLEANCAD_SHOTS") or os.path.join(tempfile.gettempdir(), "cleancad_gear_ui")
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


def run():
    d = cc.Design("gear_ui")
    cc.app.view("home")
    cc.app.wait(200)
    cc.app.command("gear")
    cc.app.wait(400)
    st = state()
    check("the dialog opens, titled Gear", st.get("title") == "Gear", st.get("title"))
    for f in ("command:type", "command:module", "command:number_of_teeth", "command:pressure_angle", "command:gear_thickness",
              "command:backlash", "command:root_fillet_radius", "command:hole_diameter"):
        check("field " + f, cc.app.visible_widget(f), f)
    check("a spur gear's dialog has no helix angle", not cc.app.visible_widget("command:helix_angle"))
    cc.app.set_widget("command:module", "1.5 mm")
    cc.app.set_widget("command:number_of_teeth", "18")
    cc.app.set_widget("command:gear_thickness", "8 mm")
    cc.app.set_widget("command:hole_diameter", "6 mm")
    cc.app.set_widget("command:root_fillet_radius", "0.5 mm")
    cc.app.wait(1500)
    st = state()
    check("previewed on XY before a plane is picked", st.get("previewing") is True, st.get("previewing"))
    fr = st.get("frame")
    check("its arrow stands on the plane, up its normal", fr is not None and abs(fr[5] - 1) < 1e-6 and abs(fr[2]) < 1e-6, fr)
    cc.app.set_widget("command:type", "Helical")
    cc.app.wait(300)
    check("Helical shows Helix Angle, Herringbone and Left Handed",
          all(cc.app.visible_widget(f) for f in ("command:helix_angle", "command:herringbone", "command:left_handed")))
    check("no rim for an external gear", not cc.app.visible_widget("command:rim_diameter"))
    cc.app.set_widget("command:helix_angle", "20 deg")
    cc.app.wait(2500)
    check("the helical gear previews", state().get("previewing") is True and not text("command:problem"), text("command:problem"))
    cc.app.screenshot(os.path.join(SHOTS, "gear_dialog.png"))
    cc.app.mouse("click", 5, 5, widget="command:ok")
    cc.app.wait(1500)
    tl = d.timeline()
    check("OK adds it to the timeline", any(t[1] == "gear" and t[2] == "ok" for t in tl), tl)
    g = d.gears[0] if d.gears else {}
    mt = 1.5 / math.cos(math.radians(20))
    check("its pitch diameter: 18 teeth of transverse module 1.5 / cos(20 deg)", abs(g.get("pitch_diameter", 0) - 18 * mt) < 1e-9, g)
    check("its tip: pitch + 2 modules", abs(g.get("tip_diameter", 0) - (18 * mt + 3)) < 1e-9, g)
    check("the root fillet as typed", abs(g.get("root_fillet", 0) - 0.5) < 1e-9, g)
    check("a lead, being helical", g.get("lead", 0) > 0, g)
    b = d.bodies[0] if d.bodies else {}
    check("8 mm thick, standing on XY", b and abs(b["bbox"][0][2]) < 1e-6 and abs(b["bbox"][1][2] - 8) < 1e-6, b and b["bbox"])
    fid = d._definition()["features"][-1]["id"]
    names = [f["names"][0] for f in d.topology(b["id"])["faces"]] if b else []
    check("the bore named", fid + ":gear/bore" in names, names[:6])
    cc.app.fit()
    cc.app.wait(400)
    cc.app.screenshot(os.path.join(SHOTS, "gear_built.png"))

    # Edited again from the timeline: titled Edit Gear, its values back (Helical, 18 teeth), 22 teeth taken.
    index = [t[0] for t in d.timeline()].index(g.get("name"))
    cc.app.mouse("double", 20 + 30 * index, 18, widget="timeline")
    cc.app.wait(800)
    st = state()
    check("editing: titled Edit Gear, its values back",
          st.get("title") == "Edit Gear" and num(text("command:number_of_teeth")) == 18 and text("command:type") == "Helical",
          (st.get("title"), text("command:number_of_teeth"), text("command:type")))
    cc.app.set_widget("command:number_of_teeth", "22")
    cc.app.wait(1500)
    cc.app.mouse("click", 5, 5, widget="command:ok")
    cc.app.wait(1500)
    g = d.gears[0] if d.gears else {}
    check("the edit took: 22 teeth", g.get("teeth") == 22 and abs(g.get("pitch_diameter", 0) - 22 * mt) < 1e-9, g)
    check("still all built", all(t[2] == "ok" for t in d.timeline()), d.timeline())
    names = [f["names"][0] for f in d.topology(d.bodies[0]["id"])["faces"]] if d.bodies else []
    check("the bore keeps its name through it", fid + ":gear/bore" in names)

    # An internal gear from the dialog: Rim Diameter shown, no helix angle.
    cc.app.command("gear")
    cc.app.wait(400)
    cc.app.set_widget("command:type", "Internal")
    cc.app.wait(300)
    check("Internal shows Rim Diameter, no helix angle",
          cc.app.visible_widget("command:rim_diameter") and not cc.app.visible_widget("command:helix_angle"))
    cc.app.set_widget("command:center_x", "120 mm")
    cc.app.set_widget("command:number_of_teeth", "40")
    cc.app.set_widget("command:module", "1 mm")
    cc.app.set_widget("command:rim_diameter", "56 mm")
    cc.app.set_widget("command:root_fillet_radius", "0.3 mm")
    cc.app.wait(1500)
    cc.app.mouse("click", 5, 5, widget="command:ok")
    cc.app.wait(1500)
    ring = [x for x in d.gears if x.get("teeth") == 40]
    check("the internal gear builds: its tips inside its pitch circle",
          ring and abs(ring[0]["tip_diameter"] - 38) < 1e-9 and abs(ring[0]["root_diameter"] - 42.5) < 1e-9, ring)
    check("all built", all(t[2] == "ok" for t in d.timeline()), d.timeline())
    cc.app.fit()
    cc.app.wait(400)
    cc.app.screenshot(os.path.join(SHOTS, "gear_internal.png"))


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

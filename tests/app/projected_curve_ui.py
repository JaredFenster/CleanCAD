"""Projected Curve through the real dialog, browser picks, preview, edit, undo and sweep path selection."""
import json
import math
import os
import traceback

import cleancad as cc

checks = {}


def check(label, condition, detail=None):
    checks[label] = bool(condition)
    print("CHECK", label, "ok" if condition else "FAILED", "" if condition else str(detail), flush=True)


def state():
    return cc.app.ui_state().get("feature_dialog") or {}


def button(name):
    cc.app.mouse("click", 5, 5, widget="command:" + name)
    cc.app.wait(200)


def click(point):
    x, y = cc.app.project(point)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(300)


def choose_sketch(s, field):
    button(field)
    cc.app.expand_row("browser:tree", "sketches")
    cc.app.click_row("browser:tree", "sketch:" + s.id)
    cc.app.wait(350)


def run():
    d = cc.Design("Projected Curve UI")
    a = d.sketch("Plan", "XY")
    a.line((0, 0), (20, 12))
    b = d.sketch("Elevation", "XZ")
    b.line((0, 0), (20, 8))
    cc.app.view("home")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.command("projected_curve")
    cc.app.wait(300)
    check("dialog opens", state().get("title") == "Projected Curve", state())
    cc.app.set_widget("command:projection_type", "Sketch on Sketch")
    choose_sketch(a, "source_sketch")
    choose_sketch(b, "second_sketch")
    cc.app.wait(1200)
    check("both sketch picks recorded", all(cc.app.widget_text("command:" + k) not in ("", "Select") for k in ("source_sketch", "second_sketch")), state())
    check("3D curve previews", state().get("previewing") is True, state())
    check("faces controls hidden", not cc.app.visible_widget("command:projection_faces"))
    shots = os.environ.get("CLEANCAD_SHOTS", ".")
    cc.app.screenshot(os.path.join(shots, "projected_curve_preview.png"))
    button("ok")
    cc.app.wait(700)
    check("curve committed", len(d.projected_curves) == 1 and not d.errors, d.errors)
    curve = d.projected_curves[0]
    check("spatial length correct", abs(curve["length"] - math.sqrt(20**2 + 12**2 + 8**2)) < 1e-5, curve)
    rows = cc.app.rows("browser:tree")
    check("construction browser row", any(r.get("key") == "projected_curve:" + curve["id"] for r in rows), rows)
    cc.app.hide(curve["name"])
    check("hide by feature name", not cc.app.visible(curve["name"]))
    cc.app.show(curve["name"])
    check("show by feature name", cc.app.visible(curve["name"]))

    index = [t[0] for t in d.timeline()].index(curve["name"])
    cc.app.mouse("double", 20 + 30 * index, 18, widget="timeline")
    cc.app.wait(600)
    check("timeline edit restores mode", state().get("title") == "Edit Projected Curve" and state().get("values", {}).get("mode") == "sketches", state())
    button("ok")
    cc.app.wait(500)
    check("unchanged edit preserves geometry", not d.errors and abs(d.projected_curves[0]["length"] - curve["length"]) < 1e-6)

    cc.app.command("pipe")
    cc.app.wait(300)
    button("path")
    click((10, 6, 4))
    check("curve picked as pipe path", cc.app.widget_text("command:path") not in ("", "Select"), state())
    cc.app.set_widget("command:diameter", "1 mm")
    cc.app.wait(900)
    button("ok")
    cc.app.wait(800)
    check("downstream pipe builds", len(d.bodies) == 1 and not d.errors, d.errors)
    check("consumed curve hidden", not cc.app.visible(curve["name"]))
    d.undo()
    cc.app.wait(300)
    check("undo restores curve visibility", not d.bodies and cc.app.visible(curve["name"]))

    d = cc.Design("Face projection UI")
    d.box("Plate", length=20, width=20, height=5)
    s = d.sketch("Across", "XY")
    s.line((-8, 0), (8, 0))
    elevation = d.sketch("Elevation", "XZ")
    elevation.line((-8, 1), (8, 1))
    cc.app.hide(elevation)
    cc.app.view("home")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.command("projected_curve")
    cc.app.wait(300)
    choose_sketch(s, "source_sketch")
    button("projection_faces")
    click((0, 2, 5))
    cc.app.wait(1200)
    check("face projection previews", state().get("previewing") is True, state())
    check("face controls visible", cc.app.visible_widget("command:reverse_projection") and cc.app.visible_widget("command:both_directions"))
    cc.app.screenshot(os.path.join(shots, "projected_curve_face.png"))
    button("ok")
    cc.app.wait(700)
    check("face curve committed", not d.errors and len(d.projected_curves) == 1, d.errors)
    check("face curve at top face", all(abs(p[2] - 5) < 1e-6 for p in d.projected_curves[0]["curves"][0]["points"]))
    check("solid unchanged", abs(d.volume() - 2000) < 1e-6)
    index = len(d.timeline()) - 1
    cc.app.mouse("double", 20 + 30 * index, 18, widget="timeline")
    cc.app.wait(500)
    cc.app.set_widget("command:projection_type", "Sketch on Sketch")
    choose_sketch(elevation, "second_sketch")
    cc.app.wait(800)
    button("ok")
    cc.app.wait(600)
    data = d._definition()["features"][-1]["data"]
    check("editing can switch projection type", not d.errors and data.get("mode") == "sketches", d.errors)
    check("switch removes inactive face inputs", not any(data.get(k) for k in ("faces", "direction", "reverse", "both_directions")), data)
    check("switched curve follows second sketch", all(abs(p[2] - 1) < 1e-6 for p in d.projected_curves[0]["curves"][0]["points"]))


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to end"] = False

print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": all(checks.values())}), flush=True)
cc.app.quit()

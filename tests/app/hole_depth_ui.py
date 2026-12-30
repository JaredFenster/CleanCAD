"""Hole depth picked from the viewport, changed numerically, and edited to To Next."""
import json
import math
import traceback

import cleancad as cc


checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if ok else ascii(detail)[:450], flush=True)


def state():
    return cc.app.ui_state().get("feature_dialog") or {}


def click(point):
    x, y = cc.app.project(point)
    cc.app.mouse("move", x, y)
    cc.app.wait(70)
    cc.app.mouse("click", x, y)
    cc.app.wait(650)


def field(name):
    cc.app.mouse("click", 6, 6, widget="command:" + name)
    cc.app.wait(120)


def hole(d):
    return next((f["data"] for f in d._definition()["features"] if f["type"] == "hole"), {})


def run():
    d = cc.Design("Stepped block")
    s = d.sketch("Block", "XY")
    s.rect((0, 0), (30, 30))
    d.extrude("Tall", s, 20)
    s = d.sketch("Step", "XY")
    s.rect((30, 0), (60, 30))
    d.extrude("Low", s, 8, op="join")
    base = d.volume()
    cc.app.view("top")
    cc.app.fit()
    cc.app.wait(400)
    cc.app.command("hole")
    cc.app.wait(400)
    click((12, 12, 20))
    place = state().get("hole_place")
    check("initial click places the hole", place and abs(place[2] - 20) < 1e-3, place)
    cc.app.key("Shift+N")
    cc.app.wait(350)
    check("Shift+N selects To Next", state().get("values", {}).get("extent") == "next", state().get("values"))
    cc.app.key("Shift+D")
    cc.app.wait(350)
    check("Shift+D restores Distance", cc.app.visible_widget("command:depth"))
    field("depth")
    check("clicking Depth starts picking", state().get("active_field") == "to", state().get("active_field"))
    cc.app.set_widget("command:depth", "7 mm")
    cc.app.wait(400)
    check("typing restores placement", state().get("active_field") == "_facepts", state().get("active_field"))
    field("depth")
    click((45, 16, 8))
    check("the picked face becomes the depth target", cc.app.visible_widget("command:depth_target")
          and "Face" in cc.app.widget_text("command:depth_target"), state().get("active_field"))
    check("depth pick leaves placement intact", place and state().get("hole_place") == place, state().get("hole_place"))
    check("depth and tip controls hidden", not cc.app.visible_widget("command:depth")
          and not cc.app.visible_widget("command:drill_point"))
    cc.app.key("Return")
    cc.app.wait(1200)
    data = hole(d)
    check("stored a face reference", data.get("extent") == "to" and "face" in data.get("to", {}) and "depth" not in data, data)
    check("drilled exactly to the step", abs(base - d.volume() - math.pi * 9 * 12) < 1e-4, (base, d.volume(), d.errors))
    cc.app.mouse("double", 20 + 30 * (len(d.timeline()) - 1), 18, widget="timeline")
    cc.app.wait(900)
    check("editing restores the target", cc.app.visible_widget("command:depth_target")
          and "Face" in cc.app.widget_text("command:depth_target"), state().get("pick_fields"))
    cc.app.set_widget("command:extents", "To Next")
    cc.app.wait(750)
    check("To Next needs no depth selection", not cc.app.visible_widget("command:depth_target")
          and not cc.app.visible_widget("command:depth"))
    cc.app.key("Return")
    cc.app.wait(1200)
    data = hole(d)
    check("converted to To Next", data.get("extent") == "next" and "to" not in data, data)
    check("drilled through first wall", abs(base - d.volume() - math.pi * 9 * 20) < 1e-4, (base, d.volume(), d.errors))
    cc.app.command("hole")
    cc.app.wait(450)
    click((21, 21, 20))
    cc.app.set_widget("command:extents", "To Object")
    cc.app.wait(300)
    check("direct To Object takes the next pick", state().get("active_field") == "to")
    click((60, 0, 8))
    cc.app.key("Return")
    cc.app.wait(1000)
    holes = [f["data"] for f in d._definition()["features"] if f["type"] == "hole"]
    check("corner sets the second depth", len(holes) == 2 and "vertex" in holes[-1].get("to", {}), holes[-1:])
    check("second hole to vertex height", abs(base - d.volume() - math.pi * 9 * 32) < 1e-4, (base, d.volume(), d.errors))


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v],
                              "ok": all(checks.values())}), flush=True)
cc.app.quit()

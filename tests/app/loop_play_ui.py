'CleanCAD regression coverage.'
import math
import os
import sys
import traceback

import cleancad as cc

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
try:
    import pytest  # noqa: F401  (the helpers' module imports it; the app's Python may not have it)
except ImportError:
    import types
    sys.modules["pytest"] = types.ModuleType("pytest")
from test_joint_loops import four_bar, pin_gap  # noqa: E402

checks = []
failed = []


def check(name, ok, detail=""):
    checks.append(name)
    print("CHECK", name, bool(ok), "" if ok else detail, flush=True)
    if not ok:
        failed.append({"check": name, "detail": str(detail)})


def worst_gap(d):
    rows = [j for j in d.joints if j["in_loop"]]
    return max([j.get("gap", 0) for j in rows] or [0]), max([math.radians(j.get("angle_gap", 0)) for j in rows] or [0])


try:
    d = cc.Design("loop play")
    p = four_bar(d)
    cc.app.fit()
    cc.app.wait(200)
    stats = cc.app.play("J1", from_=0, to=360, duration=1.0)
    print("PLAY", stats, flush=True)
    check("a full turn: no frame stuck", stats["done"] and stats["stuck"] == 0, stats)
    check("the view has the solver's poses", stats.get("scene_matches_solver", True), stats)
    g, a = worst_gap(d)
    check("every loop joint holds when it ends", g < 1e-6 and a < 1e-6 and pin_gap(d, p) < 1e-6, (g, a, pin_gap(d, p)))
    check("it ended where it was played to", abs(math.remainder(math.radians(d.joint_value("J1")) - 2 * math.pi, 2 * math.pi)) < 1e-6,
          d.joint_value("J1"))
    d.revert_position()
    cc.app.wait(100)

    d.edit("J3", limits={"rotation": ("-6 deg", "6 deg")})
    cc.app.wait(200)
    stats = cc.app.play("J1", from_=0, to=200, duration=1.0)
    print("PLAY LIMITED", stats, flush=True)
    check("held at the rocker's limit: limited frames", stats["limited"] > 0 and stats["stuck"] == 0, stats)
    check("the rocker never past it", -6 - 1e-6 <= d.joint_value("J3") <= 6 + 1e-6, d.joint_value("J3"))
    g, a = worst_gap(d)
    check("and the loop closed there", g < 1e-6 and a < 1e-6, (g, a))
    d.revert_position()
    cc.app.wait(100)

    e = cc.Design("double rocker")
    q = four_bar(e, a=100, b=60, c=100, ground=130, angle=0.5)
    cc.app.wait(200)
    stats = cc.app.play("J1", from_=0, to=180, duration=1.0)
    print("PLAY STUCK", stats, flush=True)
    said = cc.app.widget_text("prompt:text")
    check("past the dead point: frames stuck", stats["stuck"] > 0, stats)
    check("the status line names the loop", "J4" in said and "loop" in said, said)
    g, a = worst_gap(e)
    check("closed where it stopped", g < 1e-6 and a < 1e-6 and pin_gap(e, q) < 1e-6, (g, a))
    e.revert_position()
    cc.app.wait(100)

    cc.app.command("drive_joints")
    cc.app.wait(100)
    cc.app.set_widget("drive:joint", "J1")
    cc.app.set_widget("drive:value", "180 deg")
    cc.app.key("Return", widget="drive:value")
    cc.app.wait(200)
    readout = cc.app.widget_text("drive:status")
    check("Drive Joints says the loop can't follow", "J4" in readout and "loop" in readout, readout)
    cc.app.key("Escape")
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
print("RESULT", {"checks": len(checks), "failed": failed, "ok": not failed})
cc.app.quit()

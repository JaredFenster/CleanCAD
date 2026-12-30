"""Right-click choices stay in effect through dimension preview and placement."""
import json
import math
import traceback

import cleancad as cc

checks = {}
menu = "sketch:dimension_menu"


def check(name, result, detail=None):
    checks[name] = bool(result)
    print("CHECK", name, bool(result), "" if result else str(detail)[:400], flush=True)


def state():
    return cc.app.ui_state()["sketch_editor"]


def move(x, y):
    pixel = cc.app.project((x, y, 0))
    cc.app.mouse("move", *pixel)
    cc.app.wait(30)
    return pixel


def click(x, y):
    cc.app.mouse("click", *move(x, y))
    cc.app.wait(60)


def choose(x, y, action):
    before = state()["picked_ids"]
    cc.app.mouse("click", *move(x, y), button="right")
    cc.app.wait(40)
    cc.app.mouse("trigger", 0, 0, button=action, widget=menu)
    cc.app.wait(40)
    after = state()
    check(f"{len(checks)} {action} keeps picks", after["tool_on"] and after["picked_ids"] == before,
          after["picked_ids"])


def orientation(x, y):
    move(x, y)
    return (state()["dimension_preview"] or {}).get("orient")


def place(x, y, value):
    click(x, y)
    cc.app.type(str(value))
    cc.app.key("Return")
    cc.app.wait(160)
    return s._data()["dimensions"][-1]


try:
    d = cc.Design("Dimension placement")
    s = d.sketch("Measures", "XY")
    line = s.line((-34, 7), (-10, 25))
    a, b = s.point((5, -18)), s.point((29, 0))
    base = s.line((-32, -24), (-8, -24))
    p = s.point((-12, -11))
    s.point((-55, -45))
    s.point((55, 45))
    s.circle((39, 25), r=4)
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.wait(500)
    cc.app.sketch_tool("dimension")

    # Lock the axis even when the cursor already suggests that same axis.
    click(-22, 16)
    check("line automatic horizontal", orientation(-10, 36) == "horizontal")
    choose(-10, 36, "Horizontal")
    check("horizontal lock", orientation(1, 25) == "horizontal")
    choose(1, 25, "Vertical")
    check("vertical lock", orientation(-10, 36) == "vertical")
    choose(-10, 36, "Automatic")
    check("automatic restored", orientation(1, 25) == "vertical" and orientation(-22, 24) == "aligned")
    choose(-22, 24, "Aligned")
    check("aligned lock", orientation(-10, 36) == "aligned")
    dim = place(-10, 36, 32)
    check("aligned length drives line", dim["refs"] == [str(line)] and not dim.get("orient") and
          abs(math.dist(s.points[line.p0], s.points[line.p1]) - 32) < 1e-5, dim)

    click(5, -18)
    click(29, 0)
    check("new dimension automatic", orientation(17, 10) == "horizontal")
    choose(17, 10, "Vertical")
    check("two points stay vertical", orientation(17, 10) == "vertical")
    dim = place(17, 10, 21)
    check("vertical drives points", dim.get("orient") == "vertical" and
          abs(abs(s.points[a][1] - s.points[b][1]) - 21) < 1e-5, dim)

    choose(8, -32, "Horizontal")
    click(-12, -11)
    click(-20, -24)
    choose(-25, -18, "Midpoint")
    check("direction chosen before picks", orientation(-25, -18) == "horizontal")
    dim = place(-25, -18, 9)
    middle = (s.points[base.p0][0] + s.points[base.p1][0]) / 2
    check("horizontal drives midpoint", dim.get("midpoint") and dim.get("orient") == "horizontal" and
          abs(abs(s.points[p][0] - middle) - 9) < 1e-5, dim)

    click(*s.points[a])
    choose(6, -33, "Vertical")
    click(*s.points[b])
    check("lock after first point", orientation(16, 10) == "vertical")
    cc.app.key("Escape")
    click(*s.points[a])
    click(*s.points[b])
    check("escape resets lock", orientation(16, 10) == "horizontal")
    cc.app.key("Escape")
    cc.app.sketch_tool("select")
    cc.app.finish_sketch()
except Exception:
    traceback.print_exc()
    checks["completed"] = False

print("RESULT", json.dumps({"ok": all(checks.values()), "checks": len(checks),
                            "failed": [k for k,v in checks.items() if not v]}))
cc.app.quit()

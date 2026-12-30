"""Line tool angles are directed from +X, regardless of the cursor quadrant."""
import json
import math
import os
from pathlib import Path
import traceback
import cleancad as cc

checks = {}


def check(label, ok, detail):
    checks[label] = bool(ok)
    print("CHECK", label, bool(ok), "" if ok else detail, flush=True)


def mouse(action, x, y):
    cc.app.mouse(action, *cc.app.project((x, y, 0)))


def direction(sketch, line):
    a, b = (sketch.points[line[k]] for k in ("p0", "p1"))
    return math.degrees(math.atan2(b[1]-a[1], b[0]-a[0]))


try:
    d = cc.Design("Bearings")
    s = d.sketch("Angles", "XY")
    s.point((-55, -45))
    s.point((55, 45))
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.wait(530)
    tests = [("line", -45, (-31, -7)), ("line", -135, (31, -18)),
             ("midpoint_line", -45, (-31, 15)), ("midpoint_line", -120, (28, 20)),
             ("line", 135, (30, -10)), ("line", -1, (30, -5)), ("line", -90, (30, 5)),
             ("line", -180, (-30, -8)), ("line", 315, (30, -10))]
    for i, (tool, angle, cursor) in enumerate(tests):
        cc.app.sketch_tool(tool)
        mouse("click", 0, 0)
        mouse("move", *cursor)
        cc.app.wait(70)
        cc.app.type("20")
        cc.app.key("Tab")
        cc.app.type(str(angle))
        cc.app.key("Return")
        cc.app.wait(140)
        lines = [c for c in s.curves if c["type"] == "line"]
        actual = direction(s, lines[-1]) if lines else 999
        checks_at = [k for k in s.dimensions if k["type"] == "angle" and not k["driven"]]
        label = f"{i} {tool} at {angle} degrees"
        check(label, len(lines) == 1 and abs(math.remainder(actual-angle, 360)) < 1e-5 and
              len(checks_at) == 1 and s.status()["solved"], (actual, s.dimensions))
        cc.app.sketch_tool("select")
        if i != len(tests)-1:
            d.undo()
            cc.app.wait(120)

    # Copy the last directed line (315 degrees) and place it elsewhere.
    mouse("move", 7.071, -7.071)
    mouse("click", 7.071, -7.071)
    cc.app.key("Ctrl+C")
    cc.app.key("Ctrl+V")
    mouse("move", -25, 22)
    mouse("click", -25, 22)
    cc.app.wait(250)
    check("paste preserves local X axis angle", len(s.curves) == 2 and len(s.dimensions) == 4 and
          abs(direction(s, s.curves[-1]) + 45) < 1e-6, s._data())
    cc.app.finish_sketch()
    cc.app.wait(180)
    size = checks_at[0]["id"]
    s.set_dimension(size, "-45 deg")
    file = Path(os.environ["CLEANCAD_SHOTS"]) / "Signed.ccd"
    d.save(str(file))
    loaded = cc.open(str(file), show=False).sketch_of("Angles")
    actual = direction(loaded, loaded.curves[0])
    check("clockwise direction after edit and reopen", abs(actual + 45) < 1e-6, actual)
except Exception:
    traceback.print_exc()
    checks["completed"] = False
print("RESULT "+json.dumps(dict(ok=all(checks.values()), checks=len(checks), failed=[k for k,v in checks.items() if not v])))
cc.app.quit()

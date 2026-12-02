'CleanCAD regression coverage.'
import json
import traceback

import cleancad as cc

checks = {}
info = {}


def at(u, v):
    return cc.app.project((u, v, 0.0))


def cons(s):
    return s._data().get("constraints", [])


try:
    d = cc.Design("reach")
    s = d.sketch("s", "XY")
    L = s.line((-40, 0), (40, 0))
    A = s.arc((0, 40), (20, 40), (0, 60))   # centre (0, 40), r 20, 0 to 90 degrees
    C = s.circle((50, 50), r=10)
    for dim in s.dimensions:
        s.delete(dim["id"])
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.command("snap_to_grid")   # (grid snap off, as UI tests have it)
    cc.app.wait(300)
    x0, _ = at(0, 0)
    x1, _ = at(10, 0)
    ppm = abs(x1 - x0) / 10
    info["px_per_mm"] = ppm

    def end_on(start, end, normal, px, drag=False):
        """A line from `start` ended `px` pixels off the curve at `end`, along `normal`: the constraints it made."""
        before = {k["id"] for k in cons(s)}
        cc.app.sketch_tool("line")
        cc.app.wait(150)
        eu, ev = end[0] + normal[0] * px / ppm, end[1] + normal[1] * px / ppm
        x, y = at(*start)
        cc.app.mouse("move", x, y)
        cc.app.wait(60)
        if drag:
            cc.app.mouse("press", x, y)
            for t in (0.3, 0.6, 0.9, 1.0):
                cc.app.mouse("drag", *at(start[0] + (eu - start[0]) * t, start[1] + (ev - start[1]) * t))
                cc.app.wait(40)
            cc.app.mouse("release", *at(eu, ev))
        else:
            cc.app.mouse("click", x, y)
            cc.app.wait(120)
            cc.app.mouse("move", *at(eu, ev))
            cc.app.wait(80)
            cc.app.mouse("click", *at(eu, ev))
        cc.app.wait(150)
        cc.app.key("Escape")
        cc.app.wait(100)
        cc.app.key("Escape")
        cc.app.wait(100)
        return [(k["type"], k["refs"]) for k in cons(s) if k["id"] not in before]

    def on(made, curve):
        return any(t == "coincident" and str(curve) in refs for t, refs in made)

    r2 = 0.70710678
    checks["line, clicked 8 px off: on it"] = on(end_on((-20, -30), (10, 0), (0, 1), 8), L)
    checks["line, let go 8 px off (drag): on it"] = on(end_on((30, -30), (-15, 0), (0, 1), 8, drag=True), L)
    checks["arc, clicked 8 px outside: on it"] = on(end_on((-30, 30), (20 * r2, 40 + 20 * r2), (r2, r2), 8), A)
    checks["arc, 8 px inside: on it"] = on(end_on((-30, 80), (20 * 0.966, 40 + 20 * 0.259), (-0.966, -0.259), 8), A)
    checks["circle, 8 px outside: on it"] = on(end_on((20, 80), (40, 50), (-1, 0), 8), C)
    checks["line, 14 px off: not on it"] = not on(end_on((-30, -40), (-25, 0), (0, -1), 14), L)
except Exception:
    checks["script"] = False
    info["error"] = traceback.format_exc()
    traceback.print_exc()
for k, v in checks.items():
    print("CHECK", k, v)
print("RESULT", json.dumps({"checks": checks, "info": info, "ok": all(checks.values())}))
cc.app.quit()

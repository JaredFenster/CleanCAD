"""A spline's fit points and handles dimensioned with the Dimension tool, in the window. cleancad --no-recover --size 1400x900 --python <this>"""
import json
import math
import traceback

import cleancad as cc

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), str(detail)))
    if not ok:
        print("FAILED", name, detail, flush=True)


def main():
    d = cc.Design("splines")
    s = d.sketch("sk", "XY")
    sp = s.fit_spline((0, 0), (20, 10), (40, 0), start_handle=(5, 8), end_handle=(35, 8))
    points = [str(p) for p in sp.points]
    handles = [k for k in s.points if k != "O" and k not in points]
    print("points", points, "handles", handles, flush=True)
    cc.app.edit_sketch(s)
    cc.app.wait(200)
    cc.app.view("top")
    cc.app.fit()
    cc.app.wait(200)

    def dimension(a, b, place, value):
        """The Dimension tool: click a, click b, click where the value goes, type it."""
        before = len(s.dimensions)
        cc.app.sketch_tool("dimension")
        for p in (a, b, place):
            x, y = cc.app.project((p[0], p[1], 0))
            cc.app.mouse("move", x, y)
            cc.app.wait(30)
            cc.app.mouse("click", x, y)
            cc.app.wait(80)
        cc.app.type(value)
        cc.app.key("Return")
        cc.app.wait(150)
        cc.app.key("Escape")
        cc.app.wait(50)
        return len(s.dimensions) - before

    # A fit point, measured from the origin.
    middle = s.points[points[1]]
    added = dimension((0, 0), middle, (10, -20), "24 mm")
    check("a dimension on a fit point", added == 1, s.dimensions)
    if added == 1:
        # (The value placed below the two points: a horizontal dimension, as Fusion's.)
        check("it drives the point", abs(s.points[points[1]][0] - 24) < 1e-6, s.points[points[1]])
    # A handle, measured from the origin.
    handle = s.points[handles[0]]
    added = dimension((0, 0), handle, (-20, 15), "11 mm")
    check("a dimension on a handle", added == 1, s.dimensions)
    if added == 1:
        check("it drives the handle", abs(math.hypot(*s.points[handles[0]][:2]) - 11) < 1e-6, s.points[handles[0]])
    check("still solved", s.status()["solved"], s.status())
    cc.app.finish_sketch()
    cc.app.wait(100)


try:
    main()
except Exception:
    traceback.print_exc()
    check("ran through", False, traceback.format_exc()[-500:])
ok = all(r[1] for r in results)
print("RESULT", json.dumps({"passed": sum(1 for r in results if r[1]), "total": len(results), "ok": ok}), flush=True)
cc.app.quit()

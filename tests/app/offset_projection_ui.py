'CleanCAD regression coverage.'
import json
import traceback

import cleancad as cc

checks = {}
info = {}
try:
    d = cc.Design("offset_projection")
    b = d.sketch("b", "XY")
    b.rect((0, 0), (40, 30))
    d.extrude("E", b, 10)
    body = d.bodies[0]["id"]
    s = d.sketch("s", "XY")
    s.project(body, face=d.faces().normal("+Z").max("Z").first)
    before = {c["id"] for c in s.curves}
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.wait(400)
    cc.app.sketch_tool("offset")
    cc.app.wait(300)
    x, y = cc.app.project((20, 0, 0))
    cc.app.mouse("move", x, y)
    cc.app.wait(80)
    cc.app.mouse("click", x, y)
    cc.app.wait(250)
    status = cc.app.widget_text("prompt:text")
    info["status_after_pick"] = status
    checks["the projection lines picked without an error"] = "no curve" not in status
    cc.app.type("3")
    cc.app.wait(200)
    status = cc.app.widget_text("prompt:text")
    checks["previewed without an error"] = "no curve" not in status
    cc.app.key("Return")
    cc.app.wait(600)
    added = [c for c in s.curves if c["id"] not in before and not c.get("projected")]
    info["added"] = [(c["id"], c["type"]) for c in added]
    checks["four offset lines made"] = len(added) == 4 and all(c["type"] == "line" for c in added)
    pts = s.points
    xs, ys = [], []
    for c in added:
        for k in ("p0", "p1"):
            p = pts.get(c[k]) if isinstance(pts, dict) else None
            if p:
                xs.append(p[0])
                ys.append(p[1])
    info["box"] = [min(xs, default=None), min(ys, default=None), max(xs, default=None), max(ys, default=None)]
    checks["3 mm outside the 40 x 30 outline"] = bool(xs) and abs(min(xs) + 3) < 1e-6 and abs(max(xs) - 43) < 1e-6 and \
        abs(min(ys) + 3) < 1e-6 and abs(max(ys) - 33) < 1e-6
    checks["the sketch solves"] = s.status().get("solved") is True
except Exception:
    checks["script"] = False
    info["error"] = traceback.format_exc()
    traceback.print_exc()
for k, v in checks.items():
    print("CHECK", k, v)
print("RESULT", json.dumps({"checks": checks, "info": info, "ok": all(checks.values())}))
cc.app.quit()

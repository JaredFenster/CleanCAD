"""A new design's first extrude, as drawn: Extrude from the sketch frames the profile and its depth (turned three quarters
on), and OK leaves the camera where it is. Before, the first body made the view fit itself to it: the camera jumped and the
body looked another size than it was drawn.
"""
import json
import traceback

import cleancad as cc

failed = []
try:
    d = cc.Design("First")
    s = d.sketch("s", "XY")
    cc.app.edit_sketch(s); cc.app.wait(300)
    cc.app.key("R")
    for p in ((-20, -10, 0), (20, 10, 0)):
        x, y = cc.app.project(p); cc.app.mouse("move", x, y); cc.app.mouse("click", x, y); cc.app.wait(100)
    cc.app.key("Escape")
    small = cc.app.project((20, 10, 0)), cc.app.project((-20, -10, 0))
    cc.app.command("extrude"); cc.app.wait(800)
    before = cc.app.project((20, 10, 0)), cc.app.project((-20, -10, 0))
    span = lambda ab: abs(ab[0][0] - ab[1][0]) + abs(ab[0][1] - ab[1][1])
    if not span(before) > 1.5 * span(small):
        failed.append({"check": "framed: the small sketch brought up", "small": small, "framed": before})
    cc.app.key("Return"); cc.app.wait(1000)
    after = cc.app.project((20, 10, 0)), cc.app.project((-20, -10, 0))
    if max(abs(a - b) for p, q in zip(before, after) for a, b in zip(p, q)) > 0.5:
        failed.append({"check": "OK leaves the camera", "before": before, "after": after})
    if not d.bodies:
        failed.append({"check": "extruded"})
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
print("RESULT", json.dumps({"checks": 3, "failed": failed, "ok": not failed}, default=str))
cc.app.quit()

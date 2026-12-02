"""A real view pick passed by the embedded script to an earlier feature stays on the picked face."""
import json
import traceback

import cleancad as cc

checks = {}
try:
    d = cc.Design("Script reference history")
    s = d.sketch("BaseSketch", "XY")
    s.rect_center((0, 0), 80, 60)
    d.extrude("Base", s, 10)
    with d.batch():
        for i in range(12):
            d.cylinder("Cut%d" % i, diameter=4, height=6, center=(-30 + 12 * (i % 6), -14 + 28 * (i // 6)), op="cut")
    cc.app.view("top")
    cc.app.fit()
    cc.app.wait(200)
    x, y = cc.app.project((3, 1, 10))
    cc.app.mouse("click", x, y)
    picked = cc.app.selection()
    checks["picked top face in window"] = bool(picked) and picked[0]["kind"] == "face"
    expected = d.ref(picked[0])
    attached = d.sketch("Attached", picked[0], after="Base")
    attached.circle((0, 0), d=2)
    checks["preserved selection identity"] = d._feature(attached.id)["data"]["plane"] == expected
    checks["attached to top"] = abs(attached.frame["origin"][2] - 10) < 1e-7 and attached.frame["normal"][2] > .99
    d.edit("Base", distance=15)
    checks["follows edited top"] = abs(attached.frame["origin"][2] - 15) < 1e-7
    d.undo()
    checks["undo"] = abs(attached.frame["origin"][2] - 10) < 1e-7
    d.redo()
    checks["redo"] = abs(attached.frame["origin"][2] - 15) < 1e-7
    checks["no feature errors"] = not d.errors
except Exception:
    traceback.print_exc()
    checks["exception"] = False
print("RESULT", json.dumps({"ok": all(checks.values()), "checks": checks}))
cc.app.quit()

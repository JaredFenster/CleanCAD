"""Independent feature reuse through live script-thread edits, saved state, and undo."""
import json
import os
import traceback

import cleancad as cc

checks = {}
try:
    d = cc.Design("Independent live edits")
    d.param("width", "12 mm")
    d.box("First", length=10, width=8, height=3, center=(-30, 0))
    for i in range(8):
        s = d.sketch("S%d" % i, "XY")
        with s.batch():
            s.rect_center((i * 25, 0), "width" if i == 0 else 12, 10)
            s.circle((i * 25, 0), d=4)
        d.extrude("E%d" % i, s, 4)
    cc.app.view("iso")
    cc.app.fit()
    original = d.volume()
    with d.batch("Resize first solid", strict=True) as b:
        d.edit("First", height=7)
    checks["only changed solid built"] = b.report["features_built"] == 1 and b.report["features_carried"] == 16
    checks["geometry"] = len(d.bodies) == 9 and abs(d.volume() - original - 320) < 1e-6
    d.undo()
    checks["undo"] = abs(d.volume() - original) < 1e-6
    d.redo()
    checks["redo"] = abs(d.volume() - original - 320) < 1e-6
    with d.batch("Resize one sketch", strict=True) as b:
        d.set(width=16)
    checks["only dependent branch built"] = b.report["features_built"] == 2
    checks["parameter geometry"] = abs(d.volume() - original - 320 - 160) < 1e-6
    path = os.path.join(os.environ.get("CLEANCAD_SHOTS", os.getcwd()), "independent.ccd")
    d.save(path)
    loaded = cc.open(path)
    loaded.info()
    with loaded.batch(strict=True) as b:
        loaded.edit("First", height=9)
    checks["saved outputs reused"] = b.report["features_built"] == 1 and b.report["features_carried"] == 16
    checks["saved geometry"] = abs(loaded.volume() - original - 640) < 1e-6
    checks["no errors"] = not loaded.errors
    cc.app.wait(100)
except Exception:
    traceback.print_exc()
    checks["exception"] = False
print("RESULT", json.dumps({"ok": all(checks.values()), "checks": checks}))
cc.app.quit()

"""Enter in one of a dialog's own fields (the Joint dialog's Angle) commits once, and the app lives.

The field's returnPressed accepted, and the key it passed on reached the panel, which accepted again: a second OK ran while
the first one's end (queued) deleted the dialog under it, and the app crashed (Windows: abort, Linux: a segfault).
"""
import traceback

import cleancad as cc

checks = []


def check(name, ok, detail=""):
    checks.append(name)
    if not ok:
        failed.append({"check": name, "detail": str(detail)})


failed = []
try:
    d = cc.Design("JointEnter")
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), 20, 20)
    d.extrude("E", s, 8, op="component")
    q = d.occurrences[0]["path"]
    d.move_occurrence(q, x=30, y=10, z=10)
    cc.app.show("origin"); cc.app.view("iso"); cc.app.fit(); cc.app.hide("origin"); cc.app.wait(300)
    cc.app.command("joint"); cc.app.wait(300)
    x, y = cc.app.project((34, 13, 18))
    cc.app.mouse("move", x, y); cc.app.mouse("click", x, y); cc.app.wait(300)
    ox, oy = cc.app.project((0, 0, 0))
    cc.app.mouse("move", ox, oy); cc.app.mouse("click", ox, oy); cc.app.wait(800)
    cc.app.key("Return", widget="command:angle"); cc.app.wait(1500)
    joints = [t for t in d.timeline() if t[1] == "joint"]
    check("one joint, once", len(joints) == 1, d.timeline())
    w = d.world(q)
    check("the part on the origin", abs(w[3]) < 1e-6 and abs(w[7]) < 1e-6, w)
    check("the dialog closed", not cc.app.visible_widget("command:angle"))
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
print("RESULT", {"checks": len(checks), "failed": failed, "ok": not failed})
cc.app.quit()

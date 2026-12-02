"""The progress board's jobs while a slow rebuild runs: a card each (what it is, how long so far; the step it's on, its kind and
name, n of m; a bar; how long on this step and the slowest step so far once those are a while), shots light and dark.
cleancad --no-recover --size 1400x900 --python <this>
"""
import json
import os
import traceback

import cleancad as cc

SHOTS = os.environ.get("CLEANCAD_SHOTS", ".")
checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if ok or detail is None else ascii(detail)[:600], flush=True)


def run(theme):
    cc.app.theme(theme)
    d = cc.Design("Board " + theme)
    d.param("w", "40 mm")
    for k in range(4):
        s = d.sketch("s%d" % k, "XY")
        s.rect((k * 60, 0), ("%d + w" % (k * 60), 20))
        d.extrude("E%d" % k, s, 5)
    cc.app.wait(400)
    os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = "1500"
    try:
        d._doc.apply("param.set", json.dumps({"name": "w", "expression": "45 mm"}))   # (not waited for)
        cc.app.wait(4500)
        rows = cc.app.widget_text("progress:rows")
        check(theme + ": the rebuild is on the board", "Rebuilding Board " + theme in rows, rows)
        check(theme + ": a card for it", cc.app.visible_widget("progress:task_0"))
        cc.app.grab_widget("progress:board", os.path.join(SHOTS, "progress_board_%s.png" % theme))
        cc.app.screenshot(os.path.join(SHOTS, "progress_view_%s.png" % theme))
    finally:
        os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = "0"
    for _ in range(100):
        cc.app.wait(200)
        if "Rebuilding" not in (cc.app.widget_text("progress:rows") or ""):
            break
    check(theme + ": gone when it's done", "Rebuilding" not in (cc.app.widget_text("progress:rows") or ""))


try:
    for t in ("light", "dark"):
        run(t)
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

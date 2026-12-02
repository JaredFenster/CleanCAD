'CleanCAD regression coverage.'
import json
import os
import time
import traceback

import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if ok or detail is None else ascii(detail)[:600], flush=True)


try:
    d = cc.Design("Stop click")
    d.param("w", "40 mm")
    for k in range(3):
        s = d.sketch("s%d" % k, "XY")
        s.rect((k * 60, 0), ("%d + w" % (k * 60), 20))
        d.extrude("E%d" % k, s, 5)
    cc.app.wait(300)
    os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = "5000"
    # The press and release 3.5 s into the first step (5 s; its Stop shown after 2), and the board read between,
    # delivered from the event loop as a user's input while this entry waits.
    cc.app.post_input([
        {"at": 3400, "kind": "read", "widget": "progress:rows"},
        {"at": 3500, "kind": "press", "button": "left", "widget": "progress:stop_0"},
        {"at": 3600, "kind": "release", "button": "left", "widget": "progress:stop_0"},
        {"at": 3700, "kind": "state"},
    ])
    t0 = time.time()
    d._doc.apply("param.set", json.dumps({"name": "w", "expression": "45 mm"}))
    rows = d.timeline()   # (waits for the rebuild)
    took = time.time() - t0
    os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = "0"
    seen = cc.app.post_input([])
    print("took", round(took, 1), "s; seen", ascii([(x["at"], x["kind"], x.get("text", "")[:160]) for x in seen]), flush=True)
    states = [json.loads(x["text"]) for x in seen if x["kind"] == "state"]
    check("the entry was busy when Stop was clicked", states and states[0]["script_busy"]["busy"],
          states[0]["script_busy"] if states else None)
    stopped = [r for r in rows if r[2] == "error" and any("stopped by hand" in m for m in r[3])]
    check("a feature was stopped by the click", len(stopped) == 1, rows)
    # (What's built from it goes too: the first sketch stopped, its extrude has no profile.)
    check("the rest built", stopped and all(r[2] == "ok" for r in rows[2:]) and rows[1][2] == "error", rows)
    blocked = states[0]["script_busy"].get("blocked") if states else None
    check("the click wasn't dropped as busy", blocked == 0, blocked)
    # Changed again: the stopped feature is tried again and builds.
    d.set(w="50 mm")
    check("tried again, it builds", all(r[2] == "ok" for r in d.timeline()), d.timeline())
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values()) and bool(checks)
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

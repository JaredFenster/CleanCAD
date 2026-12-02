# While a script's call waits on a long rebuild, the window stays usable for looking: the 3D view's wheel and middle drag move
# the camera, frames keep coming, hover follows the mouse, the progress board says what's being built; and nothing else of
# the user's input is taken (a left click in the view, a key, a click on the window's buttons change nothing). The slow
# model is a test-only delay on every feature built (CLEANCAD_TEST_BUILD_DELAY_MS, core/doc/src/Feature.cpp), the input
# cc.app.post_input's, delivered from the event loop while the call waits, as a user's would be.
#   QT_QPA_PLATFORM=offscreen cleancad --no-recover --size 1400x900 --python tests/app/busy_view_ui.py
# Prints RESULT {..., "ok": ...}.
import json
import os
import time
import traceback

import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def state():
    return cc.app.ui_state()


def stalls_since(before, limit_ms):
    """Stalls the watchdog logged since `before` (a ui_state()["stalls"]) longer than limit_ms."""
    after = state()["stalls"]
    return [s for s in after["recent"] if s["n"] > before["count"] and s["ms"] > limit_ms]


def run():
    d = cc.Design("busy view")
    s = d.sketch("base", "XY")
    s.rect((-20, -20), (20, 20))
    d.extrude("Plate", s, "5 mm")
    boss = d.sketch("boss", "XY")
    boss.circle((0, 0), d="10 mm")
    d.bodies
    cc.app.view("iso")
    cc.app.wait(200)
    body = d.bodies[0]["id"]
    cc.app.select([{"body": body, "kind": "body", "index": 0}])
    selected = cc.app.selection()
    check("the plate is selected to start with", len(selected) == 1, selected)
    designs = len(cc.app.designs())
    w, h = cc.app.view_size()
    cx, cy = w / 2, h / 2
    before = state()
    cam0 = before["camera"]

    # A rebuild of 3 s (the boss's extrude), and the user's input meanwhile.
    os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = "3000"
    cc.app.post_input([
        {"at": 400, "kind": "wheel", "x": cx, "y": cy, "delta": 240},
        {"at": 550, "kind": "state"},
        {"at": 600, "kind": "press", "button": "middle", "x": cx, "y": cy},
        {"at": 650, "kind": "move", "buttons": "middle", "x": cx + 40, "y": cy},
        {"at": 700, "kind": "move", "buttons": "middle", "x": cx + 90, "y": cy + 30},
        {"at": 750, "kind": "release", "button": "middle", "x": cx + 90, "y": cy + 30},
        {"at": 800, "kind": "state"},
        {"at": 900, "kind": "move", "x": cx, "y": cy},
        # Would clear the selection (empty space), delete what's selected, start a new design:
        {"at": 1000, "kind": "press", "button": "left", "x": 30, "y": h - 30},
        {"at": 1050, "kind": "release", "button": "left", "x": 30, "y": h - 30},
        {"at": 1100, "kind": "key", "key": "Delete"},
        {"at": 1150, "kind": "key", "key": "E"},
        {"at": 1200, "kind": "key", "key": "Ctrl+Z"},
        {"at": 1250, "kind": "key", "key": "Ctrl+Y"},
        {"at": 1400, "kind": "read", "widget": "progress:rows"},
        {"at": 1450, "kind": "state"},
    ])
    t0 = time.time()
    summary = d.extrude("Boss", boss, "8 mm", op="join")
    took = time.time() - t0
    os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = "0"
    seen = cc.app.post_input([])
    after = state()
    print("took", round(took, 2), "s; summary", repr(summary), flush=True)
    print("seen", ascii([(x["at"], x["kind"], x["text"][:200]) for x in seen]), flush=True)
    check("the long op built", summary.status == "ok" and took > 2.5, (summary.status, took))
    states = [json.loads(x["text"]) for x in seen if x["kind"] == "state"]
    check("the window was busy while it waited", len(states) == 3 and all(st["script_busy"]["busy"] for st in states),
          [st["script_busy"] for st in states])
    if len(states) == 3:
        mid1, mid2, mid3 = states
        check("the wheel zoomed while it waited", abs(mid1["camera"]["distance"] - cam0["distance"]) > 1e-3,
              (cam0["distance"], mid1["camera"]["distance"]))
        moved = abs(mid2["camera"]["yaw"] - mid1["camera"]["yaw"]) > 1e-3 or \
            any(abs(a - b) > 1e-4 for a, b in zip(mid2["camera"]["target"], mid1["camera"]["target"]))
        check("the middle drag moved the camera while it waited", moved, (mid1["camera"], mid2["camera"]))
        check("frames kept coming while it waited", mid3["camera"]["frames"] > cam0["frames"] + 2,
              (cam0["frames"], mid3["camera"]["frames"]))
        check("the view navigated (wheel, drag, hover)",
              mid3["script_busy"]["navigation"] >= before["script_busy"]["navigation"] + 5, mid3["script_busy"])
        check("the clicks and keys were dropped", mid3["script_busy"]["blocked"] >= before["script_busy"]["blocked"] + 6,
              (before["script_busy"], mid3["script_busy"]))
    rows = [x["text"] for x in seen if x["kind"] == "read"]
    check("the progress board showed the rebuild", rows and "Boss" in rows[0], rows)
    check("the left click didn't change the selection", cc.app.selection() == selected, cc.app.selection())
    check("no other design created", len(cc.app.designs()) == designs, len(cc.app.designs()))
    check("no dialog opened", not after["feature"] and not after["tool"], (after["feature"], after["tool"]))
    check("nothing deleted", [r[0] for r in d.timeline()] == ["base", "Plate", "boss", "Boss"], d.timeline())
    check("busy after only for this entry (it runs on)", after["script_busy"]["entry"], after["script_busy"])
    long = stalls_since(before["stalls"], 1000)   # (not pumping would be the whole wait; a slow frame on WSL's GPU can take 0.4 s)
    check("the main thread never stopped for long while it waited", not long, long)

    # A preview that has to build (Document::preview on a helper thread): the window alive the same way.
    os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = "1500"
    before = state()
    cc.app.post_input([{"at": 500, "kind": "wheel", "x": cx, "y": cy, "delta": -120}, {"at": 700, "kind": "state"}])
    t0 = time.time()
    preview = d.extrude("Taller", boss, "12 mm", op="join", preview=True)
    took = time.time() - t0
    os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = "0"
    seen = [json.loads(x["text"]) for x in cc.app.post_input([]) if x["kind"] == "state"]
    check("the preview built", took > 1.2 and preview is not None, took)
    check("the window was busy, and navigated, while the preview built",
          seen and seen[0]["script_busy"]["busy"] and seen[0]["camera"]["distance"] != before["camera"]["distance"],
          seen[0]["script_busy"] if seen else None)
    long = stalls_since(before["stalls"], 1000)   # (not pumping would be the whole wait; a slow frame on WSL's GPU can take 0.4 s)
    check("no long stall while the preview built", not long, long)
    check("the preview added nothing", [r[0] for r in d.timeline()] == ["base", "Plate", "boss", "Boss"], d.timeline())

    # An exact measure and an export run off the main thread too (quick here: they just mustn't break).
    m = d.measure(d.bodies[0]["id"])
    check("an exact measure works", m.get("volume", 0) > 0, m)
    out = os.path.join(os.environ.get("CLEANCAD_SHOTS", "/tmp"), "busy_view.step")
    d.export(out)
    check("an export works", os.path.exists(out) and os.path.getsize(out) > 1000)
    check("interference works", isinstance(d.interference(), list))


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

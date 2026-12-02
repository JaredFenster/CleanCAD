# A script's op whose rebuild takes a while (a square coil cut round a drum, then the knife-edge fillet) doesn't freeze the
# window: the entry (this file) runs on the app's script thread and waits for the rebuild there, while the window's thread runs
# its event loop on (its watchdog's beats keep coming, it never waits for the rebuild itself: no pumping); the window says it's
# busy all through the entry (user input but navigation held off) and won't close under it.
#   QT_QPA_PLATFORM=offscreen cleancad --no-recover --size 1400x900 --python tests/app/script_busy_ui.py
# Prints RESULT {..., "ok": ...}.
import json
import time
import traceback

import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def busy():
    return cc.app.ui_state()["script_busy"]


def run():
    cc.app.design()   # accessing a document reserves it; an entry alone doesn't lock unrelated tabs
    before = busy()
    check("busy while this entry runs", before["busy"] and before["entry"], before)
    d = cc.Design("busy")
    s = d.sketch("quick", "XY")
    s.rect((50, 50), (60, 60))
    d.extrude("Quick", s, "5 mm")
    d.bodies
    quick = busy()
    check("a quick op doesn't pump", quick["pumps"] == before["pumps"] and quick["waits"] == before["waits"], (before, quick))
    stalls0 = cc.app.ui_state()["stalls"]

    # Fusion's V2.2 Capstan to its Fillet1 (tests/python/test_knife_edge.py): seconds of rebuilding.
    t0 = time.time()
    with d.transaction("capstan"):
        p2 = d.sketch("Profile2", "XZ")
        p2.polyline((0, 0), (2.4, 0), (2.4, 1.5), (3.0, 1.5), (3.0, 6.5), (0, 6.5), closed=True)
        d.revolve("Revolve1", p2, "Z", op="new")
        b = d.bodies[-1]["id"]
        step = d.faces(b).where(lambda f: f["type"] == "plane" and abs(f["c"][2] - 1.5) < 1e-6).first
        d.plane("Plane1", base=step, offset="-0.275 mm")
        d.coil("Coil", diameter="6 mm", revolutions=6, height="5.55 mm", section="0.55 mm", section_shape="square",
               section_position="center", plane="Plane1", op="cut")
        knife = d.edges(b).where(lambda e: abs(e["size"] - 0.275) < 1e-3 and abs(e["ends"][0][1]) > 1)
        d.fillet("Fillet1", knife, "0.10 mm")
        status = d.timeline()[-1][2]
    seconds = time.time() - t0
    after = busy()
    print("took", round(seconds, 1), "s;", after, flush=True)
    check("the long op built", status == "ok", status)
    check("it took a while", seconds > 1.5, seconds)
    # The window's event loop turned all along (a beat every 50 ms), and its thread never waited for the rebuild (no pumping).
    check("the window's thread kept turning while it waited", after["beats"] - quick["beats"] >= seconds / 0.05 * 0.6,
          (seconds, quick["beats"], after["beats"]))
    check("the window's thread didn't wait for the rebuild", after["pumps"] - quick["pumps"] <= 2, (quick, after))
    long = [x for x in cc.app.ui_state()["stalls"]["recent"] if x["n"] > stalls0["count"] and x["ms"] > 1000]
    check("no long stall while it waited", not long, long)
    check("busy all through the entry", after["busy"] and after["entry"], after)
    # It answers at once afterwards.
    t1 = time.time()
    cc.app.wait(10)
    check("the window is free after", time.time() - t1 < 2.0)


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

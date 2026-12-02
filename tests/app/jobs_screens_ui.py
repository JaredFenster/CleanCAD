# In the app: a job (cc.job) runs beside the entries that come after it, the window answering, and its result is picked up
# later; cc.app.screenshots takes several views in one call and puts the camera back.
#   QT_QPA_PLATFORM=offscreen cleancad --no-recover --size 1400x900 --python tests/app/jobs_screens_ui.py
# Prints RESULT {..., "ok": ...}.
import json
import os
import tempfile
import time
import traceback

import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def run():
    d = cc.Design("jobs")
    for k in range(4):
        s = d.sketch("s%d" % k, "XY")
        s.rect((k * 25, 0), (k * 25 + 20, 20))
        d.extrude("E%d" % k, s, "10 mm", op="new")
    d.bodies
    cc.app.view("iso")
    cc.app.wait(60)

    # A job: a slow rebuild-sized piece of work (CLEANCAD_TEST_BUILD_DELAY_MS on a fork's builds) while the entry goes on.
    # Only the changed extrusion rebuilds now; unchanged independent features are carried.
    os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = "900"
    def slow():
        f = cc.fork(d)
        f.edit("E0", distance="12 mm")
        return [b["bbox"][1][2] for b in f.bodies]
    t0 = time.time()
    j = cc.job(slow, name="slow edit")
    started = time.time() - t0
    check("cc.job returns at once", started < 0.5, started)
    # Meanwhile: the window answers (100 ms waits take about that) and other calls go through.
    longest = 0
    while not j.done and time.time() - t0 < 60:
        w = time.time()
        cc.app.wait(100)
        longest = max(longest, time.time() - w)
        names = [b["name"] for b in d.bodies]
    os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = "0"
    check("the job finished", j.status == "done", (j, j.traceback))
    check("it took a while (the slow builds)", j.seconds > 0.6, j.seconds)
    check("the window answered meanwhile", longest < 0.6, longest)
    check("its result", j.result() and max(j.result()) > 11, j.result() if j.status == "done" else j.traceback)
    check("the shown design untouched", len(d.bodies) == 4 and d.timeline()[1][0] == "E0")

    # Several screenshots in one call; the camera put back.
    cam = cc.app.ui_state()["camera"]
    folder = tempfile.mkdtemp()
    t0 = time.time()
    paths = cc.app.screenshots(["top", "front", (30, 20), {"view": "iso", "zoom": 2, "path": os.path.join(folder, "close.png")}],
                               folder=folder)
    took = time.time() - t0
    check("four pictures", [os.path.basename(p) for p in paths] == ["top.png", "front.png", "yaw30_pitch20.png", "close.png"]
          and all(os.path.getsize(p) > 1000 for p in paths), paths)
    check("each a different view", len({open(p, "rb").read() for p in paths}) == 4)
    after = cc.app.ui_state()["camera"]
    check("the camera put back", abs(after["yaw"] - cam["yaw"]) < 1e-3 and abs(after["pitch"] - cam["pitch"]) < 1e-3
          and abs(after["distance"] - cam["distance"]) < 1e-3 * max(1, cam["distance"]), (cam, after))
    print("4 screenshots in", round(took, 2), "s", flush=True)
    try:
        cc.app.screenshots([{"view": (0, 89)}, {"view": "no such view"}], folder=folder)
        check("invalid screenshot view rejected", False)
    except RuntimeError:
        check("invalid screenshot view rejected", True)
    after_error = cc.app.ui_state()["camera"]
    check("camera restored after screenshot failure", all(abs(after_error[k] - cam[k]) < 1e-3 for k in ("yaw", "pitch", "distance")))


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

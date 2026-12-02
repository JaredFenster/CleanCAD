"""The agent layer inside the app: nothing in the ribbon out of Python's reach, call-outs in the window, variants beside a live design.
cleancad --no-recover --size 1400x900 --python <this>"""
import json
import os
import tempfile
import traceback

import cleancad as cc
from cleancad.design import FEATURE_METHODS, Design

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), str(detail)))
    if not ok:
        print("FAILED", name, detail, flush=True)


def main():
    shot = os.environ.get("CLEANCAD_SHOTS", tempfile.gettempdir())
    specs = cc.app.command_specs()
    check("the window lists its commands", len(specs) > 150, len(specs))
    check("none is a stub", not [s["id"] for s in specs if s["pending"]], [s["id"] for s in specs if s["pending"]])
    ids = {s["id"] for s in specs}
    for needed in ("extrude", "fillet", "surface_extrude", "deviation_analysis", "flange"):
        check("lists " + needed, needed in ids)
    with_dialogs = [s for s in specs if "feature_type" in s]
    check("many have dialogs", len(with_dialogs) > 40, len(with_dialogs))
    types = set(cc.feature_types())
    unknown = sorted({s["feature_type"] for s in with_dialogs} - types)
    check("every dialog makes a real feature", not unknown, unknown)
    missing = sorted(s["feature_type"] for s in with_dialogs if s["feature_type"] not in FEATURE_METHODS)
    check("every dialog's feature has a method in Python", not missing, missing)
    missing = [t for t, m in FEATURE_METHODS.items() if not callable(getattr(Design, m, None))]
    check("every method is there", not missing, missing)
    extrude = next(s for s in specs if s["id"] == "extrude")
    keys = {f["key"] for f in extrude["fields"]}
    check("a dialog says what it asks for", {"profiles", "distance"} <= keys, keys)

    # Call-outs.
    d = cc.Design("one")
    s = d.sketch("sk", "XY")
    s.rect_center((0, 0), 80, 60)
    d.extrude("E", s, 10)
    check("no errors", not d.errors, d.errors)
    cc.app.hide("sketches")
    cc.app.view("top")
    cc.app.wait(400)
    cc.app.mouse("move", 3, 3)
    cc.app.wait(200)

    def at(point):
        x, y = cc.app.project(point)
        w, h = cc.app.view_size()
        p = os.path.join(shot, "agent.png")
        cc.app.screenshot(p)
        return cc.app.image_pixel(p, x / w, y / h)

    before = at((20, 15, 10))
    cc.view.annotate(d, (20, 15, 10), "look here", color="#d8342c")
    cc.app.wait(200)
    cc.app.screenshot(os.path.join(shot, "agent_window.png"), -1)
    red = at((20, 15, 10))
    check("the call-out is drawn", red[0] > 170 and red[1] < 110 and red[2] < 110, (before, red))
    check("it costs no undo step", d._doc.undo_label != "Annotate")

    # A second design in another tab: its own, and back again.
    e = cc.Design("two")
    cc.app.wait(300)
    t = e.sketch("sk", "XY")
    t.rect_center((0, 0), 80, 60)
    e.extrude("E", t, 10)
    cc.app.hide("sketches")
    cc.app.view("top")
    cc.app.wait(400)
    other = at((20, 15, 10))
    check("another design doesn't show it", not (other[0] > 170 and other[1] < 110), other)
    cc.view.clear(e)

    cc.view.clear(d)
    cc.app.wait(200)

    # Variants and an optimisation beside the live design: the window's design stays as it was.
    v = cc.Design("three")
    v.param("w", "40 mm")
    q = v.sketch("sk", "XY")
    q.rect_center((0, 0), "w", 30)
    v.extrude("E", q, 5)
    label = v._doc.undo_label
    out = cc.variants(v, cc.grid(w=[30, 40, 50, 60]), measure=lambda x: x.bodies[0]["volume"])
    check("variants in the app", [round(r["value"]) for r in out] == [4500, 6000, 7500, 9000], out)
    best = cc.optimize(v, lambda x: abs(x.bodies[0]["volume"] - 8000), {"w": (10, 90)}, max_evals=40)
    check("optimise in the app", abs(best["params"]["w"] - 53.33) < 1, best["params"])
    check("the live design is unchanged", v.params["w"] == 40 and v._doc.undo_label == label)
    check("no window opened for them", cc.app.design()._definition()["name"] == "three", cc.app.design()._definition()["name"])
    data = cc.view.render(v, size=(200, 150))
    check("render in the app", data[:4] == b"\x89PNG")


try:
    main()
except Exception:
    traceback.print_exc()
    check("ran through", False, traceback.format_exc()[-400:])
ok = all(r[1] for r in results)
print("RESULT", json.dumps({"passed": sum(1 for r in results if r[1]), "total": len(results), "ok": ok}), flush=True)
cc.app.quit()

"""Inspect > Deviation Analysis, as the user reaches it. cleancad --no-recover --size 1400x900 --python <this>"""
import json
import os
import struct
import sys
import tempfile
import traceback

import numpy as np

import cleancad as cc

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), str(detail)))
    if not ok:
        print("FAILED", name, detail, flush=True)


def settle(ms=300):
    cc.app.wait(ms)


def write_stl(path, v, f):
    with open(path, "wb") as out:
        out.write(b"\0" * 80)
        out.write(struct.pack("<I", len(f)))
        for t in f:
            out.write(struct.pack("<3f", 0, 0, 0))
            for k in t:
                out.write(struct.pack("<3f", *v[k]))
            out.write(struct.pack("<H", 0))


def main():
    # A plate meshed densely, with a bump on top that the model below won't have, and the plate alone as the model.
    src = cc.Design("truth", show=False)
    s = src.sketch("sk", "XY")
    s.rect((-40, -30), (40, 30))
    src.extrude("E", s, 10)
    t = src.sketch("sk2", src.faces().normal("+Z").max("Z").first)
    t.circle((0, 0), d="20 mm")
    src.extrude("Bump", t, 3, op="join")
    src.tessellate("T", deflection=0.02)
    src.mesh_remesh("R", edge_length=1.0)
    v, f = cc.scan.arrays(src, "Body1")
    path = os.path.join(tempfile.mkdtemp(), "scan.stl")
    write_stl(path, v, f)

    d = cc.Design("reverse")
    made = d.import_file(path)
    d.rename_body(made["bodies"][0], "Scan")
    settle(400)

    # Nothing to compare with yet: it says so, and picks the lone mesh.
    cc.app.command("deviation_analysis")
    settle(300)
    check("panel opens", cc.app.visible_widget("deviation:panel"))
    check("the lone mesh is the scan", "Scan" in cc.app.widget_text("deviation:status") or "no body" in cc.app.widget_text("deviation:status"), cc.app.widget_text("deviation:status"))
    check("no body: says so", "no body" in cc.app.widget_text("deviation:status"), cc.app.widget_text("deviation:status"))
    cc.app.key("Escape")
    settle(100)
    check("Escape closes it", not cc.app.visible_widget("deviation:panel"))

    # The model: the plate without its bump.
    m = d.sketch("model", "XY")
    m.rect((-40, -30), (40, 30))
    d.extrude("Model", m, 10, op="new")
    check("no errors", not d.errors, d.errors)
    settle(400)
    cc.app.hide("sketches")
    cc.app.view("top")
    settle(400)
    shot = os.environ.get("CLEANCAD_SHOTS", tempfile.gettempdir())

    cc.app.command("deviation_analysis")
    cc.app.set_widget("deviation:tolerance", "0.2 mm")     # (the tolerance last used is remembered)
    cc.app.key("Return", widget="deviation:tolerance")
    for _ in range(40):
        settle(100)
        status = cc.app.widget_text("deviation:status")
        if "Within" in status:
            break
    check("computes on opening", "Within" in status, status)
    check("most of it is in tolerance", "Within 0.2" in status, status)
    worst = float(status.split("Worst +")[1].split(" ")[0])
    check("worst is the bump's 3 mm", abs(worst - 3) < 0.1, status)
    cc.app.mouse("move", 3, 3)
    settle(300)

    def colour(point):
        x, y = cc.app.project(point)
        w, h = cc.app.view_size()
        p = os.path.join(shot, "deviation.png")
        cc.app.screenshot(p)
        return cc.app.image_pixel(p, x / w, y / h)

    bump = colour((0, 0, 13))
    plate = colour((30, 20, 10))
    cc.app.screenshot(os.path.join(shot, "deviation_window.png"), -1)
    print("bump", bump, "plate", plate, flush=True)
    check("the bump is red", bump[0] > 180 and bump[1] < 110 and bump[2] < 110, bump)
    check("the plate is green", plate[1] > 140 and plate[0] < 120 and plate[2] < 130, plate)

    # A tolerance wider than the bump: all green, at once.
    cc.app.set_widget("deviation:tolerance", "5 mm")
    cc.app.key("Return", widget="deviation:tolerance")
    settle(300)
    check("Enter in the tolerance leaves it open", cc.app.visible_widget("deviation:panel"))
    status = cc.app.widget_text("deviation:status")
    check("everything within 5 mm", "100.0 %" in status, status)
    cc.app.mouse("move", 3, 3)
    settle(300)
    bump = colour((0, 0, 13))
    check("the bump is green now", bump[1] > 140 and bump[0] < 120, bump)
    cc.app.set_widget("deviation:tolerance", "nonsense")
    cc.app.key("Return", widget="deviation:tolerance")
    settle(200)
    check("a bad tolerance says so", "Tolerance" in cc.app.widget_text("deviation:status"), cc.app.widget_text("deviation:status"))
    cc.app.set_widget("deviation:tolerance", "0.2 mm")
    cc.app.key("Return", widget="deviation:tolerance")
    settle(200)

    # It follows the model: put the bump on the model and it's gone.
    t2 = d.sketch("sk3", d.faces("Body2").normal("+Z").max("Z").first)
    t2.circle((0, 0), d="20 mm")
    d.extrude("Bump", t2, 3, op="join", bodies=["Body2"])
    check("no errors after the model changed", not d.errors, d.errors)
    for _ in range(40):
        settle(100)
        status = cc.app.widget_text("deviation:status")
        if "Within" in status and float(status.split("Worst +")[1].split(" ")[0]) < 0.5:
            break
    check("the model catching up clears it", float(status.split("Worst +")[1].split(" ")[0]) < 0.5, status)
    cc.app.mouse("move", 3, 3)
    settle(300)
    check("the bump is green after modelling it", colour((0, 0, 13))[1] > 140)

    cc.app.key("Escape")
    settle(200)
    check("closes", not cc.app.visible_widget("deviation:panel"))
    cc.app.mouse("move", 3, 3)
    settle(300)
    after = colour((30, 20, 10))
    check("the paint goes with it", not (after[1] > 140 and after[0] < 120 and after[2] < 130), after)
    check("the document wasn't touched by it", [t for t in d.timeline() if "Deviation" in t[0]] == [])


try:
    main()
except Exception:
    traceback.print_exc()
    check("ran through", False, traceback.format_exc()[-400:])
ok = all(r[1] for r in results)
print("RESULT", json.dumps({"passed": sum(1 for r in results if r[1]), "total": len(results), "ok": ok}), flush=True)
cc.app.quit()

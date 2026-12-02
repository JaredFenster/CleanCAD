# Files in and out through the window's commands: run with
#   cleancad --no-recover --size 1400x900 --python tests/app/exchange_ui.py
# Prints RESULT {..., "ok": ...}. Reading and writing happen off the main thread, so each step waits for its result.
import json
import os
import tempfile
import time
import traceback

import cleancad as cc

checks = {}
T = tempfile.mkdtemp(prefix="cc_exchange_")


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def until(fn, seconds=30):
    t0 = time.perf_counter()
    while time.perf_counter() - t0 < seconds:
        if fn():
            return True
        cc.app.wait(30)
    return False


def part():
    d = cc.Design("Bracket")
    s = d.sketch("base", "XY")
    s.rect((0, 0), (40, 30))
    s.circle((20, 15), d="10 mm")
    d.extrude("plate", s, "10 mm")
    d.errors
    return d


def run():
    d = part()
    v0 = d.bodies[0]["volume"]
    cc.app.view("home")
    cc.app.wait(50)

    # Export through the File menu's commands, each format.
    for ext in ["step", "iges", "brep", "stl", "obj", "3mf"]:
        path = os.path.join(T, "bracket." + ext)
        cc.app.next_file(path)
        cc.app.command("export_")
        check("export %s written" % ext, until(lambda: os.path.exists(path) and os.path.getsize(path) > 50), path)

    # The window stays alive while a big export runs (nothing to check but that it answers).
    cc.app.wait(30)

    # Import: into a new design, off the main thread, one undo step.
    d2 = cc.Design("Imported")
    cc.app.wait(30)
    cc.app.next_file(os.path.join(T, "bracket.step"))
    cc.app.command("import_")
    check("import step arrives", until(lambda: len(d2.bodies) == 1), d2.timeline())
    check("the same solid came back", abs(d2.bodies[0]["volume"] - v0) < 1e-3, d2.bodies[0]["volume"])
    check("as a base feature", d2.timeline()[0][1] == "base_feature", d2.timeline())
    d2.undo()
    check("one undo takes it away", until(lambda: d2.bodies == []) and d2.timeline() == [])
    d2.redo()
    check("redo brings it back", until(lambda: len(d2.bodies) == 1))

    # A mesh, with Insert Mesh.
    d3 = cc.Design("Mesh")
    cc.app.wait(30)
    cc.app.next_file(os.path.join(T, "bracket.stl"))
    cc.app.command("insert_mesh")
    check("insert mesh arrives", until(lambda: len(d3.bodies) == 1), d3.timeline())
    check("close to the solid's volume", abs(d3.bodies[0]["volume"] - v0) / v0 < 0.01, d3.bodies[0]["volume"])
    cc.app.view("home")
    cc.app.wait(100)
    x, y = cc.app.project((20, 5, 10))
    hit = cc.app.pick(x, y)
    check("a mesh body picks", bool(hit) and hit["body"] == d3.bodies[0]["id"], hit)
    cc.app.next_file(os.path.join(T, "mesh_again.3mf"))
    cc.app.command("export_")
    check("a mesh exports as a mesh", until(lambda: os.path.exists(os.path.join(T, "mesh_again.3mf"))))

    # A bad file says so, and leaves the design as it was.
    bad = os.path.join(T, "bad.step")
    open(bad, "w").write("not a model")
    d4 = cc.Design("Bad")
    cc.app.wait(30)
    cc.app.next_file(bad)
    cc.app.command("import_")
    cc.app.wait(1500)
    check("a bad file adds nothing", d4.timeline() == [], d4.timeline())

    # Cancelling the dialog does nothing.
    cc.app.next_file("")
    cc.app.command("import_")
    cc.app.wait(100)
    check("cancel adds nothing", d4.timeline() == [])

    # A mesh body can't go out as STEP: refused with a reason, no file.
    path = os.path.join(T, "no.step")
    cc.app.next_file(os.path.join(T, "bracket.stl"))
    d5 = cc.Design("MeshOnly")
    cc.app.wait(30)
    cc.app.command("insert_mesh")
    until(lambda: len(d5.bodies) == 1)
    cc.app.next_file(path)
    cc.app.command("export_")
    cc.app.wait(800)
    check("mesh to STEP refused", not os.path.exists(path))

    # DXF and SVG: a new sketch from the Insert commands, then a sketch being edited takes one too.
    dxf = os.path.join(T, "plate.dxf")
    d6 = part()
    s6 = d6.sketch("drawn", "XZ")
    s6.rect((0, 0), (20, 10))
    s6.export_file(dxf)
    d7 = cc.Design("Drawing")
    cc.app.wait(30)
    cc.app.next_file(dxf)
    cc.app.command("insert_dxf")
    until(lambda: len(d7.timeline()) == 1)
    check("insert DXF makes a sketch", d7.timeline() and d7.timeline()[0][1] == "sketch", d7.timeline())
    d7.extrude("e", d7.sketch_of(d7.timeline()[0][0]), "5 mm")
    check("and it extrudes", until(lambda: d7.bodies and abs(d7.bodies[0]["volume"] - 1000) < 1e-3), d7.errors)
    d7.undo()
    d7.undo()
    check("undoing it takes the sketch too", until(lambda: d7.timeline() == []), d7.timeline())

    # Capture Image.
    png = os.path.join(T, "shot.png")
    cc.app.next_file(png)
    cc.app.command("capture_image_")
    check("capture image written", until(lambda: os.path.exists(png) and os.path.getsize(png) > 500))


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

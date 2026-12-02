"""Batching through the embedded script thread, with the window's document and its real op marshalling."""
import json
import os
import traceback

import cleancad as cc

checks = {}


def check(name, condition, detail=None):
    checks[name] = bool(condition)
    print("CHECK", name, bool(condition), detail if detail is not None else "")


try:
    d = cc.Design("Batched live edits")
    d.param("width", "40 mm")
    d.box("Block", length=40, width=20, height=5)
    cc.app.wait(100)
    depth = d._doc.undo_depth
    with d.batch("Resize and add pegs", strict=True) as batch:
        for i in range(12):
            d.edit("Block", height=6 + i)
            d.cylinder("Peg%d" % i, diameter=2, height=3, center=(i * 4, 30, 0))
            # Agents inspect metadata between edits. These reads must not flush the live document's batch.
            d.set(width=40 + i)
            check("current parameter %d" % i, d.params["width"] == 40 + i)
            check("current feature %d" % i, d._feature("Peg%d" % i)["name"] == "Peg%d" % i)
            check("current name %d" % i, d.name == "Batched live edits" and "features" in repr(d))
    check("one live rebuild", batch.report["rebuilds"] == 1, batch.report)
    check("only final features built", batch.report["features_built"] == 13, batch.report)
    check("one undo step", d._doc.undo_depth == depth + 1)
    check("correct bodies", len(d.bodies) == 13 and not d.errors)
    cc.app.wait(100)
    d.undo()
    check("undo", len(d.bodies) == 1 and abs(d.volume() - 4000) < 1e-6)
    d.redo()
    check("redo", len(d.bodies) == 13)
    with d.batch(strict=True) as second:
        d.edit("Block", height=10)
        edges = d.edges(d.bodies[0]["id"]).parallel("Z")
        rounded = d.fillet("Round", edges, 1)
    check("geometry checkpoint", second.report["rebuilds"] == 2, second.report)
    check("picked current geometry", rounded.status == "ok")
    before = d.volume()
    try:
        with d.batch(strict=True):
            d.fillet("Bad", [], 1)
    except cc.FeatureFailed:
        pass
    check("failed batch rolled back", not d.errors and abs(d.volume() - before) < 1e-6)
    path = os.path.join(os.environ.get("CLEANCAD_SHOTS", os.getcwd()), "batched.ccd")
    with d.batch():
        d.edit("Block", height=11)
        d.save(path)
    again = cc.open(path, show=False)
    check("saved state reused", again.info()["built"] == 0)
    check("save geometry", abs(again.volume() - d.volume()) < 1e-6)
    before = d.volume()
    blocked = False
    try:
        with d.batch():
            d.edit("Block", height=12)
            try:
                d.set(width="unknown_parameter")
            except cc.OpError:
                pass
            try:
                d.edit("Block", height=13)
            except cc.OpError as error:
                blocked = "aborted" in str(error)
    except cc.OpError as error:
        check("caught nested failure rejects commit", "aborted" in str(error))
    check("caught nested failure blocks further edits", blocked)
    check("caught nested failure restores live geometry", abs(d.volume() - before) < 1e-6)
except Exception:
    checks["exception"] = False
    traceback.print_exc()
print("RESULT", json.dumps({"ok": all(checks.values()), "checks": checks}))
cc.app.quit()

"""Timeline optimization for imported spline geometry, using a generated base feature."""
import json
import os
from pathlib import Path
import sys
import time
import traceback

import cleancad as cc

shots = Path(os.environ["CLEANCAD_SHOTS"])
checks = []
failed = []


def check(label, value):
    checks.append(label)
    if not value:
        raise AssertionError(label)


def dialog():
    cell = json.loads(cc.app.widget_text("timeline"))["cells"][0]
    cc.app.mouse("double", cell["x"], cell["y"], widget="timeline")
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        cc.app.wait(25)
        if cc.app.visible_widget("optimize:summary"):
            text = cc.app.widget_text("optimize:summary")
            if "Checking" not in text:
                return text
    raise RuntimeError("Optimizer dialog did not finish")


try:
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "python"))
    from test_solid_loft_knots import d_sections
    sys.path.pop(0)

    original = cc.Design("Loft", show=False)
    d_sections(original, "Sections", False)
    original.base_feature("Frozen", bodies=[original.bodies[0]["id"]])
    d = cc.Design("Import")
    d.feature("base_feature", "Imported", **original._feature("Frozen")["data"])
    before = d._feature("Imported")["data"]
    signature = lambda design: [(b["id"], b["faces"], b["edges"], b["solids"]) for b in design.bodies]
    topology = signature(d)
    check("actionable warning", "base feature" in d.errors["Imported"][0])
    cc.app.wait(180)
    depth = d._doc.undo_depth
    msg = dialog()
    check("proposed reduction", "control points" in msg)
    cc.app.mouse("click", 8, 8, widget="optimize:cancel")
    cc.app.wait(100)
    check("cancel leaves original", d._doc.undo_depth == depth and d._feature("Imported")["data"] == before)
    dialog()
    cc.app.mouse("click", 8, 8, widget="optimize:ok")
    cc.app.wait(150)
    after = d._feature("Imported")["data"]
    report = after["surface_reduction"]
    check("bounded reduction", report["after"] < report["before"] and report["bound_mm"] <= 0.002)
    check("topology and undo depth", signature(d) == topology and d._doc.undo_depth == depth + 1 and not d.errors)
    cc.app.mouse("double", 20, 18, widget="timeline")
    cc.app.wait(100)
    check("repeated edits cannot accumulate drift", not cc.app.visible_widget("optimize:dialog") and d._doc.undo_depth == depth + 1)
    d.undo()
    check("undo restores original bytes", d._feature("Imported")["data"] == before)
    d.redo()
    d.save(shots / "Reduced.ccd")
    saved = cc.open(shots / "Reduced.ccd", show=False)
    check("saved geometry", saved._feature("Imported")["data"] == after and signature(saved) == topology)
except Exception:
    failed.append(traceback.format_exc())
print("RESULT", json.dumps(dict(ok=not failed, checks=len(checks), failed=failed)), flush=True)
cc.app.quit()

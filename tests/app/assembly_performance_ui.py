"""A generated rigid multi-body part stays batched while driven; no private assembly files needed."""
import json
from pathlib import Path
import tempfile
import time
import traceback
import cleancad as cc

checks, failed = [], []
def check(name, ok, detail=None):
    checks.append(name)
    print("CHECK", name, bool(ok), detail if not ok else "", flush=True)
    if not ok: failed.append({"check": name, "detail": detail})

try:
    folder = Path(tempfile.mkdtemp(prefix="assembly_performance_"))
    board = cc.Design("Rigid board", show=False)
    for i in range(48):
        board.box("Block" + str(i), 5 + i * .01, 4, 2 + (i % 3), center=(i % 8 * 8, i // 8 * 8))
    board.bodies
    board.save(str(folder / "board.ccd"))
    base = cc.Design("Base", show=False)
    base.box("Base", 10, 10, 4)
    base.save(str(folder / "base.ccd"))
    assembly = cc.Design("Moving rigid board", kind="assembly", show=False)
    fixed = assembly.insert_design(str(folder / "base.ccd"), grounded=True)
    moving = assembly.insert_design(str(folder / "board.ccd"), transform=(20, 0, 10))
    assembly.as_built_joint("Hinge", "revolute", fixed, moving, origin=assembly.origin(point=(20, 0, 10), z=(0, 0, 1)))
    assembly.bodies
    cc.app.show(assembly)
    cc.app.hide("origin")
    cc.app.view("top")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.mouse("move", 2, 2)
    cc.app.wait(80)
    frames = cc.app.ui_state()["camera"]["frames"]
    for _ in range(3):
        cc.app.rows("browser:tree")
        cc.app.selection()
        cc.app.wait(30)
    check("reading unchanged UI does not redraw the assembly", cc.app.ui_state()["camera"]["frames"] == frames)
    before = cc.app.ui_state()["frame_stats"]
    check("rigid part starts batched", before["batched_objects"] >= 48, before)
    steps = []
    for angle in (5, 10, 15, 20, 25):
        start = time.perf_counter()
        assembly.drive("Hinge", angle, commit=False)
        cc.app.wait(40)
        frame = cc.app.ui_state()["frame_stats"]
        steps.append(time.perf_counter() - start)
        check("moving part remains batched at " + str(angle), frame["batched_objects"] >= 48, frame)
        check("motion does not upload geometry at " + str(angle), frame["batch_uploads"] == before["batch_uploads"], frame)
    check("GPU batches actually followed the movement", frame["batch_moves"] > before["batch_moves"], frame)
    check("drive reaches requested angle", abs(assembly.joint_value("Hinge") - 25) < 1e-6)
    check("bounded headless drive time", max(steps) < .25, steps)
    print("TIMES", json.dumps({"drive_seconds": steps, "before": before, "after": frame}), flush=True)
except Exception:
    failed.append({"check": "exception", "detail": traceback.format_exc()})
print("RESULT", json.dumps({"ok": not failed, "checks": len(checks), "failed": failed}), flush=True)
cc.app.quit()

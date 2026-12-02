"""Private live deformation fixture and reproducible viewport benchmark (headless)."""
import faulthandler
import json
import math
import os
from pathlib import Path
import statistics
import time
import traceback

import cleancad as cc
from cleancad import deformation as fd

faulthandler.dump_traceback_later(100)
checks, metrics = {}, {}
shots = Path(os.environ.get("CLEANCAD_SHOTS", "."))


def check(name, ok):
    checks[name] = bool(ok)
    print("CHECK", name, bool(ok), flush=True)


def row(name):
    return next(r for r in cc.app.ui_state()["deformations"] if r["name"] == name)


def measure(name, d, frames=180):
    # Warm shader compilation, GPU uploads and the pending-position ribbon first.
    for i in range(12):
        d.drive("Hinge", i, commit=False)
        cc.app.wait(5)
    start = cc.app.ui_state()
    builds = d.build_stats()["features_built"]
    times = []
    for i in range(frames):
        t = time.perf_counter()
        d.drive("Hinge", 40 + 35*math.sin(i*.06), commit=False)
        times.append((time.perf_counter()-t)*1000)
    cc.app.wait(50)
    end = cc.app.ui_state()
    stalls = [s for s in end["stalls"]["recent"] if s["n"] > start["stalls"]["count"]]
    metrics[name] = dict(frames=frames, median_drive_ms=statistics.median(times),
                         p95_drive_ms=sorted(times)[int(.95*(len(times)-1))], max_drive_ms=max(times),
                         mesh_sample_ms=sum(r.get("sample_ms", 0) for r in end["deformations"]),
                         triangles=sum(r.get("triangles", 0) for r in end["deformations"]),
                         view_frames=end["camera"]["frames"]-start["camera"]["frames"],
                         rebuild_features=d.build_stats()["features_built"]-builds,
                         stalls=stalls)
    print("BENCHMARK", name, json.dumps(metrics[name]), flush=True)
    check(name + " no rebuilds", metrics[name]["rebuild_features"] == 0)
    check(name + " no stall over 250ms", not stalls and max(times) < 250)
    check(name + " frames continue", metrics[name]["view_frames"] > 2)


try:
    d = cc.Design("Live spring and cable")
    fixed = d.component("Base")
    d.box("Base", 8, 8, 2)
    d.activate()
    moving = d.component("Arm")
    d.box("Arm body", 30, 4, 2)
    d.activate()
    d.ground(fixed)
    d.as_built_joint("Hinge", "revolute", fixed, moving, origin=d.origin(point=(0, 0, 0), z=(0, 0, 1)))
    s = fd.spring(d, "Spring", start=(-25, -12, 5), end=fd.anchor((25, -12, 5), occurrence=moving),
                  radius=3, wire_diameter=.8, turns=8)
    c = fd.cable(d, "Cable", points=[(-30, 0, 5), (-10, 0, 5), fd.anchor((10, 0, 5), occurrence=moving),
                 fd.anchor((30, 0, 5), occurrence=moving)], diameter=1.5)
    f = fd.spring(d, "Fixed", start=(-20, -30, 0), end=(20, -30, 0), radius=2, wire_diameter=.5, turns=6)
    cc.app.show(d)
    cc.app.theme("dark")
    cc.app.view("iso")
    cc.app.fit()
    cc.app.wait(100)
    before = row("Spring")
    fixed_updates = row("Fixed")["updates"]
    d.drive("Hinge", 65, commit=False)
    cc.app.wait(60)
    after = row("Spring")
    check("spring follows the joint live", after["visible"] and abs(after["span_mm"]-before["span_mm"]) > 5)
    check("cable endpoint follows pivot", row("Cable")["bounds_max_mm"][1] > 26)
    check("unchanged spring reuses mesh", row("Fixed")["updates"] == fixed_updates and row("Fixed")["cache_hits"] > 0)
    cc.app.screenshot(str(shots / "deformation-live.png"))
    d.revert_position()
    check("revert restores envelope", abs(row("Spring")["span_mm"]-before["span_mm"]) < 1e-6)
    d.drive("Hinge", 45)
    cc.app.wait(80)
    committed = row("Spring")["span_mm"]
    d.undo()
    cc.app.wait(80)
    check("undo restores envelope", abs(row("Spring")["span_mm"]-before["span_mm"]) < 1e-6)
    d.redo()
    cc.app.wait(80)
    check("redo restores envelope", abs(row("Spring")["span_mm"]-committed) < 1e-6)
    d.lock_joint("Hinge")
    try:
        d.drive("Hinge", 80, commit=False)
        check("locked joint refuses motion", False)
    except cc.OpError as error:
        check("locked joint refuses motion", "locked" in str(error).lower())
    check("lock holds deformation", abs(row("Spring")["span_mm"]-committed) < 1e-6)
    d.lock_joint("Hinge", False)
    measure("three_envelopes", d)
    d.revert_position()
    cc.app.play("Hinge", from_=10, to=70, duration=.5)
    check("motion playback deforms", abs(row("Spring")["span_mm"]-s.sample()["span_mm"]) < 1e-6)
    d.drive("Hinge", 180, commit=False)
    check("degenerate live cable reports error", "error" in row("Cable") and not row("Cable")["visible"])
    # Scene refresh at an invalid pose must preserve visibility intent for recovery.
    cc.app.command("multiple_views")
    d.drive("Hinge", 40, commit=False)
    check("valid pose restores cable", row("Cable")["visible"] and "error" not in row("Cable"))
    cc.app.command("single_view")
    d.revert_position()
    # 20 live envelopes, plus one fixed: a larger representative harness/spring bank.
    with d.batch("Deformation bank", strict=True):
        for i in range(9):
            z = 10+i*6
            fd.spring(d, "Spring%d" % i, start=(-25, -12, z), end=fd.anchor((25, -12, z), occurrence=moving),
                      radius=2, wire_diameter=.6, turns=8)
            fd.cable(d, "Cable%d" % i, points=[(-30, 0, z), (-10, 0, z), fd.anchor((10, 0, z), occurrence=moving),
                     fd.anchor((30, 0, z), occurrence=moving)], diameter=1)
    cc.app.fit()
    cc.app.wait(100)
    measure("twenty_one_envelopes", d)
    cc.app.screenshot(str(shots / "deformation-bank.png"))
    cc.app.command("multiple_views")
    d.drive("Hinge", 30, commit=False)
    cc.app.wait(100)
    state = cc.app.ui_state()
    check("multiple panes remain live", len(state["view_panes"]) == 4 and all(p["objects"] > 0 for p in state["view_panes"]))
    check("multiple panes use current deformation", abs(row("Spring")["span_mm"]-s.sample()["span_mm"]) < 1e-6)
    cc.app.command("single_view")
    cc.app.close(d, answer="discard")
except Exception:
    traceback.print_exc()
    checks["exception"] = False
faulthandler.cancel_dump_traceback_later()
(shots / "deformation-metrics.json").write_text(json.dumps(metrics, indent=2), encoding="utf-8")
print("RESULT", json.dumps(dict(ok=all(checks.values()), checks=checks, metrics=metrics)), flush=True)
cc.app.quit()

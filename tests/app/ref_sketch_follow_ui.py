"""Reference sketches that follow the parts, and a part that takes one in only when asked.

  - in an assembly, a reference sketch projecting a part's edge, shown: the part dragged in the view and captured, its
    projected line where the part is now (and a circle dimensioned to it with it); a slider jogged and captured, the same;
  - the part takes the sketch in (Insert Sketch from Assembly, scripted); the assembly's part moves and is saved: in the part
    nothing's flagged (no "Out of date" on its row, no Update All, the bell quiet, the reference "linked"), the sketch as it
    was; its row has a plain Update button ("browser:update_sketch:<id>"), its right-click menu "Update from Assembly", which
    brings the projected line where the assembly has it now, the part's own line kept; one undo step.

QT_QPA_PLATFORM=offscreen CLEANCAD_TEST_MODALS=1 cleancad --no-recover --size 1400x900 --python tests/app/ref_sketch_follow_ui.py
(prints RESULT {..., "ok": ...})
"""
import json
import math
import os
import shutil
import tempfile
import traceback

import cleancad as cc

SHOTS = os.environ.get("REFSK_SHOTS") or tempfile.gettempdir()
D = tempfile.mkdtemp(prefix="ccrefskfollow")
checks = []
failed = []


def check(name, ok, detail=""):
    checks.append(name)
    print("CHECK", name, bool(ok), "" if ok else ascii(detail), flush=True)
    if not ok:
        failed.append({"check": name, "detail": str(detail)[:600]})


def make_part(name, w):
    p = cc.Design(name, show=False)
    s = p.sketch("sk", "XY")
    s.rect_center((0, 0), w, 20)   # x -w/2..w/2, y -10..10, z 0..5
    p.extrude("E", s, 5)
    path = os.path.join(D, name + ".ccd")
    p.save(path)
    return path


def projected_ends(s, j):
    (c,) = [c for c in s.curves if c.get("projected") and c["id"].startswith(j + ".")]
    a, b = s.points[c["p0"]], s.points[c["p1"]]
    return (c["p0"], a, c["p1"], b) if a[0] <= b[0] else (c["p1"], b, c["p0"], a)


def close(p, q, tol=1e-6):
    return all(abs(x - y) <= tol for x, y in zip(p, q))


def drag_part(d, path, local, offset):
    at = d.world_point(path, local)
    a = cc.app.project(tuple(at))
    b = cc.app.project(tuple(at[i] + offset[i] for i in range(3)))
    cc.app.mouse("move", a[0], a[1])
    cc.app.mouse("press", a[0], a[1])
    for k in range(1, 6):
        cc.app.mouse("drag", a[0] + (b[0] - a[0]) * k / 5, a[1] + (b[1] - a[1]) * k / 5)
    cc.app.wait(30)
    cc.app.mouse("release", b[0], b[1])
    cc.app.wait(250)


def sketch_row(sid):
    return next((r for r in cc.app.rows("browser:tree") if r["key"] == "sketch:" + sid), None)


try:
    plate = make_part("Plate", 40)
    bar = make_part("Bar", 10)

    # ---- 1. The assembly: the bar grounded, the plate free; a reference sketch projecting the plate's top +Y edge.
    asm = cc.Design("Rig", kind="assembly")
    qb = asm.insert_design(bar, grounded=True)
    qa = asm.insert_design(plate, transform={"x": 60, "y": 40})
    lay = asm.sketch("Layout", "XY")
    owned = lambda q: next(b["id"] for b in asm.bodies if b.get("owner") == q.component)
    e = asm.edges(owned(qa), occurrence=qa).parallel("X").max("Y").max("Z").first
    j = lay.project(e["body"] + "@" + str(qa), edges=[e])
    p0, a, p1, b = projected_ends(lay, j)
    check("projected where the plate is", close(a, [40, 50]) and close(b, [80, 50]), (a, b))
    c = lay.circle((50, 70), r=3)
    lay.distance(p0, c.center, "10 mm", orient="horizontal")
    lay.distance(p0, c.center, "20 mm", orient="vertical")
    check("the assembly builds", asm.errors == {}, asm.errors)
    cc.app.show("Layout")
    cc.app.view("top")
    cc.app.fit()
    cc.app.wait(400)

    # ---- 2. The plate dragged in the view and captured: the projection where it is now, the circle with it.
    was = asm.world_point(qa)
    drag_part(asm, qa, (0, -5, 5), (30, -20, 0))
    moved = asm.world_point(qa)
    check("the drag moved the plate", math.dist(moved, was) > 10, (was, moved))
    cc.app.command("capture_position")
    cc.app.wait(400)
    lo = asm.world_point(qa, (-20, 10, 5))
    hi = asm.world_point(qa, (20, 10, 5))
    p0, a, p1, b = projected_ends(lay, j)
    check("captured: the projected line where the plate is", close(a, lo[:2], 1e-5) and close(b, hi[:2], 1e-5), (a, b, lo, hi))
    check("captured: the circle held to it", close(lay.points[c.center], [a[0] + 10, a[1] + 20], 1e-5), (lay.points[c.center], a))
    check("captured: still solved, no errors", lay.status()["solved"] and asm.errors == {}, (lay.status(), asm.errors))
    cc.app.screenshot(os.path.join(SHOTS, "ref_sketch_follow_drag.png"), -1)

    # ---- 3. A slider jogged and captured: the same.
    asm.joint("S", "slider", a=qb, b=qa, axis="x")
    key = next(x["key"] for x in asm.joints if x["name"] == "S")
    cc.app.wait(300)
    cc.app.select([{"kind": "reference", "id": "joint:" + key}])
    cc.app.wait(200)
    jog = cc.app.ui_state().get("jog") or {}
    arrow = next((h for h in jog.get("handles", []) if h["kind"] == "arrow"), None)
    check("the slider's arrow shows", arrow is not None, jog)
    before = asm.joint_value("S")
    if arrow:
        kx, ky = arrow["knob"]
        cc.app.mouse("move", kx, ky)
        cc.app.mouse("press", kx, ky)
        for mm in (5, 12, 20):
            pt = cc.app.project(tuple(arrow["center"][i] + arrow["axis"][i] * (arrow["length"] + mm) for i in range(3)))
            cc.app.mouse("drag", pt[0], pt[1])
        cc.app.mouse("release", pt[0], pt[1])
        cc.app.wait(300)
    check("jogged", abs(asm.joint_value("S") - before) > 5, (before, asm.joint_value("S")))
    cc.app.select([])
    cc.app.command("capture_position")
    cc.app.wait(400)
    lo = asm.world_point(qa, (-20, 10, 5))
    hi = asm.world_point(qa, (20, 10, 5))
    p0, a, p1, b = projected_ends(lay, j)
    check("jogged and captured: the projected line follows", close(a, lo[:2], 1e-5) and close(b, hi[:2], 1e-5), (a, b, lo, hi))
    check("jogged and captured: the circle with it", close(lay.points[c.center], [a[0] + 10, a[1] + 20], 1e-5), lay.points[c.center])
    rig = os.path.join(D, "Rig.cca")
    asm.save(rig)

    # ---- 4. The part takes the sketch in (projecting the bar instead: the plate's own edge would sit still relative to it).
    lay2 = asm.sketch("Bars", "XY")
    eb = asm.edges(owned(qb), occurrence=qb).parallel("X").max("Y").max("Z").first
    lay2.project(eb["body"] + "@" + str(qb), edges=[eb])
    asm.save(rig)
    p = cc.open(plate)
    cc.app.wait(300)
    s = p.sketch_from_assembly(rig, "Bars")
    s.line((0, 0), (5, 5))
    p.save(plate)
    cc.app.wait(1400)   # (the browser asks the files once a second)

    def ends_here():
        sk = p.sketch_of(s.id)
        f = [x for x in json.loads(p._doc.definition_json())["features"] if x["id"] == s.id][0]["data"]["plane"]["frame"]
        o, xd, n = f["origin"], f["x"], f["normal"]
        yd = [n[1] * xd[2] - n[2] * xd[1], n[2] * xd[0] - n[0] * xd[2], n[0] * xd[1] - n[1] * xd[0]]
        out = []
        for cv in sk.curves:
            if cv["id"].startswith("asm.") and cv["type"] == "line":
                out.append(sorted(tuple(round(o[k] + sk.points[q][0] * xd[k] + sk.points[q][1] * yd[k], 5) + 0.0 for k in range(3))
                                  for q in (cv["p0"], cv["p1"])))
        return sorted(out)

    first = ends_here()
    check("taken in", len(first) == 1, first)

    # ---- 5. In the assembly the plate slides on (the bar's projection stands still in the world, so it moves relative to
    # the plate); saved: in the part nothing's flagged and nothing changes on its own.
    asm.drive("S", asm.joint_value("S") + 15)
    asm.save(rig)
    cc.app.wait(1500)
    row = sketch_row(s.id)
    refs = [r for r in p.references if r["type"] == "assembly_sketch"]
    check("the reference is linked, not out of date", [r["state"] for r in refs] == ["linked"], refs)
    check("its row isn't marked out of date", row is not None and "Out of date" not in row.get("tip", ""), row)
    check("no Update All", not cc.app.visible_widget("browser:update_all"))
    check("the bell says nothing of it", not any("Bars" in n for n in json.dumps(cc.app.notifications()).split("\\n")), cc.app.notifications())
    check("the sketch as it was", ends_here() == first, (ends_here(), first))
    check("a plain Update button on its row", cc.app.visible_widget("browser:update_sketch:" + s.id))
    menu = [i["text"] for i in cc.app.context_menu("browser:tree", row="sketch:" + s.id)]
    check("Update from Assembly in its menu", "Update from Assembly" in menu, menu)
    plain = [i["text"] for i in cc.app.context_menu("browser:tree", row="sketch:" + p.sketch_of("sk").id)]
    check("not in an ordinary sketch's", "Update from Assembly" not in plain, plain)
    cc.app.screenshot(os.path.join(SHOTS, "ref_sketch_follow_part.png"), -1)

    # ---- 6. Update from Assembly: the bar's edge where it is relative to the plate now (15 mm along -X), its own line kept.
    depth = p._doc.undo_depth
    cc.app.context_menu("browser:tree", row="sketch:" + s.id, entry="Update from Assembly")
    cc.app.wait(800)
    now = ends_here()
    shifted = [sorted((round(q[0] - 15, 5) + 0.0, q[1], q[2]) for q in seg) for seg in first]
    check("updated: the bar's edge 15 mm along -X in the plate's space", len(now) == 1 and all(
        close(x, y, 1e-4) for x, y in zip(now[0], shifted[0])), (now, shifted))
    check("updated: the part's own line kept", len([k for k in p.sketch_of(s.id).points if not k.startswith("asm.")]) >= 2)
    check("updated: one undo step", p._doc.undo_depth == depth + 1, (depth, p._doc.undo_depth))
    check("updated: still linked", [r["state"] for r in p.references if r["type"] == "assembly_sketch"] == ["linked"])
    # ---- 7. The row's button does the same (moved again first).
    asm.drive("S", asm.joint_value("S") + 10)
    asm.save(rig)
    cc.app.wait(1500)
    cc.app.mouse("click", 5, 5, widget="browser:update_sketch:" + s.id)
    cc.app.wait(800)
    again = ends_here()
    shifted2 = [sorted((round(q[0] - 10, 5) + 0.0, q[1], q[2]) for q in seg) for seg in now]
    check("the row's button: 10 mm further", len(again) == 1 and all(close(x, y, 1e-4) for x, y in zip(again[0], shifted2[0])),
          (again, shifted2))
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
    traceback.print_exc()
shutil.rmtree(D, ignore_errors=True)
print("RESULT", json.dumps({"checks": len(checks), "failed": failed, "ok": not failed}))
cc.app.quit()

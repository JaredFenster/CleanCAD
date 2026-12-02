# A sub-assembly inserted flexible (Project.cpp applyFlexibleInsert, SolidWorks' Solve as Flexible): its parts and joints
# come in as the parent's own, so its joints move there; inserted rigid (the default) they stay as it was saved.
import os
import tempfile

import pytest

import cleancad as cc


def parts(folder):
    p = cc.Design("plate", show=False)
    s = p.sketch("s", "XY")
    s.rect_center((0, 0), 60, 40)
    p.extrude("Plate", s, 10)
    p.save(os.path.join(folder, "plate.ccd"))
    q = cc.Design("arm", show=False)
    s = q.sketch("s", "XY")
    s.rect_center((15, 0), 40, 6)
    q.extrude("Arm", s, 4)
    q.save(os.path.join(folder, "arm.ccd"))


def sub_assembly(folder, extra=None):
    a = cc.Design("hinge", kind="assembly", show=False)
    base = a.insert_design(os.path.join(folder, "plate.ccd"), grounded=True)
    arm = a.insert_design(os.path.join(folder, "arm.ccd"), transform=(0, 0, 10))
    top = a.faces("Body1", occurrence=base).normal("+Z").max("Z").first
    a.joint("Turn", "revolute", a=top, b=arm, angle="30 deg")
    if extra:
        extra(a)
    path = os.path.join(folder, "hinge.cca")
    a.save(path)
    return a, path


def arm_box(d):
    arms = [b for b in d.bodies if b["name"] == "Body1" and abs((b["bbox"][1][2] - b["bbox"][0][2]) - 4) < 1e-6]
    return [[round(v, 4) for v in c] for c in arms[0]["bbox"]]


def placed(d, name):
    return [o for o in d.assembly()["occurrences"] if o["name"].startswith(name)]


def test_a_flexible_sub_assembly_moves_in_its_parent():
    folder = tempfile.mkdtemp()
    parts(folder)
    sub, path = sub_assembly(folder)
    top = cc.Design("cell", kind="assembly", show=False)
    rigid = top.insert_design(path, grounded=True)
    assert top.joints == []   # (rigid: a snapshot of its bodies, its joints frozen)
    flex = top.insert_design(path, transform=(200, 0, 0), grounded=True, flexible=True)
    joints = top.joints
    assert len(joints) == 1 and joints[0]["name"].startswith("Turn"), joints
    # As it was in its own file, 200 mm along.
    arm_sub = [o for o in sub.assembly()["occurrences"] if o["name"].startswith("arm")][0]["transform"]
    arm_here = [o for o in placed(top, "arm") if o["path"].count("/") == 1][0]["transform"]
    assert [round(v, 6) for v in arm_here] == [round(v + (200 if i == 3 else 0), 6) for i, v in enumerate(arm_sub)]
    # Driven here, it turns, the plate stays.
    plate_before = [o["transform"] for o in placed(top, "plate")]
    r = top.drive(joints[0]["name"], 90)
    assert r["ok"], r
    arm_now = [o for o in placed(top, "arm") if o["path"].count("/") == 1][0]["transform"]
    assert sub.drive("Turn", 90)["ok"]
    arm_sub = [o for o in sub.assembly()["occurrences"] if o["name"].startswith("arm")][0]["transform"]
    assert [round(v, 6) for v in arm_now] == [round(v + (200 if i == 3 else 0), 6) for i, v in enumerate(arm_sub)], (arm_now, arm_sub)
    assert abs(arm_now[0] - arm_here[0]) > 0.1   # (it did turn)
    assert [o["transform"] for o in placed(top, "plate")] == plate_before
    # Its parts are linked to their own files: a changed part comes in by Update.
    p = cc.open(os.path.join(folder, "arm.ccd"))
    p.edit("Arm", distance="8 mm")
    p.bodies
    p.save(p.path if hasattr(p, "path") and p.path else os.path.join(folder, "arm.ccd"))
    assert any(r["state"] == "out_of_date" for r in top.references), top.references
    top.update_references()
    assert any(abs((b["bbox"][1][2] - b["bbox"][0][2]) - 8) < 1e-6 for b in top.bodies), [b["bbox"] for b in top.bodies]


def test_what_a_flexible_insert_cant_bring_is_refused_by_name():
    folder = tempfile.mkdtemp()
    parts(folder)
    def layout(a):
        a.plane("Mid", base="XY", offset="5 mm")   # (a plane comes across)
        a.sketch("Layout", "XY").line((0, 0), (10, 0))   # (a reference sketch doesn't)
    _, path = sub_assembly(folder, extra=layout)
    top = cc.Design("cell2", kind="assembly", show=False)
    with pytest.raises(Exception) as e:
        top.insert_design(path, flexible=True)
    assert "Layout" in str(e.value) and "rigid" in str(e.value), e.value
    assert top.occurrences == []   # (nothing of it left)
    top.insert_design(path)   # rigid, as ever
    assert len(top.occurrences) == 1

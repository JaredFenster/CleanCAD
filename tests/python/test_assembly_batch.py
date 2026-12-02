# An assembly changed in place, not rebuilt: many parts placed in one op batch (insert_many), a part moved, deleted or swapped
# (replace_occurrence) and a reference updated without building the parts around it, named poses that only place things.

# after it (each inserted part's snapshot read and meshed again), and a script that waited for each insert's rebuild did so
# 259 times.
import math
import os

import pytest

import cleancad as cc


def built():
    return cc._native.features_built_ever()


def part(tmp_path, name, size=(10, 10, 5), color=None):
    p = cc.Design(name, show=False)
    s = p.sketch("s", "XY")
    s.rect((0, 0), size[:2])
    p.extrude("E", s, size[2])
    if color:
        p.appearance(p.bodies[0]["id"], color)
    path = str(tmp_path / (name + ".ccd"))
    _ = p.bodies
    p.save(path)
    return path


def three_parts(tmp_path):
    return [part(tmp_path, "P%d" % i, (10 + i, 10, 5)) for i in range(3)]


def test_insert_many_is_one_undo_step_and_reads_each_file_once(tmp_path):
    a_, b_, c_ = three_parts(tmp_path)
    a = cc.Design("A", kind="assembly", show=False)
    g0 = a._doc.generation
    items = [(a_, (0, 0, 0), "A:1"), (b_, (20, 0, 0)), {"path": a_, "transform": (40, 0, 0), "name": "A:2", "grounded": True},
             {"path": c_, "transform": {"x": 60, "rz": 90}}, (c_, None, "C:2")]
    placed = a.insert_many(items)
    assert [p.name for p in placed] == ["A:1", "P1:1", "A:2", "P2:1", "C:2"]
    assert placed[0].component == placed[2].component and placed[3].component == placed[4].component
    # Three files, three ops each (component.create, feature.add, component.activate); the repeats an occurrence.add each.
    assert a._doc.generation - g0 == 3 * 3 + 2
    occ = {o["name"]: o for o in a.occurrences}
    assert occ["A:2"]["grounded"] and occ["A:2"]["transform"][3] == pytest.approx(40)
    assert occ["P2:1"]["transform"][3] == pytest.approx(60)
    assert len(a.references) == 3
    # One rebuild, of the three inserted designs.
    assert a.info()["built"] == 3
    assert a._doc.undo_label == "Insert 5 designs"
    a.undo()
    assert a.occurrences == []
    a.redo()
    assert len(a.occurrences) == 5


def test_insert_many_places_a_file_inserted_already_again(tmp_path):
    a_, b_, _ = three_parts(tmp_path)
    a = cc.Design("A", kind="assembly", show=False)
    first = a.insert_design(a_, name="A:1")
    g0 = a._doc.generation
    placed = a.insert_many([(a_, (30, 0, 0), "A:2")])
    assert a._doc.generation - g0 == 1
    assert placed[0].component == first.component


def test_insert_many_refuses_a_missing_file_and_places_nothing(tmp_path):
    a_, _, _ = three_parts(tmp_path)
    a = cc.Design("A", kind="assembly", show=False)
    with pytest.raises(cc.OpError, match="item 2"):
        a.insert_many([a_, str(tmp_path / "nothing.ccd")])
    assert a.occurrences == []


def ten_in_a_row(tmp_path, n=10):
    paths = [part(tmp_path, "Q%d" % i, (5 + i, 5, 3)) for i in range(n)]
    a = cc.Design("Row", kind="assembly", show=False)
    placed = a.insert_many([(p, (20 * i, 0, 0), None, True) for i, p in enumerate(paths)])
    _ = a.bodies
    return a, paths, placed


def test_moving_a_part_builds_nothing(tmp_path):
    a, _, placed = ten_in_a_row(tmp_path)
    n = built()
    a.move_occurrence(placed[3], x=7, relative=True)
    _ = a.bodies
    assert built() == n
    assert a.world(placed[3])[3] == pytest.approx(67)


def test_deleting_an_early_part_rebuilds_none_after_it(tmp_path):
    a, _, placed = ten_in_a_row(tmp_path)
    volumes = {b["id"]: b["volume"] for b in a.bodies}
    n = built()
    a.delete_occurrence(placed[1])   # (its component and inserted design go: every insert after it has a new chain key)
    info = a.info()
    assert built() == n, "inserted designs after it were built again"
    assert info["carried"] == 8
    assert len(a.occurrences) == 9
    for b in a.bodies:
        assert b["volume"] == pytest.approx(volumes[b["id"]])
    a.undo()
    _ = a.bodies
    assert built() == n
    assert len(a.occurrences) == 10


def test_deleting_a_part_straight_after_opening_builds_nothing(tmp_path):
    a, _, placed = ten_in_a_row(tmp_path)
    path = str(tmp_path / "Row.cca")
    a.save(path)
    n = built()
    b = cc.open(path, show=False)
    _ = b.bodies
    assert built() == n   # (opened from its kept state)
    b.delete_occurrence(str(placed[1]))
    info = b.info()
    assert built() == n, "what the kept state held was built again"
    assert info["carried"] == 9   # (the one before it too: it had no state of its own, only the file's)
    assert len(b.bodies) == 9


def test_updating_one_part_builds_only_that_part(tmp_path):
    a, paths, placed = ten_in_a_row(tmp_path)
    p = cc.open(paths[2], show=False)
    p.edit("E", distance="9 mm")
    _ = p.bodies
    p.save(paths[2])
    assert [r["state"] for r in a.references].count("out_of_date") == 1
    n = built()
    r = a.update_references()
    _ = a.bodies
    assert r["updated"] == ["Q2"]
    assert built() - n == 1, built() - n
    assert a.info()["carried"] == 7
    assert sorted(round(b["bbox"][1][2], 6) for b in a.bodies) == [3] * 9 + [9]


def test_replace_one_occurrence_keeps_its_name_and_place(tmp_path):
    a_, b_, c_ = three_parts(tmp_path)
    a = cc.Design("A", kind="assembly", show=False)
    p = a.insert_many([(a_, (0, 0, 0), "Left"), (a_, (50, 0, 5), "Right", True)])
    r = a.replace_occurrence("Right", b_)
    occ = {o["name"]: o for o in a.occurrences}
    assert set(occ) == {"Left", "Right"}
    assert occ["Right"]["component"] == r["component"] != occ["Left"]["component"]
    assert occ["Right"]["grounded"] and occ["Right"]["transform"][3] == pytest.approx(50)
    assert occ["Right"]["path"] == str(p[1])   # the same occurrence
    bodies = sorted(b["volume"] for b in a.bodies)
    assert bodies == pytest.approx(sorted([10 * 10 * 5, 11 * 10 * 5]))
    assert a._doc.undo_label == "Replace Right"
    # Again, to a design inserted already: no file read, the occurrence moved over.
    r2 = a.replace_occurrence("Right", a_)
    assert r2["component"] == occ["Left"]["component"]
    a.undo()
    a.undo()
    assert {o["component"] for o in a.occurrences} == {occ["Left"]["component"]}


def test_replace_every_occurrence_swaps_the_component_in_place(tmp_path):
    a_, b_, _ = three_parts(tmp_path)
    a = cc.Design("A", kind="assembly", show=False)
    p = a.insert_many([(a_, (0, 0, 0), "One"), (a_, (50, 0, 0), "Two")])
    a.replace_occurrence("One", b_, all=True)
    comps = {o["component"] for o in a.occurrences}
    assert comps == {p[0].component}
    assert {c["name"] for c in a.components if c["id"]} == {"P1"}
    assert sorted(b["volume"] for b in a.bodies) == pytest.approx([11 * 10 * 5])
    assert [r["path"] for r in a.references] == [os.path.realpath(b_).replace("\\", "/")] or len(a.references) == 1


def lid_assembly(tmp_path):
    base = part(tmp_path, "Base", (40, 20, 5))
    lid = part(tmp_path, "Lid", (40, 20, 2))
    a = cc.Design("Box", kind="assembly", show=False)
    qb, ql = a.insert_many([(base, None, "Base:1", True), (lid, (0, 0, 5), "Lid:1")])
    # The lid hinged along the base's back top edge (y 20, z 5), along X.
    a.as_built_joint("Hinge", "revolute", a=qb, b=ql, origin=a.origin(point=(0, 20, 5), z=(1, 0, 0), x=(0, 1, 0)),
                     limits={"rotation": ("0 deg", "120 deg", "0 deg")})
    return a, ql


def test_named_poses_switch_without_building(tmp_path):
    a, lid = lid_assembly(tmp_path)
    a.save_pose("closed")
    a.drive("Hinge", 90)
    open_corner = a.world_point(lid, (0, 0, 0))
    a.save_pose("open 90")
    assert [p["name"] for p in a.poses] == ["closed", "open 90"]
    assert a.poses[1]["joints"] and list(a.poses[1]["joints"].values())[0][0] == pytest.approx(90)
    n = built()
    a.pose("closed")
    assert a.joint_value("Hinge") == pytest.approx(0, abs=1e-6)
    assert a.world_point(lid, (0, 0, 0)) == pytest.approx([0, 0, 5], abs=1e-6)
    assert a._doc.undo_label == "Pose closed"
    a.pose("open 90")
    assert a.joint_value("Hinge") == pytest.approx(90)
    assert a.world_point(lid, (0, 0, 0)) == pytest.approx(open_corner, abs=1e-6)
    assert built() == n
    a.undo()
    assert a.joint_value("Hinge") == pytest.approx(0, abs=1e-6)
    # Kept in the file.
    path = str(tmp_path / "Box.cca")
    a.save(path)
    b = cc.open(path, show=False)
    assert [p["name"] for p in b.poses] == ["closed", "open 90"]
    b.pose("open 90")
    assert b.joint_value("Hinge") == pytest.approx(90)
    b.rename_pose("open 90", "open")
    b.delete_pose("closed")
    assert [p["name"] for p in b.poses] == ["open"]
    with pytest.raises(cc.OpError, match="no pose"):
        b.pose("closed")


def test_a_pose_keeps_a_move_not_captured(tmp_path):
    a, lid = lid_assembly(tmp_path)
    a.drive("Hinge", 45, commit=False)
    assert a.position_pending
    a.save_pose("half")
    a.revert_position()
    a.pose("half")
    assert a.joint_value("Hinge") == pytest.approx(45)


def coloured_step(tmp_path):
    d = cc.Design("C", show=False)
    s = d.sketch("s", "XY")
    s.rect((0, 0), (10, 10))
    d.extrude("E", s, 4)
    d.appearance(d.bodies[0]["id"], "#c03020")
    path = str(tmp_path / "c.step")
    d.export(path)
    return path


def test_import_without_colours(tmp_path):
    path = coloured_step(tmp_path)
    d = cc.Design("I", show=False)
    d.import_file(path)
    assert d.bodies[0].get("color") == "#c03020"
    e = cc.Design("J", show=False)
    e.import_file(path, colors=False)
    assert not e.bodies[0].get("color")
    f = cc.Design("K", show=False)
    f.import_file(path, as_assembly=True, colors=False)
    assert not any(b.get("color") for b in f.bodies)


def detailed_part(tmp_path):
    """A case (a box with a closed cavity: two solids, the inside one hidden), a 0.5 mm round on the outside, and a pin in the
    cavity (hidden), exported as one STEP."""
    d = cc.Design("Detailed", show=False)
    s = d.sketch("s", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("Case", s, 20)
    case = d.bodies[0]["id"]
    d.fillet("R", d.edges(case).parallel("Z").max("X"), "0.5 mm")
    s2 = d.sketch("cav", "XY")
    s2.rect((5, 5), (35, 25))
    d.extrude("Cavity", s2, 10, start_offset="5 mm", op="cut")
    s3 = d.sketch("pin", "XY")
    s3.circle((20, 15), d=4)
    d.extrude("Pin", s3, 6, start_offset="7 mm", op="new")
    assert len(d.bodies) == 2, d.errors
    path = str(tmp_path / "detailed.step")
    d.export(path)
    return path


def test_simplified_import_drops_what_is_inside_and_small_rounds(tmp_path):
    path = detailed_part(tmp_path)
    full = cc.Design("Full", show=False)
    full.import_file(path)
    faces_full = sum(b["faces"] for b in full.bodies)
    d = cc.Design("Light", show=False)
    r = d.import_file(path, simplify=True)
    s = r["simplified"]
    assert s["hidden"] == 1 and s["bodies_out"] == 1
    assert s["removed"]["fillets"] >= 1
    assert len(d.bodies) == 1
    assert sum(b["faces"] for b in d.bodies) < faces_full
    # The case is the case, its round gone (a sharp corner: a hair more volume).
    case_full = max(b["volume"] for b in full.bodies)
    assert d.bodies[0]["volume"] == pytest.approx(case_full, rel=1e-3)
    # The file's own model kept: suppressed, and its configuration.
    assert [c["name"] for c in d.configurations] == ["Default", "Full"]
    assert r["full_feature"] == "detailed (full)"
    d.activate_configuration("Full")
    assert len(d.bodies) == 2
    assert sum(b["faces"] for b in d.bodies) == faces_full
    d.activate_configuration("Default")
    assert len(d.bodies) == 1


def test_simplified_insert_and_the_full_configuration(tmp_path):
    step = detailed_part(tmp_path)
    p = cc.Design("Servo", show=False)
    p.import_file(step)
    path = str(tmp_path / "Servo.ccd")
    _ = p.bodies
    p.save(path)
    a = cc.Design("A", kind="assembly", show=False)
    light = a.insert_design(path, simplify=True)
    whole = a.insert_design(path, transform=(100, 0, 0))
    assert light.component != whole.component   # (a simplified insert is a component of its own)
    by = {}
    for b in a.bodies:
        by.setdefault(b["createdBy"], []).append(b)
    assert sorted(len(v) for v in by.values()) == [1, 2]
    # An imported simplified part placed whole by its Full configuration.
    q = cc.Design("Q", show=False)
    q.import_file(step, simplify="hidden")
    qp = str(tmp_path / "Q.ccd")
    _ = q.bodies
    q.save(qp)
    b = cc.Design("B", kind="assembly", show=False)
    b.insert_design(qp)
    b.insert_design(qp, configuration="Full", transform=(100, 0, 0))
    assert sorted(len([x for x in b.bodies if x["createdBy"] == f]) for f in {x["createdBy"] for x in b.bodies}) == [1, 2]

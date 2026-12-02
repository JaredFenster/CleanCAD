"""Joint-driven envelopes: live sampling, persistence, export and invalid routes."""
import math
from collections import Counter

import cleancad as cc
from cleancad import deformation as fd
import pytest


def mechanism(kind="slider"):
    d = cc.Design("Deformation test", show=False)
    ground = d.component("Ground")
    d.box("Base", 4, 4, 1)
    d.activate()
    arm = d.component("Arm")
    d.box("Arm", 8, 2, 1)
    d.activate()
    d.ground(ground)
    d.as_built_joint("Actuator", kind, ground, arm, origin=d.origin(point=(0, 0, 0), z=(0, 0, 1)))
    return d, arm


def spring(d, arm):
    return fd.spring(d, "Spring", start=(0, 0, 0), end=fd.anchor((0, 0, 30), occurrence=arm),
                     radius=4, wire_diameter=.8, turns=6)


def test_live_spring_keeps_wire_radius_and_does_not_rebuild():
    d, arm = mechanism()
    s = spring(d, arm)
    a = s.sample(mesh=True)
    before = d._definition()
    stats = d.build_stats()
    assert d.drive("Actuator", 20, commit=False)["ok"]
    b = s.sample(mesh=True)
    assert b["span_mm"] == pytest.approx(50)
    assert b["diameter_mm"] == .8
    assert b["triangles"] == a["triangles"]
    assert b["mesh"]["triangles"] == a["mesh"]["triangles"]
    assert b["bounds_max_mm"][2] > a["bounds_max_mm"][2] + 19
    assert b["length_mm"] == pytest.approx(math.hypot(6*8*math.pi, 50), rel=.002)
    assert d._definition() == before
    assert d.build_stats()["features_built"] == stats["features_built"]
    # The tube's 12-vertex cross-section remains radius .4 at every sample.
    for ring in (0, 37, 100):
        center = b["centerline"][ring]
        for v in b["mesh"]["points"][ring*12:(ring+1)*12]:
            assert math.dist(v, center) == pytest.approx(.4, abs=3e-6)
    d.revert_position()
    assert s.sample()["span_mm"] == pytest.approx(30)


def test_cable_controls_follow_pivot_and_render_pending_pose():
    d, arm = mechanism("revolute")
    c = fd.cable(d, "Harness", points=[fd.anchor((-30, 0, 3), tangent=(8, 0, 0)), (-10, 0, 3),
                 fd.anchor((10, 0, 3), occurrence=arm), fd.anchor((30, 0, 3), occurrence=arm, tangent=(8, 0, 0))], diameter=1.2)
    before = c.sample()
    png = cc.view.render(d, size=(240, 180), view="top", edges=False)
    d.drive("Actuator", 80, commit=False)
    after = c.sample()
    assert after["centerline"][0] == before["centerline"][0]
    assert after["centerline"][-1] == pytest.approx([30*math.cos(math.radians(80)), 30*math.sin(math.radians(80)), 3])
    assert after["centerline"][48] == pytest.approx([10*math.cos(math.radians(80)), 10*math.sin(math.radians(80)), 3])
    pending = cc.view.render(d, size=(240, 180), view="top", edges=False)
    assert pending != png
    d.capture_position()
    assert cc.view.render(d, size=(240, 180), view="top", edges=False) == pending
    d.undo()
    assert c.sample()["centerline"][-1] == pytest.approx(before["centerline"][-1])


def test_drivers_stable_after_rename_and_save(tmp_path):
    d, arm = mechanism()
    s = fd.spring(d, "Driven", start=(10, 0, 0), end=(10, 0, 30), radius=3, wire_diameter=.6, turns=5,
                  drivers={"length": fd.driver("Actuator", scale=2, offset=30, min=10, max=60)})
    d.rename("Actuator", "Renamed actuator")
    d.drive("Renamed actuator", 20)
    assert s.sample()["span_mm"] == pytest.approx(60)
    assert not d.errors
    path = tmp_path / "deformation.ccd"
    d.save(path)
    other = cc.open(path, show=False)
    assert fd.get(other, "Driven").sample()["span_mm"] == pytest.approx(60)
    other.drive("Renamed actuator", -5, commit=False)
    assert fd.get(other, "Driven").sample()["span_mm"] == pytest.approx(20)
    assert len(fd.all_deformations(other)) == 1


def test_angular_driver_and_local_anchor_offset():
    d, arm = mechanism("revolute")
    c = fd.cable(d, "Actuated control", points=[(0, 0, 5), fd.anchor((20, 0, 5), direction=(0, 0, 1),
                 drive=fd.driver("Actuator", scale=.1))], diameter=1)
    s = fd.spring(d, "Torsion", start=(40, 0, 0), end=(40, 0, 10), radius=3, wire_diameter=.6, turns=3,
                  drivers={"phase": fd.driver("Actuator")})
    d.drive("Actuator", 90, commit=False)
    assert c.sample()["centerline"][-1] == pytest.approx([20, 0, 14])
    assert s.sample()["centerline"][0] == pytest.approx([40, 3, 0], abs=1e-7)


def test_edit_undo_and_bad_inputs_leave_design_intact():
    d, arm = mechanism()
    s = spring(d, arm)
    s.edit(diameter=1)
    assert s.sample()["diameter_mm"] == 1
    d.undo()
    assert s.sample()["diameter_mm"] == .8
    d.redo()
    assert s.sample()["diameter_mm"] == 1
    for changes in ({"samples": 1000000}, {"sides": 1}, {"diameter": -2}, {"turns": float("nan")},
                    {"anchors": [(0, 0, 0), (0, 0, 0)]}, {"drivers": {"length": fd.driver("Missing")}}):
        before = d._definition()
        with pytest.raises((ValueError, cc.OpError)):
            s.edit(**changes)
        assert d._definition() == before
    d.lock_joint("Actuator")
    with pytest.raises(cc.OpError, match="locked"):
        d.drive("Actuator", 10, commit=False)
    assert s.sample()["span_mm"] == pytest.approx(30)


def test_baked_mesh_watertight_and_export_is_live(tmp_path):
    d, arm = mechanism()
    s = spring(d, arm)
    d.drive("Actuator", 15, commit=False)
    before = d._definition()
    mesh = s.sample(mesh=True)["mesh"]
    # Weld cap vertices by position. Every geometric edge has two opposite uses.
    points = [tuple(p) for p in mesh["points"]]
    edges = Counter()
    for tri in mesh["triangles"]:
        for a, b in zip(tri, tri[1:] + tri[:1]):
            edges[points[a], points[b]] += 1
    assert all(count == 1 and edges[b, a] == 1 for (a, b), count in edges.items())
    part = s.bake()
    assert not part.errors and len(part.bodies) == 1
    path = tmp_path / "spring.stl"
    s.export_stl(path)
    assert path.stat().st_size > 1000
    imported = cc.Design("Imported", show=False)
    imported.import_file(path)
    assert not imported.errors
    # Native STL bounds carry the pending 45mm span, while the source remains pending.
    assert max(p[2] for p in mesh["points"]) > 45
    assert d.joint_value("Actuator") == pytest.approx(15)
    assert d._definition() == before


def test_deleted_attachment_reports_failure_instead_of_stale_geometry():
    d, arm = mechanism()
    s = spring(d, arm)
    d.delete_occurrence(arm)
    assert d.errors
    with pytest.raises(RuntimeError, match="not built|attachment"):
        s.sample()
    d.undo()
    assert s.sample()["span_mm"] == pytest.approx(30)


def test_overlap_warning_and_coincident_local_points():
    d, arm = mechanism()
    d.drive("Actuator", 30)
    s = fd.spring(d, "Local endpoints", start=(0, 0, 0), end=fd.anchor((0, 0, 0), occurrence=arm),
                  radius=4, wire_diameter=1, turns=8)
    assert s.sample()["span_mm"] == pytest.approx(30)
    d.drive("Actuator", 5, commit=False)
    assert any("overlap" in text.lower() for text in s.sample()["warnings"])


def test_real_assembly_and_nested_attachment(tmp_path):
    p = cc.Design("Part", show=False)
    p.box("Block", 4, 4, 2)
    part_path = tmp_path / "part.ccd"
    p.save(part_path)
    sub = cc.Design("Subassembly", kind="assembly", show=False)
    sub.insert_design(part_path)
    sub_path = tmp_path / "sub.cca"
    sub.save(sub_path)
    d = cc.Design("Machine", kind="assembly", show=False)
    ground = d.insert_design(part_path, grounded=True, name="Ground fixture")
    moving = d.insert_design(sub_path, flexible=True)
    d.as_built_joint("Hinge", "revolute", ground, moving, origin=d.origin(point=(0, 0, 0), z=(0, 0, 1)))
    # Inserted definitions remap local ids. Use the assembly's actual occurrence path.
    nested = next(o["path"] for o in d.occurrences if o["parent"] == str(moving))
    cable = fd.cable(d, "Harness", points=[(-20, 0, 5), fd.anchor((20, 0, 5), occurrence=nested)], diameter=1)
    d.drive("Hinge", 90, commit=False)
    assert cable.sample()["centerline"][-1] == pytest.approx([0, 20, 5], abs=1e-6)
    d.capture_position()
    path = tmp_path / "machine.cca"
    d.save(path)
    reopened = cc.open(path, show=False)
    assert not reopened.errors
    assert fd.get(reopened, "Harness").sample()["centerline"][-1] == pytest.approx([0, 20, 5], abs=1e-6)


def test_batch_creation_defers_builds():
    d = cc.Design("Bank", show=False)
    before = d.build_stats().get("features_built", 0)
    with d.batch("Bank", strict=True):
        for i in range(12):
            fd.spring(d, "Spring%d" % i, start=(i*10, 0, 0), end=(i*10, 0, 30),
                      radius=3, wire_diameter=.5, turns=5)
        assert d.build_stats().get("features_built", 0) == before
    assert len(fd.all_deformations(d)) == 12
    assert not d.errors


def test_downstream_mesh_edit_refuses_live_body():
    d, arm = mechanism()
    s = spring(d, arm)
    result = d.mesh_reduce("Reduce live spring", bodies=[s.body], ratio=.5)
    assert result.status == "error" and "bake" in " ".join(result.messages)
    d.undo()
    baked = s.bake()
    result = baked.mesh_reduce("Reduce snapshot", ratio=.5)
    assert result.status == "ok"


def test_suppression_and_rollback_exclude_live_recipe():
    d, arm = mechanism()
    s = spring(d, arm)
    d.suppress(s.id)
    with pytest.raises(RuntimeError, match="not built"):
        s.sample()
    assert cc.view.render(d, size=(120, 100))
    d.undo()
    d.rollback("Actuator")
    assert cc.view.render(d, size=(120, 100))
    d.rollback(None)
    assert s.sample()["span_mm"] == pytest.approx(30)


def test_spring_default_frame_does_not_flip_at_horizontal_axis():
    d, arm = mechanism("revolute")
    s = fd.spring(d, "Horizontal", start=(0, 0, 0), end=fd.anchor((30, 0, 0), occurrence=arm),
                  radius=4, wire_diameter=.6, turns=6)
    d.drive("Actuator", -.001, commit=False)
    before = s.sample()["centerline"]
    d.drive("Actuator", .001, commit=False)
    after = s.sample()["centerline"]
    assert max(math.dist(a, b) for a, b in zip(before, after)) < .002


def test_closed_loop_uses_solved_follower_and_named_poses():
    from test_joint_loops import four_bar, assert_closed
    d = cc.Design("Flexible loop", show=False)
    mechanism = four_bar(d)
    c = fd.cable(d, "Loop harness", points=[(-30, -30, 10),
                 fd.anchor((40, 0, 10), occurrence=mechanism["rocker"])], diameter=1)
    s = fd.spring(d, "Follower spring", start=(-20, -50, 0), end=(-20, -50, 30),
                  radius=3, wire_diameter=.5, turns=5,
                  drivers={"length": fd.driver("J3", scale=.1, offset=30)})
    d.save_pose("Initial")
    for angle in (10, 20, 30):
        d.drive("J1", angle, commit=False)
        assert_closed(d, mechanism)
        assert c.sample()["centerline"][-1] == pytest.approx(d.world_point(mechanism["rocker"], (40, 0, 10)))
        assert s.sample()["span_mm"] == pytest.approx(30+.1*d.joint_value("J3"))
    d.pose("Initial")
    assert s.sample()["span_mm"] == pytest.approx(30)

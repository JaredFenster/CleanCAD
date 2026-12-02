"""Clearance and coupling checks with analytic answers and private studies."""
import math

import cleancad as cc
import pytest
from cleancad import tendon as td


def mechanism():
    d = cc.Design("Coupling fixture", show=False)
    a = d.component("Fixed")
    d.box("Base", 5, 5, 2)
    d.activate()
    b = d.component("Rotating")
    d.box("Arm", 5, 2, 2)
    d.activate()
    d.ground(a)
    d.as_built_joint("Pitch", "revolute", a, b, origin=d.origin(point=(0, 0, 0), z=(0, 0, 1)))
    return d, b


def test_surface_and_tendon_gaps():
    d = cc.Design("Gaps", show=False)
    d.box("Obstacle", 10, 10, 10)
    t = td.create(d, "One", path=[td.anchor((-20, 0, 12)), td.anchor((20, 0, 12))])
    hits = t.clearance(margin=2)
    assert len(hits) == 1
    assert hits[0]["gap_mm"] == pytest.approx(1.6, abs=1e-5)
    td.create(d, "Two", path=[td.anchor((-20, 0, 13)), td.anchor((20, 0, 13))])
    hits = td.clearance(d)
    assert any({r["a"], r["b"]} == {"One", "Two"} and abs(r["gap_mm"] - .2) < 1e-5 for r in hits)


def test_signed_depth_through_and_inside_solid():
    d = cc.Design("Tube penetration", show=False)
    d.box("Block", 10, 10, 10)
    line = {"Cable": {"points": [(-20, 0, 5), (20, 0, 5)], "radius": .2}}
    assert d.clearance(polylines=line)[0]["distance"] == pytest.approx(-.2)
    result = d.clearance(polylines=line, penetration_step=.1)
    assert result[0]["distance"] == pytest.approx(-5.2, abs=.051)
    assert result[0]["method"] == "sampled-depth"
    line["Cable"]["points"] = [(-1, 0, 5), (1, 0, 5)]
    assert d.clearance(polylines=line, penetration_step=.1)[0]["distance"] == pytest.approx(-5.2, abs=.051)


def test_axis_length_constant_and_arc_moment_arm():
    d, b = mechanism()
    td.create(d, "On axis", path=[td.anchor((0, 0, 0)), td.anchor((20, 0, 0), occurrence=b)])
    # Fixed incoming tangent, pulley centred on pivot, and an outgoing point
    # rotating round that pivot. The two tangent spans keep their length.
    td.create(d, "Wrapped", path=[td.anchor((-20, -10, 0)), td.wrap((0, 0, 0), 10),
                                  td.anchor((20, 10, 0), occurrence=b)])
    before = d._definition()
    study = td.sweep(d, joint="Pitch", range=(-15, 15), samples=7, report=("length",)).result(20)
    axis = [r["length_mm"] for r in study if r["tendon"] == "On axis"]
    wrapped = [r["length_mm"] for r in study if r["tendon"] == "Wrapped"]
    assert max(axis) - min(axis) < 1e-7
    assert wrapped[-1] - wrapped[0] == pytest.approx(10 * math.radians(30), abs=1e-6)
    jac = td.jacobian(d, joints=["Pitch"])
    assert next(r for r in jac if r["tendon"] == "Wrapped")["moment_arm_mm_per_rad"] == pytest.approx(10, abs=1e-5)
    assert d._definition() == before and d.joint_value("Pitch") == 0


def test_private_study_keeps_pending_pose():
    d, b = mechanism()
    td.create(d, "Cable", path=[td.anchor((20, 0, 0)), td.anchor((10, 0, 0), occurrence=b)])
    d.drive("Pitch", 12, commit=False)
    assert d.position_pending
    td.jacobian(d, joints=["Pitch"])
    assert d.position_pending and d.joint_value("Pitch") == pytest.approx(12)


def test_joint_excursion_uses_explicit_ranges_without_editing_source():
    d, moving = mechanism()
    td.create(d, "On axis", path=[td.anchor((0, 0, 0)), td.anchor((20, 0, 0), occurrence=moving)])
    before = d._definition()
    with pytest.raises(ValueError, match="joint names"):
        td.joint_excursion(d, ranges={}, background=False)
    study = td.joint_excursion(d, ranges={"Pitch": (-15, 15)}, samples=3, background=False)
    assert len(study) == 1
    assert study[0]["joint"] == "Pitch"
    assert study[0]["change_mm"] == pytest.approx(0, abs=1e-7)
    assert not study[0]["flagged"]
    assert d._definition() == before and d.joint_value("Pitch") == 0


def test_native_body_tracks_committed_pose():
    d, b = mechanism()
    t = td.create(d, "Cable", path=[td.anchor((20, 0, 0)), td.anchor((10, 0, 0), occurrence=b)])
    for angle in (-20, 20, 0):
        d.drive("Pitch", angle)
        body = d.body("Cable")
        assert body["volume"] == pytest.approx(math.pi * .4 ** 2 * t.length(), rel=1e-5)


def test_cancel_sweep_leaves_source_unchanged():
    d, b = mechanism()
    td.create(d, "Cable", path=[td.anchor((20, 0, 0)), td.anchor((10, 0, 0), occurrence=b)])
    before = d._definition()
    job = td.sweep(d, joint="Pitch", samples=100000, report=("length",))
    assert job.cancel()
    assert job.wait(10) and job.status == "cancelled"
    with pytest.raises(cc.JobCancelled):
        job.result()
    assert d._definition() == before and d.joint_value("Pitch") == 0

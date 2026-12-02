"""Associative 3D projected curves: analytic geometry, trimming, downstream consumers and persistence."""
import math

import numpy as np
import pytest

import cleancad as cc


def crossed():
    d = cc.Design("Projected curves", show=False)
    a = d.sketch("Plan", "XY")
    a.line((0, 0), (10, 10))
    b = d.sketch("Elevation", "XZ")
    line = b.line((0, 0), (10, 5))
    return d, a, b, line


def points(curve):
    return np.asarray(curve.curves[0]["points"])


def cylindrical():
    d = cc.Design("Cylinder projection", show=False)
    d.cylinder("Cylinder", diameter=20, height=20)
    face = d.faces().type("cylinder").first
    s = d.sketch("Side", "XZ")
    s.line((-5, 10), (5, 10))
    return d, s, face


def test_two_sketches_make_the_exact_spatial_line_and_pipe():
    d, a, b, _ = crossed()
    c = d.projected_curve("Spatial", a, second_sketch=b)
    assert not d.errors, d.errors
    p = points(c)
    assert np.max(np.abs(p[:, 1] - p[:, 0])) < 1e-6
    assert np.max(np.abs(p[:, 2] - 0.5 * p[:, 0])) < 1e-6
    assert np.min(p[:, 0]) == pytest.approx(0, abs=1e-6)
    assert np.max(p[:, 0]) == pytest.approx(10, abs=1e-6)
    assert c.curves[0]["length"] == pytest.approx(15, abs=1e-6)
    d.pipe("Pipe", path=c, diameter=1)
    assert not d.errors, d.errors
    assert d.volume() == pytest.approx(math.pi * 0.25 * 15, rel=1e-5)


@pytest.mark.parametrize("reverse,both,count", [(False, False, 1), (True, False, 1), (False, True, 2)])
def test_cylinder_is_exact_and_direction_clips_the_other_side(reverse, both, count):
    d, s, face = cylindrical()
    c = d.projected_curve("On cylinder", s, faces=face, reverse=reverse, both_directions=both)
    assert not d.errors, d.errors
    assert len(c.curves) == count
    for curve in c.curves:
        p = np.asarray(curve["points"])
        assert np.max(np.abs(np.hypot(p[:, 0], p[:, 1]) - 10)) < 1e-5
        assert np.max(np.abs(p[:, 2] - 10)) < 1e-5
        assert curve["length"] == pytest.approx(10 * math.pi / 3, rel=1e-5)
        if not both:
            assert np.all(p[:, 1] > 0) if reverse else np.all(p[:, 1] < 0)
    assert len(d.bodies) == 1  # no faces split or solids added
    assert d.volume() == pytest.approx(2000 * math.pi, rel=1e-7)


def test_face_boundaries_trim_projection():
    d = cc.Design("Trimmed", show=False)
    d.box("Plate", length=10, width=10, height=5)
    top = d.faces().normal("+Z").first
    s = d.sketch("Long line", "XY")
    s.line((-20, 0), (20, 0))
    c = d.projected_curve("Trim", s, faces=top)
    assert not d.errors, d.errors
    assert c.curves[0]["length"] == pytest.approx(10, abs=1e-6)
    assert np.max(np.abs(points(c)[:, 2] - 5)) < 1e-6


def test_closed_and_disconnected_contours_ignore_construction():
    d = cc.Design("Contours", show=False)
    d.box("Plate", length=50, width=50, height=5)
    top = d.faces().normal("+Z").first
    s = d.sketch("Loops", "XY")
    s.circle((-10, 0), r=3)
    s.circle((10, 0), r=4)
    s.line((-20, 0), (20, 0), construction=True)
    c = d.projected_curve("Loops on face", s, faces=top)
    assert not d.errors, d.errors
    assert sorted(x["length"] for x in c.curves) == pytest.approx([6 * math.pi, 8 * math.pi], rel=1e-6)
    assert c.ref(0) != c.ref(1)
    with pytest.raises(ValueError, match="choose one"):
        _ = c.curve
    d.pipe("First loop", path=c.ref(0), diameter=0.5)
    assert not d.errors, d.errors


def test_source_edit_undo_redo_and_save_reopen(tmp_path):
    d, a, b, line = crossed()
    c = d.projected_curve("Spatial", a, second_sketch=b)
    ref = c.curve
    d.pipe("Pipe", path="Spatial", diameter=0.5)
    before = d.volume()
    b.translate([line], (0, 3))
    assert not d.errors, d.errors
    assert c.curve == ref
    # The first endpoint is constrained to the origin; moving the line raises its free end from 5 to 8.
    assert np.max(np.abs(points(c)[:, 2] - 0.8 * points(c)[:, 0])) < 1e-6
    d.undo()
    assert np.max(np.abs(points(c)[:, 2] - 0.5 * points(c)[:, 0])) < 1e-6
    d.redo()
    path = str(tmp_path / "projected.ccd")
    d.save(path)
    reopened = cc.open(path, show=False)
    assert not reopened.errors, reopened.errors
    assert reopened.projected_curves == d.projected_curves
    assert reopened.volume() == pytest.approx(d.volume(), rel=1e-6)
    assert reopened.volume() > before


def test_projection_follows_changed_target_face():
    d, s, face = cylindrical()
    c = d.projected_curve("Follower", s, faces=face)
    d.edit("Cylinder", diameter=24)
    assert not d.errors, d.errors
    assert np.max(np.abs(np.hypot(points(c)[:, 0], points(c)[:, 1]) - 12)) < 1e-5


def test_preview_does_not_add_feature():
    d, a, b, _ = crossed()
    count = len(d.timeline())
    preview = d.projected_curve("Preview", a, second_sketch=b, preview=True)
    assert len(d.timeline()) == count
    assert preview["errors"] == 0


def test_parallel_planes_and_missed_faces_have_actionable_errors():
    d, a, _, _ = crossed()
    other = d.sketch("Parallel", "XY")
    other.line((0, 0), (10, 5))
    d.projected_curve("Bad planes", a, second_sketch=other)
    assert "non-parallel" in str(d.errors)
    d, s, face = cylindrical()
    s.translate([s.curves[0]["id"]], (100, 0))
    d.projected_curve("Miss", s, faces=face)
    assert "does not reach" in str(d.errors)


def test_invalid_api_arguments_do_not_mutate_document():
    d, a, b, _ = crossed()
    count = len(d.timeline())
    for kwargs in ({}, {"faces": [], "second_sketch": b}, {"second_sketch": b, "reverse": True}):
        with pytest.raises(ValueError):
            d.projected_curve("Invalid", a, **kwargs)
    assert len(d.timeline()) == count
    other = cc.Design("Other document", show=False).sketch("Other", "XY")
    with pytest.raises(ValueError, match="belong to this design"):
        d.projected_curve("Foreign source", other, second_sketch=b)
    assert len(d.timeline()) == count


def test_spline_inputs_and_multiple_connected_edges():
    d = cc.Design("Spline projection", show=False)
    a = d.sketch("Plan", "XY")
    a.spline((0, 0), (3, 2), (7, -2), (10, 0))
    b = d.sketch("Elevation", "XZ")
    b.line((0, 1), (5, 1))
    b.line((5, 1), (10, 1))
    c = d.projected_curve("Spatial spline", a, second_sketch=b)
    assert not d.errors, d.errors
    assert len(c.curves) == 1
    p = points(c)
    assert np.max(np.abs(p[:, 2] - 1)) < 1e-5
    assert p[:, 0].min() == pytest.approx(0, abs=1e-5)
    assert p[:, 0].max() == pytest.approx(10, abs=1e-5)
    assert c.curves[0]["length"] > 10


def test_sketch_in_placed_component(tmp_path):
    d = cc.Design("Placed source", show=False)
    d.box("Plate", length=80, width=80, height=5)
    top = d.faces().normal("+Z").first
    part = d.component("Source part", transform={"x": 10, "y": 5, "rz": 90})
    s = d.sketch("Source", "XY")
    s.line((0, 0), (10, 0))
    d.activate()
    c = d.projected_curve("Placed projection", s, faces=top)
    assert not d.errors, d.errors
    p = points(c)
    assert np.max(np.abs(p[:, 0] - 10)) < 1e-6
    assert sorted([p[:, 1].min(), p[:, 1].max()]) == pytest.approx([5, 15], abs=1e-6)
    d.move_occurrence(part, x=20, y=5, rz=90)
    assert not d.errors, d.errors
    assert np.max(np.abs(points(c)[:, 0] - 20)) < 1e-6
    path = str(tmp_path / "placed.ccd")
    d.save(path)
    assert cc.open(path, show=False).projected_curves == d.projected_curves


def test_projected_curve_is_a_sweep_path():
    d = cc.Design("Projected sweep", show=False)
    a = d.sketch("Front", "XZ")
    a.line((2, 0), (2, 10))
    b = d.sketch("Right", "YZ")
    b.line((3, 0), (3, 10))
    c = d.projected_curve("Spine", a, second_sketch=b)
    s = d.sketch("Section", "XY")
    s.circle((2, 3), r=0.5)
    d.sweep("Sweep", s, c)
    assert not d.errors, d.errors
    assert d.volume() == pytest.approx(2.5 * math.pi, rel=1e-5)


def test_surface_body_and_custom_direction():
    d = cc.Design("Surface projection", show=False)
    base = d.sketch("Surface edge", "XZ")
    base.line((-10, 5), (10, 5))
    d.surface_extrude("Sheet", base, distance=20)
    s = d.sketch("Source", "XY")
    s.line((-8, -5), (8, -5))
    c = d.projected_curve("On sheet", s, faces=d.faces().first, direction="XY")
    assert not d.errors, d.errors
    assert c.curves[0]["length"] == pytest.approx(16, abs=1e-5)
    assert np.max(np.abs(points(c)[:, 2] - 5)) < 1e-6
    assert len(d.bodies) == 1 and d.bodies[0]["kind"] == "surface"


def test_holes_in_target_faces_leave_separate_curves():
    d = cc.Design("Holed projection", show=False)
    base = d.sketch("Ring", "XY")
    base.circle((0, 0), r=10)
    base.circle((0, 0), r=3)
    d.extrude("Ring solid", base, 5)
    s = d.sketch("Across", "XY")
    s.line((-15, 0), (15, 0))
    c = d.projected_curve("Trimmed", s, faces=d.faces().normal("+Z").first)
    assert not d.errors, d.errors
    assert len(c.curves) == 2
    assert [curve["length"] for curve in c.curves] == pytest.approx([7, 7], abs=1e-5)
    for curve in c.curves:
        assert min(abs(p[0]) for p in curve["points"]) >= 3 - 1e-6


def test_tangent_direction_is_refused_and_reverse_recovers():
    d, s, face = cylindrical()
    c = d.projected_curve("Direction", s, faces=face, direction="X")
    assert "sketch plane" in str(d.errors)
    d.edit(c, direction="Y", reverse=False)
    assert not d.errors, d.errors
    assert np.all(points(c)[:, 1] > 0)
    d.edit(c, reverse=True)
    assert not d.errors, d.errors
    assert np.all(points(c)[:, 1] < 0)

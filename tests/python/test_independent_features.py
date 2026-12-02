"""Reuse independent feature outputs without dropping real geometry dependencies."""
import math

import pytest

import cleancad as cc


def branches(count=6, show=False):
    d = cc.Design("Independent branches", show=show)
    d.param("width", "12 mm")
    d.param("height", "4 mm")
    d.box("First", length=10, width=8, height=3, center=(-30, 0))
    for i in range(count):
        s = d.sketch("Sketch%d" % i, "XY")
        with s.batch():
            s.rect_center((i * 25, 0), "width" if i == 0 else 12, 10)
            s.circle((i * 25, 0), d=4)
        d.extrude("Plate%d" % i, s, "height" if i == 0 else 4)
    d.cylinder("Last", diameter=6, height=5, center=(count * 25, 0))
    assert not d.errors
    return d


def volumes(d):
    return [d.measure(b)["volume"] for b in d.bodies]


@pytest.mark.parametrize("saved", [False, True])
def test_unrelated_edit_reuses_sketches_solids_and_tools(tmp_path, saved):
    d = branches()
    if saved:
        d.save(tmp_path / "branches.ccd")
        d = cc.open(tmp_path / "branches.ccd", show=False)
        assert d.info()["built"] == 0
    original = volumes(d)
    names = [b["name"] for b in d.bodies]
    before = d.build_stats()
    d.edit("First", height=7)
    stats = d.build_stats()
    assert stats["features_built"] - before["features_built"] == 1
    assert stats["features_carried"] - before["features_carried"] == 13
    assert volumes(d) == pytest.approx([560] + original[1:])
    assert [b["name"] for b in d.bodies] == names
    # Feature patterns need the cached tool, not only the body that appeared in the viewport.
    d.rectangular_pattern("Copies", features=["Plate1"], direction="Y", count=2, spacing=20)
    assert not d.errors and len(d.bodies) == len(original) + 1


def test_parameter_values_invalidate_only_their_own_branch():
    d = branches()
    original = volumes(d)
    for width, height in [(16, 6), (20, 3), (12, 4)]:
        before = d.build_stats()
        d.set(width=width, height=height)
        current = volumes(d)
        stats = d.build_stats()
        assert stats["features_built"] - before["features_built"] == (0 if (width, height) == (12, 4) else 2)
        assert current[1] == pytest.approx((width * 10 - math.pi * 4) * height)
        assert current[:1] + current[2:] == pytest.approx(original[:1] + original[2:])
        assert not d.errors


def test_suppressed_sketches_cannot_reuse_their_old_extrusion():
    d = branches(2)
    original = volumes(d)
    d.suppress("Sketch0")
    assert d._feature("Plate0") and d.errors
    assert len(d.bodies) == 3
    d.unsuppress("Sketch0")
    assert not d.errors and volumes(d) == pytest.approx(original)
    with pytest.raises(cc.OpError, match="doesn't exist"):
        d.edit("Sketch0", plane="missing plane")
    assert not d.errors and volumes(d) == pytest.approx(original)


def test_body_numbering_and_display_names_survive_deleted_predecessor():
    d = branches(2)
    d.rename_body("Body3", "Second plate")
    d.delete("First")
    assert [b["name"] for b in d.bodies] == ["Body1", "Second plate", "Body3"]
    assert not d.errors
    d.undo()
    assert [b["name"] for b in d.bodies] == ["Body1", "Body2", "Second plate", "Body4"]
    d.redo()
    assert len(d.bodies) == 3 and not d.errors


@pytest.mark.parametrize("saved", [False, True])
def test_cut_bodies_are_not_seeded_as_their_original_new_solids(tmp_path, saved):
    d = branches(2)
    d.cylinder("Cut", diameter=2, height=4, center=(4, 0), op="cut")
    expected = volumes(d)
    if saved:
        d.save(tmp_path / "cut.ccd")
        d = cc.open(tmp_path / "cut.ccd", show=False)
        d.info()
    d.edit("First", height=7)
    assert volumes(d) == pytest.approx([560] + expected[1:])
    assert not d.errors
    d.undo()
    assert volumes(d) == pytest.approx(expected)


def test_face_plane_projection_and_through_all_follow_changed_geometry():
    d = cc.Design("Dependent geometry", show=False)
    d.box("Base", length=20, width=10, height=4)
    top = d.faces("Body1").normal("+Z").max("Z").first
    face_sketch = d.sketch("On top", top)
    face_sketch.rect_center((0, 0), 2, 2)
    d.extrude("Boss", face_sketch, 2, op="join")
    projected = d.sketch("Projection", "XY")
    projected.project(d.bodies[0]["id"], outline=True)
    d.extrude("Projected solid", projected, 1)
    hole = d.sketch("Hole", "XY")
    hole.circle((7, 0), d=2)
    d.extrude("Through", hole, 1, op="cut", extent="all")
    d.edit("Base", height=9, length=24)
    assert face_sketch.frame["origin"][2] == pytest.approx(9)
    assert projected.profiles()[0]["area"] == pytest.approx(240)
    assert volumes(d) == pytest.approx([240 * 9 + 8 - math.pi * 9, 240 - math.pi])
    assert not d.errors


def test_construction_plane_sketch_tracks_plane_offset():
    d = cc.Design("Plane dependent", show=False)
    d.plane("Raised", base="XY", offset=2)
    s = d.sketch("S", "Raised")
    s.circle((0, 0), d=4)
    d.extrude("E", s, 3)
    d.edit("Raised", offset=8)
    assert s.frame["origin"][2] == pytest.approx(8)
    assert d.bodies[0]["bbox"][0][2] == pytest.approx(8, abs=1e-6)
    assert not d.errors

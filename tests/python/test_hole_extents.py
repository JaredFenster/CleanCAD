"""First-material and reference-limited hole extents."""
import math

import pytest

import cleancad as cc


def box(d, name, x0, x1, z, height, op="new"):
    p = d.plane(name + "Plane", "XY", offset=z) if z else "XY"
    s = d.sketch(name + "Outline", p)
    s.rect((x0, 0), (x1, 30))
    d.extrude(name, s, height, op=op)


def top(d):
    return d.faces().normal("+Z").max("Z").first


def hole_data(d):
    return next(f["data"] for f in d._definition()["features"] if f["type"] == "hole")


@pytest.mark.parametrize("bridge", [False, True])
def test_next_per_placement_across_gap(bridge):
    d = cc.Design("Two walls", show=False)
    box(d, "Base", 0, 40, 0, 5)
    if bridge:
        box(d, "Bridge", 0, 4, 5, 10, "join")
    box(d, "Roof", 0, 20, 15, 7, "join" if bridge else "new")
    assert len(d.bodies) == (1 if bridge else 2)
    base = d.volume()
    # The right hole starts across a gap, the left one must leave the bottom plate intact.
    s = d.sketch("Centers", d.plane("Start", "XY", offset=300))
    s.point((12, 12))
    s.point((30, 12))
    d.hole("H", s, diameter=4, extent="next")
    assert not d.errors
    assert d.volume() == pytest.approx(base - math.pi * 4 * (7 + 5))
    assert sorted(f["c"][2] for f in d.faces().type("cylinder")) == pytest.approx([2.5, 18.5])
    d.edit("H", extent="all")
    assert d.volume() == pytest.approx(base - math.pi * 4 * (7 + 5 + 5))
    d.undo()
    assert d.volume() == pytest.approx(base - math.pi * 4 * (7 + 5))


def test_depth_face_tracks_changes_and_reopens(tmp_path):
    d = cc.Design("Step", show=False)
    box(d, "Post", 0, 20, 0, 20)
    box(d, "Step", 20, 40, 0, 8, "join")
    target = d.faces().normal("+Z").min("Z").first
    d.hole("H", face=top(d), at=[(10, 15, 20)], diameter=4, to=target)
    assert not d.errors
    assert d.volume() == pytest.approx(600 * 28 - math.pi * 4 * 12)
    assert "face" in hole_data(d)["to"]
    path = str(tmp_path / "step.ccd")
    d.save(path)
    d = cc.open(path, show=False)
    d.edit("Step", distance=11)
    assert not d.errors
    assert d.volume() == pytest.approx(600 * 31 - math.pi * 4 * 9)
    d.edit("H", extent="next")
    assert "to" not in hole_data(d)
    assert d.volume() == pytest.approx(600 * 31 - math.pi * 4 * 20)


def test_switch_distance_to_plane_and_back():
    d = cc.Design("Plane depth", show=False)
    box(d, "Post", 2000, 2020, 0, 20)
    p = d.plane("Limit", "XY", offset=9)
    d.hole("H", face=top(d), at=[(2010, 15, 20)], diameter=4, depth=6, tip="flat")
    d.edit("H", to=p)
    assert not d.errors and "depth" not in hole_data(d)
    assert d.volume() == pytest.approx(600 * 20 - math.pi * 4 * 11)
    d.edit("H", extent="distance", depth=4)
    assert not d.errors and "to" not in hole_data(d)
    assert d.volume() == pytest.approx(600 * 20 - math.pi * 4 * 4)


@pytest.mark.parametrize("offset", [20, 30])
def test_zero_or_backwards_target_does_not_drill_through(offset):
    d = cc.Design("No reach", show=False)
    box(d, "Post", 0, 20, 0, 20)
    p = d.plane("Limit", "XY", offset=offset)
    d.hole("H", face=top(d), at=[(10, 15, 20)], diameter=4, to=p)
    assert d.errors and d.volume() == pytest.approx(600 * 20)

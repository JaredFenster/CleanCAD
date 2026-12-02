"""A midline closes a profile that's open without it, and splits none that's closed."""
import math

import pytest

import cleancad as cc


def half_section(d):
    # A stepped shaft's half section on XZ, open along the Z axis: the midline closes it.
    s = d.sketch("sk", "XZ")
    s.polyline((0, 0), (20, 0), (20, 10), (10, 10), (10, 30), (0, 30))
    axis = s.line((0, -5), (0, 35))
    return s, axis


def test_open_without_it():
    d = cc.Design("Open")
    s, axis = half_section(d)
    s.construction(axis)
    assert s.profiles() == []


def test_a_midline_closes_it_and_it_revolves():
    d = cc.Design("Shaft")
    s, axis = half_section(d)
    s.midline(axis)
    profiles = s.profiles()
    assert len(profiles) == 1, profiles
    assert profiles[0]["area"] == pytest.approx(20 * 10 + 10 * 20, rel=1e-6)
    d.revolve("R", s, "Z")
    assert not d.errors, d.errors
    expected = math.pi * (20 ** 2 * 10 + 10 ** 2 * 20)
    assert d.bodies[0]["volume"] == pytest.approx(expected, rel=1e-3)


def test_a_midline_through_a_closed_shape_leaves_it_whole():
    d = cc.Design("Sym")
    s = d.sketch("sk", "XY")
    s.rect_center((0, 0), 60, 40)
    m = s.line((0, -30), (0, 30))
    s.midline(m)
    profiles = s.profiles()
    assert len(profiles) == 1, profiles
    assert profiles[0]["area"] == pytest.approx(60 * 40, rel=1e-6)
    d.extrude("E", s, 5)
    assert d.bodies[0]["volume"] == pytest.approx(60 * 40 * 5, rel=1e-6)


def test_a_plain_construction_line_still_closes_nothing():
    d = cc.Design("Cons")
    s, axis = half_section(d)
    s.construction(axis)
    s.midline(axis, False)
    assert s.profiles() == []


def test_a_saved_design_with_a_midline_reopens_the_same(tmp_path):
    d = cc.Design("Shaft")
    s, axis = half_section(d)
    s.midline(axis)
    d.revolve("R", s, "Z")
    v = d.bodies[0]["volume"]
    path = str(tmp_path / "shaft.ccd")
    d.save(path)
    again = cc.open(path)
    assert again.bodies[0]["volume"] == pytest.approx(v, rel=1e-9)


def bearing_ring(d):
    # A bearing ring's half section, closed by a midline on the plane it's mirrored about (as drawn in the window).
    s = d.sketch("sk", "XZ")
    s.polyline((2.5, 0), (2.5, 1.25), (2.8, 1.25), (2.8, 1.15), (3.7, 1.15), (3.7, 1.25), (4, 1.25), (4, 0))
    m = s.line((0, 0), (4, 0))
    s.midline(m)
    a = s.line((0, 0), (0, 3))
    s.midline(a)
    d.revolve("R", s, s.ref(a))


def round_faces(d):
    t = d.topology(d.bodies[0]["id"])
    return sorted(round(f["r"], 3) for f in t["faces"] if f["type"] == "cylinder")


@pytest.mark.parametrize("how", ["mirror", "combine"])
def test_a_ring_joined_to_its_mirror_is_one_piece(how):
    # Joined, it has no seam round the middle: each cylinder is one face, as Fusion leaves it. (One pass of OCCT's face merging
    # left one of them in two.)
    d = cc.Design("Bearing")
    bearing_ring(d)
    if how == "mirror":
        d.mirror("M", "XY", bodies=[d.bodies[0]["id"]], op="join")
    else:
        d.mirror("M", "XY", bodies=[d.bodies[0]["id"]], op="new")
        d.combine("C", d.bodies[0]["id"], [d.bodies[1]["id"]], op="join")
    assert len(d.bodies) == 1 and not d.errors
    assert d.bodies[0]["volume"] == pytest.approx(2 * math.pi * (4 ** 2 - 2.5 ** 2) * 1.25 - 2 * math.pi * (3.7 ** 2 - 2.8 ** 2) * 0.1, rel=1e-6)
    assert round_faces(d) == [2.5, 2.8, 2.8, 3.7, 3.7, 4.0], round_faces(d)
    assert d.bodies[0]["faces"] == 12

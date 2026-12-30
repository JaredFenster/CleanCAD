"""A midline closes a profile that's open without it, and partitions closed regions."""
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


def test_a_midline_partitions_a_closed_shape():
    d = cc.Design("Sym")
    s = d.sketch("sk", "XY")
    s.rect_center((0, 0), 60, 40)
    m = s.line((0, -30), (0, 30))
    s.midline(m)
    profiles = s.profiles()
    assert [p["area"] for p in profiles] == pytest.approx([30 * 40, 30 * 40])
    d.extrude("E", s, 5)
    assert d.bodies[0]["volume"] == pytest.approx(60 * 40 * 5, rel=1e-6)
    assert d.bodies[0]["edges"] == 12


@pytest.mark.parametrize("plane, flip", [("XY", False), ("XZ", True), ("YZ", False)])
@pytest.mark.parametrize("midline", [True, False])
def test_line_ending_inside_a_region_leaves_no_extruded_wall(plane, flip, midline):
    d = cc.Design("Stub", show=False)
    s = d.sketch("S", plane)
    s.rect((0, -10), (64, 10))
    line = s.line((0, 0), (48, 0))
    if midline:
        s.midline(line)
    assert len(s.profiles()) == 1
    d.extrude("Block", s, 5, flip=flip)
    assert not d.errors, d.errors
    assert d.volume() == pytest.approx(64 * 20 * 5)
    assert (len(d.faces()), len(d.edges(seams=True))) == (6, 12)
    assert all(len(e["faces"]) == 2 for e in d.edges())
    assert str(line) not in d._feature("Block")["data"]["profiles"]["regions"][0]["curves"]


@pytest.mark.parametrize("selection", ["outside", "inside", "both"])
def test_centerline_from_perimeter_into_slot_is_not_a_seam(selection, tmp_path):
    # The segment to the slot and the piece inside it each have the same
    # region on both sides. Both used to leave edges across the end faces.
    d = cc.Design("Slot bridge", show=False)
    s = d.sketch("S", "XY")
    s.rect((0, -10), (64, 10))
    s.slot((32, 0), (48, 0), width=8)
    axis = s.line((0, 0), (48, 0))
    s.midline(axis)
    assert len(s.profiles()) == 2
    slot = 16 * 8 + math.pi * 4**2
    area, faces, edges, picks = {
        "outside": (64 * 20 - slot, 10, 24, [(14, 6)]),
        "inside": (slot, 6, 12, [(43, 0)]),
        "both": (64 * 20, 6, 12, [(14, 6), (43, 0)]),
    }[selection]
    d.extrude("Plate", s, 5, profiles=picks)
    assert not d.errors, d.errors
    assert all(str(axis) not in r["curves"] for r in d._feature("Plate")["data"]["profiles"]["regions"])
    path = tmp_path / "plate.ccd"
    d.save(str(path))
    for part in (d, cc.open(str(path), show=False)):
        assert not part.errors
        assert len(part.bodies) == 1
        assert part.volume() == pytest.approx(area * 5)
        assert (len(part.faces()), len(part.edges(seams=True))) == (faces, edges)
        assert all(len(e["faces"]) == 2 for e in part.edges())
    if selection == "both":
        d.fillet("Corners", d.edges().parallel("Z"), 2)
        assert not d.errors
        assert d.volume() == pytest.approx((area - (4 - math.pi) * 2**2) * 5)


def test_midline_which_really_separates_two_cells_still_bounds_a_half():
    d = cc.Design("Half", show=False)
    s = d.sketch("S", "XY")
    s.rect((0, -10), (64, 10))
    axis = s.line((0, 0), (64, 0))
    s.midline(axis)
    # The short branch should not interrupt the actual dividing line.
    s.midline(s.line((20, 0), (20, 4)))
    assert len(s.profiles()) == 2
    d.extrude("Half", s, 5, profiles=[(14, 6)])
    assert not d.errors, d.errors
    assert str(axis) in d._feature("Half")["data"]["profiles"]["regions"][0]["curves"]
    assert d.volume() == pytest.approx(64 * 10 * 5)
    assert (len(d.faces()), len(d.edges(seams=True))) == (6, 12)


def test_crossed_midlines_split_a_circle_for_a_single_quadrant_extrusion():
    d = cc.Design("Quadrant")
    s = d.sketch("sk", "XY")
    s.circle((0, 0), r=10)
    s.midline(s.line((-12, 0), (12, 0)))
    s.midline(s.line((0, -12), (0, 12)))
    s.construction(s.line((-10, -10), (10, 10)))
    assert [p["area"] for p in s.profiles()] == pytest.approx([25 * math.pi] * 4)
    d.extrude("Quarter", s, 4, profiles=[(3, 4)])
    assert not d.errors
    assert d.bodies[0]["volume"] == pytest.approx(100 * math.pi, rel=1e-6)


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

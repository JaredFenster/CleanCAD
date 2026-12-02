# Mirror's Secondary Mirror Plane and its Join-when-touching default; the sketch's magic angle (a line's angle from +X / +Y
# / -X / -Y, read at one of its ends: SolidWorks').
import math

import pytest

import cleancad as cc


def _block(d, x0, y0, x1, y1, h=5):
    s = d.sketch(None, "XY")
    s.rect((x0, y0), (x1, y1))
    d.extrude(None, s, h)
    return d.bodies[-1]["id"]


def test_mirror_touching_joins_by_default():
    d = cc.Design("m1")
    b = _block(d, 0, 0, 10, 20)
    d.mirror("M", "YZ", bodies=[b])
    assert len(d.bodies) == 1
    assert d.measure(d.bodies[0]["id"])["volume"] == pytest.approx(2 * 10 * 20 * 5, rel=1e-6)


def test_mirror_apart_is_a_new_body_by_default():
    d = cc.Design("m2")
    b = _block(d, 5, 0, 15, 20)
    d.mirror("M", "YZ", bodies=[b])
    assert len(d.bodies) == 2
    d.edit("M", op="new")
    assert len(d.bodies) == 2


def test_mirror_touching_new_when_asked():
    d = cc.Design("m3")
    b = _block(d, 0, 0, 10, 20)
    d.mirror("M", "YZ", bodies=[b], op="new")
    assert len(d.bodies) == 2


def test_secondary_mirror_plane_makes_all_four_quarters():
    d = cc.Design("m4")
    b = _block(d, 0, 0, 10, 20)
    d.mirror("M", "YZ", bodies=[b], plane2="XZ")
    assert len(d.bodies) == 1
    body = d.bodies[0]
    assert d.measure(body["id"])["volume"] == pytest.approx(4 * 10 * 20 * 5, rel=1e-6)
    lo, hi = body["bbox"]
    assert lo[0] == pytest.approx(-10, abs=1e-3) and hi[0] == pytest.approx(10, abs=1e-3)
    assert lo[1] == pytest.approx(-20, abs=1e-3) and hi[1] == pytest.approx(20, abs=1e-3)


def test_secondary_mirror_plane_apart_three_copies():
    d = cc.Design("m5")
    b = _block(d, 5, 5, 15, 20)
    d.mirror("M", "YZ", bodies=[b], plane2="XZ")
    assert len(d.bodies) == 4
    centres = sorted((round((x["bbox"][0][0] + x["bbox"][1][0]) / 2, 3), round((x["bbox"][0][1] + x["bbox"][1][1]) / 2, 3))
                     for x in d.bodies)
    assert centres == [(-10, -12.5), (-10, 12.5), (10, -12.5), (10, 12.5)]


def test_secondary_plane_same_as_first_refused():
    d = cc.Design("m6")
    b = _block(d, 0, 0, 10, 20)
    d.mirror("M", "YZ", bodies=[b], plane2="YZ")
    assert d.timeline()[-1][2] == "error"


@pytest.mark.parametrize("direction,at_first,expected", [
    ("+X", True, 30), ("-X", True, 150), ("+Y", True, 60), ("-Y", True, 120),
    ("+X", False, 150), ("-X", False, 30), ("+Y", False, 120), ("-Y", False, 60),
])
def test_magic_angle_reads_from_the_direction_at_the_end(direction, at_first, expected):
    d = cc.Design("ma")
    s = d.sketch("s", "XY")
    c, sn = math.cos(math.radians(30)), math.sin(math.radians(30))
    l = s.line((10, 10), (10 + 20 * c, 10 + 20 * sn))
    s.angle(l, direction, "%g deg" % expected, at=l.p0 if at_first else l.p1)
    dim = [k for k in s.dimensions if k["type"] == "angle"][0]
    assert math.degrees(dim["value"]) == pytest.approx(expected, abs=1e-6)
    stored = [k for k in s._data()["dimensions"] if k["type"] == "angle"][0]
    assert stored["vertex"] == str(l.p0 if at_first else l.p1)
    assert stored["refs"][1] in ("X", "Y")
    # It drives: a new value turns the line about where it's held (here the solver's choice), the reading kept.
    s.set_dimension(dim["id"], "%g deg" % (expected - 10))
    dim = [k for k in s.dimensions if k["type"] == "angle"][0]
    assert math.degrees(dim["value"]) == pytest.approx(expected - 10, abs=1e-6)
    p0, p1 = s.points[str(l.p0)], s.points[str(l.p1)]
    ray = (p1[0] - p0[0], p1[1] - p0[1]) if at_first else (p0[0] - p1[0], p0[1] - p1[1])
    axis = {"+X": (1, 0), "-X": (-1, 0), "+Y": (0, 1), "-Y": (0, -1)}[direction]
    got = math.degrees(math.acos((ray[0] * axis[0] + ray[1] * axis[1]) / math.hypot(*ray)))
    assert got == pytest.approx(expected - 10, abs=1e-6)

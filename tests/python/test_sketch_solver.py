"""The solver's ways of keeping a sketch as it is (SolidCraft's), headless: new dimension values are reached step by step
from the old ones when need be, so the sketch stays on its branch and moves as little as it must; an edit that would flip
it over (a point to the other side of the line it's dimensioned from, a corner turned), shrink a curve to nothing or throw
points far away is refused and the sketch left as it was."""

import math

import pytest

import cleancad as cc


def new(name="solver"):
    d = cc.Design(name, show=False)
    return d, d.sketch("sk", "XY")


def triangle(s):
    """A triangle on the origin: AB along X (40), AC and BC 30 each, the apex up."""
    ab = s.line((0, 0), (40, 0))
    bc = s.line(ab.p1, (20, 22))
    ca = s.line(bc.p1, ab.p0)
    s.horizontal(ab)
    dims = [s.distance(ab, value="40 mm"), s.distance(bc, value="30 mm"), s.distance(ca, value="30 mm")]
    return ab, bc, ca, dims


def test_a_big_change_keeps_the_branch_and_moves_nothing_else():
    d, s = new()
    ab, bc, ca, (dab, dbc, dca) = triangle(s)
    free = s.line((-60, -40), (-20, -35))   # nothing to do with it: it stays where it is
    where = (s.points[free.p0], s.points[free.p1])
    for value in ("10 mm", "59.5 mm", "25 mm"):
        s.set_dimension(dab, value)
        apex = s.points[bc.p1]
        assert s.status()["solved"]
        assert apex[1] > 0, (value, apex)                       # still up: not the mirror image
        b = s.points[ab.p1]
        assert b[0] == pytest.approx(float(value.split()[0]), abs=1e-6)   # (A on the origin, B to its right)
    assert (s.points[free.p0], s.points[free.p1]) == where


def test_a_parameter_change_keeps_the_branch_too():
    d, s = new("solver_param")
    ab, bc, ca, (dab, dbc, dca) = triangle(s)
    d.set(**{dab: "58 mm"})
    assert s.points[bc.p1][1] > 0
    d.set(**{dab: "12 mm"})
    assert s.points[bc.p1][1] > 0
    assert s.status()["solved"]


def test_a_value_that_only_holds_flipped_over_is_refused():
    d, s = new("solver_flip")
    line = s.line((-50, 0), (50, 0))
    s.fix(line.p0, line.p1)
    q = s.point((0, -20))
    s.fix(q)
    p = s.point((16, 10))
    s.distance(p, line, value="10 mm")      # 10 above the line
    pq = s.distance(p, q, value="34 mm")
    before = dict(s.points)
    n = len(s._data().get("dimensions", []))
    # 12 from Q and 10 from the line: only below the line, which no way there from above reaches. (The point-line
    # distance keeps its side in the solver itself, so it's refused as unsolvable; a corner or a triangle turned over
    # is refused as a flip: tests/test_sketch.cpp, orientation.)
    with pytest.raises(cc.OpError, match="flip the sketch over|can't be solved"):
        s.set_dimension(pq, "12 mm")
    assert s.points == before                 # as it was
    assert len(s._data()["dimensions"]) == n
    # 31: still above, reached.
    s.set_dimension(pq, "31 mm")
    assert s.points[str(p)][1] == pytest.approx(10)
    assert math.hypot(s.points[str(p)][0], s.points[str(p)][1] + 20) == pytest.approx(31)


def test_shrinking_a_circle_to_nothing_is_refused():
    d, s = new("solver_shrink")
    c = s.circle((0, 0), r="10 mm")
    rad = s.dimensions[0]["id"]
    before = dict(s.points)
    with pytest.raises(cc.OpError):
        s.set_dimension(rad, "0 mm")
    assert s.points == before
    assert next(k for k in s.curves if k["id"] == str(c))["radius"] == pytest.approx(10)


def test_new_section_gets_a_local_scale_after_an_earlier_dimension():
    d, s = new()
    first = s.line((2, 0), (12, 0))
    s.length(first, 10)
    bottom, right, top, left = s.rect((40, 0), (50, 5))
    s.length(bottom, 40)
    assert math.dist(s.points[bottom.p0], s.points[bottom.p1]) == pytest.approx(40)
    assert math.dist(s.points[right.p0], s.points[right.p1]) == pytest.approx(20)
    assert s.points[first.p0] == pytest.approx((2, 0))
    assert s.points[first.p1] == pytest.approx((12, 0))
    s.length(right, 7)
    assert math.dist(s.points[bottom.p0], s.points[bottom.p1]) == pytest.approx(40)
    assert math.dist(s.points[right.p0], s.points[right.p1]) == pytest.approx(7)


@pytest.mark.parametrize("pick", ["line", "points", "parallel lines"])
def test_height_can_grow_past_a_short_fillet_step(pick, tmp_path):
    d = cc.Design("Shoulder", show=False)
    s = d.sketch("Step", "XZ")
    axis = s.line((0, -50), (0, 50), construction=True, hold=True)
    top = s.line((0, 3.5), (42.5, 3.5))
    a = s.arc((42.5, 2), (44, 2), top.p1)
    short = s.line(a.start, (44, 0))
    b = s.arc((45.5, 0), short.p1, (45.5, -1.5))
    shelf = s.line(b.end, (66, -1.5))
    side = s.line(shelf.p1, (66, -13.5))
    base = s.line(side.p1, (0, -13.5))
    s.horizontal(top)
    s.tangent(top, a)
    s.tangent(a, short)
    s.tangent(short, b)
    s.tangent(b, shelf)
    s.vertical(short)
    s.horizontal(shelf)
    s.perpendicular(side, shelf)
    s.perpendicular(side, base)
    s.coincident(base.p1, axis)
    s.equal(a, b)
    s.radius(a, 1.5)
    s.distance(side, axis, value=66)
    s.distance(short, axis, value=44)

    # Sharing the increase across both ends would collapse the short line.
    # The base is free to move by the full amount.
    before = s.points
    refs = {"line": [side], "points": [side.p0, side.p1], "parallel lines": [shelf, base]}
    dim = s.distance(*refs[pick], value=30)

    def check_height(sk, height):
        assert sk.status()["solved"]
        measurement = sk.dimensions[-1]
        assert not measurement["driven"] and measurement["param"] == dim
        assert measurement["value"] == pytest.approx(height)
        points = sk.points
        assert points[side.p0][1] - points[side.p1][1] == pytest.approx(height)
        for point in (short.p0, short.p1, shelf.p0, shelf.p1):
            assert points[point] == pytest.approx(before[point], abs=1e-6)

    check_height(s, 30)
    s.set_dimension(dim, 45)
    check_height(s, 45)
    d.set(**{dim: "60 mm"})
    check_height(s, 60)
    path = str(tmp_path / "step.ccd")
    d.save(path)
    check_height(cc.open(path, show=False).sketch_of("Step"), 60)


def test_tangent_direction_survives_new_dimension_edits_and_drags():
    d, s = new()
    arc = s.arc((-17, 12), (-21, 15), (-17, 7))
    left = s.line(arc.start, (-15, 23))
    base = s.line(arc.end, (1, 7))
    s.horizontal(base)
    s.tangent(left, arc)
    s.tangent(arc, base)

    def check_contacts():
        q = s.points
        for line, side in [(left, -1), (base, 1)]:
            x, y = q[line.p0]
            dx, dy = q[line.p1][0] - x, q[line.p1][1] - y
            ox, oy = q[arc.center][0] - x, q[arc.center][1] - y
            assert side * (dx*oy - dy*ox) > 0
            assert abs(dx*ox + dy*oy) < 1e-5
        assert s.status()["solved"]

    check_contacts()
    size = s.length(left, 45)  # Previously reversed the bottom contact.
    assert math.dist(s.points[left.p0], s.points[left.p1]) == pytest.approx(45)
    check_contacts()
    for v in (16, 60, 12):
        s.set_dimension(size, v)
        check_contacts()
    for target in ((2, 40), (-18, 7), (-23, -40), (-100, -100), (30, 3)):
        s.drag(left.p1, target)
        check_contacts()

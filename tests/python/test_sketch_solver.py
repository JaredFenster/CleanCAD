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

"""Close/far tangent distances drive real arc/circle geometry and survive save/reopen."""
import math

import pytest

import cleancad as cc


def round_curve(s, kind, center=(0, 0), radius=5, fixed=True):
    if kind == "arc":
        x, y = center
        c = s.arc(center, (x + radius, y), (x, y + radius))
        s.radius(c, radius)
        if fixed:
            s.fix(c.center)
            s.fix(c.start)
    else:
        c = s.circle(center, r=radius)
        if fixed:
            s.fix(c.center)
    return c


def value(s, kid):
    return next(k["value"] for k in s.dimensions if k["id"] == kid)


@pytest.mark.parametrize("kind", ["arc", "circle"])
@pytest.mark.parametrize("orient,at", [("aligned", (12, 16)), ("horizontal", (-20, 3)), ("vertical", (3, -20))])
@pytest.mark.parametrize("reverse", [False, True])
def test_far_to_point_drives_distance(kind, orient, at, reverse):
    d = cc.Design("far point", show=False)
    s = d.sketch("s", "XY")
    c = round_curve(s, kind)
    p = s.point(at)
    refs = (p, c) if reverse else (c, p)
    name = s.distance(*refs, value=30, orient=orient, edge="tangent_far")
    assert s.status()["solved"]
    q = s.points[p]
    separation = math.hypot(*q) if orient == "aligned" else abs(q[0 if orient == "horizontal" else 1])
    assert separation == pytest.approx(25, abs=1e-6)
    near = s.distance(*refs, orient=orient, edge="tangent_close", driven=True)
    assert value(s, near) == pytest.approx(20, abs=1e-6)
    d.set(**{name: 35})
    assert value(s, near) == pytest.approx(25, abs=1e-6)


@pytest.mark.parametrize("kind", ["arc", "circle"])
@pytest.mark.parametrize("normal", [(0, 1), (0, -1), (0.6, 0.8)])
def test_far_to_line_drives_perpendicular_distance(kind, normal):
    d = cc.Design("far line", show=False)
    s = d.sketch("s", "XY")
    nx, ny = normal
    line = s.line((-20 * ny, 20 * nx), (20 * ny, -20 * nx))
    s.fix(line.p0)
    s.fix(line.p1)
    c = round_curve(s, kind, (20 * nx, 20 * ny), fixed=False)
    s.distance(line, c, 30, edge="tangent_far")
    assert s.status()["solved"]
    x, y = s.points[c.center]
    assert x * nx + y * ny == pytest.approx(25, abs=1e-6)
    center = s.distance(c, line, edge="center", driven=True)
    assert value(s, center) == pytest.approx(25, abs=1e-6)


@pytest.mark.parametrize("separation,near_expected", [(20, 7), (8, 5), (2, 5), (0, 7)])
def test_far_and_close_between_round_curves(separation, near_expected):
    d = cc.Design("round pair", show=False)
    s = d.sketch("s", "XY")
    outer = round_curve(s, "circle", radius=10)
    inner = round_curve(s, "arc", center=(separation, 0), radius=3)
    before = s.points
    far = s.distance(outer, inner, edge="tangent_far", driven=True)
    close = s.distance(outer, inner, edge="tangent_close", driven=True)
    legacy = s.distance(outer, inner, edge="tangent", driven=True)
    assert value(s, far) == pytest.approx(separation + 13)
    assert value(s, close) == pytest.approx(near_expected)
    assert value(s, legacy) == pytest.approx(near_expected)
    assert s.points == before


def test_far_inside_circle_and_saved_dimension(tmp_path):
    d = cc.Design("saved tangent", show=False)
    s = d.sketch("s", "XY")
    c = round_curve(s, "arc")
    p = s.point((2, 0))
    name = s.distance(c, p, 8, edge="tangent_far", orient="horizontal")
    kid = s.dimensions[-1]["id"]
    close = s.distance(c, p, edge="tangent", orient="horizontal", driven=True)
    assert s.points[p][0] == pytest.approx(3, abs=1e-6)
    assert value(s, close) == pytest.approx(2, abs=1e-6)
    path = str(tmp_path / "tangent.ccd")
    d.save(path)
    again = cc.open(path, show=False)
    saved = again.sketch_of("s")
    assert next(k for k in saved._data()["dimensions"] if k["id"] == kid)["edge"] == "tangent_far"
    assert value(saved, kid) == pytest.approx(8)
    again.set(**{name: 9})
    assert saved.points[p][0] == pytest.approx(4, abs=1e-6)
    again.undo()
    assert saved.points[p][0] == pytest.approx(3, abs=1e-6)
    again.redo()
    assert saved.points[p][0] == pytest.approx(4, abs=1e-6)


@pytest.mark.parametrize("target", ["point", "line"])
def test_far_cannot_be_less_than_fixed_radius(target):
    d = cc.Design("impossible far", show=False)
    s = d.sketch("s", "XY")
    c = round_curve(s, "circle")
    other = s.point((20, 0)) if target == "point" else s.line((20, -10), (20, 10))
    if target == "line":
        s.vertical(other)
    before = s.points
    # Crossing the center must not turn this into a close-tangent dimension.
    with pytest.raises(cc.OpError):
        s.distance(c, other, 3, edge="tangent_far", orient="horizontal")
    assert s.points == before
    assert s.status()["solved"]

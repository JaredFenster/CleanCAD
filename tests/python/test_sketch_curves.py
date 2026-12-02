"""Ellipses, splines, conics, curvature, patterns, extend, arc fillets and projected geometry."""

import math

import pytest

import cleancad as cc


def new():
    d = cc.Design("curves", show=False)
    return d, d.sketch("sk", "XY")


def test_ellipse_area_and_dimensions():
    d, s = new()
    e = s.ellipse((0, 0), (20, 0), 8)
    s.horizontal(cc.ORIGIN, e.major)           # its major axis along x
    s.major_radius(e, "25 mm")
    d.extrude("e", s, 2)
    assert d.volume() == pytest.approx(math.pi * 25 * 8 * 2, rel=1e-6)
    # A point on it, and a line tangent to it.
    l = s.line((-30, 9), (30, 9))
    s.horizontal(l)
    s.tangent(l, e)
    assert s.points[l.p0][1] == pytest.approx(8, abs=1e-7)
    p = s.point((10, 10))
    s.coincident(p, e)
    x, y = s.points[p]
    assert (x / 25) ** 2 + (y / 8) ** 2 == pytest.approx(1, abs=1e-7)


def test_spline_closes_a_profile_and_follows_its_points():
    d, s = new()
    base = s.line((0, 0), (40, 0))
    sp = s.spline(base.p1, (40, 20), (0, 20), base.p0)
    d.extrude("e", s, 1)
    v0 = d.volume()
    assert v0 > 400
    s.drag(sp.points[1], (60, 30))
    assert d.volume() > v0
    # A point on the spline stays on it.
    p = s.point((20, 15))
    s.coincident(p, sp)
    assert s.status()["solved"]


def test_tangent_and_curvature_continuity():
    d, s = new()
    l = s.line((-20, 0), (0, 0))
    s.horizontal(l)
    s.fix(l.p0)
    sp = s.spline(l.p1, (10, 0.5), (20, 5), (30, 15))
    s.tangent(l, sp)
    pts = s.points
    p0, p1 = pts[sp.points[0]], pts[sp.points[1]]
    assert p1[1] == pytest.approx(p0[1], abs=1e-7)          # leaves the line along it
    s.curvature(l, sp)
    pts = s.points
    p2 = pts[sp.points[2]]
    assert p2[1] == pytest.approx(0, abs=1e-7)               # zero curvature: three in a row
    # An arc and a spline, G2: the spline's start curvature equals the arc's.
    d2, s2 = new()
    a = s2.arc((0, 0), (10, 0), (0, 10))
    s2.fix(a.start)                          # (its centre is the origin: the radius is set)
    sp2 = s2.spline(a.end, (-5, 10), (-10, 8), (-15, 3))
    s2.curvature(a, sp2)
    assert s2.status()["solved"]


def test_fit_spline_with_handles_and_conic():
    d, s = new()
    l = s.line((0, 0), (20, 0))
    s.horizontal(l)
    fs = s.fit_spline(l.p1, (30, 10), (40, 0), start_handle=(25, 0.5))
    s.tangent(l, fs)
    pts = s.points
    h, a = pts[fs.handle0], pts[fs.points[0]]
    assert h[1] == pytest.approx(a[1], abs=1e-7)            # the handle lines up with the line
    # A conic between two lines, tangent at both ends.
    d2, s2 = new()
    l1 = s2.line((0, 0), (0, 10))
    l2 = s2.line((20, 20), (10, 20))
    c = s2.conic(l1.p1, l2.p1, (0, 20), rho=0.5)
    s2.tangent(l1, c)
    s2.tangent(l2, c)
    assert s2.status()["solved"]


def test_circular_pattern_follows_its_angle():
    d, s = new()
    hole = s.circle((20, 0), r=3)
    s.fix(hole.center)
    made = s.circular_pattern([hole], cc.ORIGIN, 6)
    assert len([c for c in s.curves if c["type"] == "circle"]) == 6
    centres = sorted(round(math.degrees(math.atan2(p[1], p[0]))) % 360 for p in
                     (s.points[c["center"]] for c in s.curves if c["type"] == "circle"))
    assert centres == [0, 60, 120, 180, 240, 300]
    param = [p for p in d.parameters() if not p["user"] and p["unit"] == "angle"][0]["name"]
    d.set(**{param: "180 deg"})       # spread over half a turn: 0, 36, ..., 180
    centres = sorted(round(math.degrees(math.atan2(p[1], p[0]))) % 360 for p in
                     (s.points[c["center"]] for c in s.curves if c["type"] == "circle"))
    assert centres == [0, 36, 72, 108, 144, 180]


def test_rectangular_pattern_and_extend():
    d, s = new()
    sq = s.rect((0, 0), (4, 4))
    s.fix(*sq)
    s.rectangular_pattern(sq, (3, 2), ("10 mm", "8 mm"))
    d.extrude("e", s, 1, profiles="all")
    assert d.volume() == pytest.approx(6 * 16, rel=1e-6)
    # Extend a line to the next one.
    d2, s2 = new()
    a = s2.line((0, 0), (10, 0))
    s2.line((20, -5), (20, 5))
    s2.extend(a, (9, 0))
    assert s2.points[a.p1] == pytest.approx((20, 0))


def test_fillet_between_a_line_and_an_arc():
    d2, s2 = new()
    l2 = s2.line((-20, 0), (0, 0))
    a2 = s2.arc((10, 0), l2.p1, (10, -10))   # leaves the line's end straight down: a corner
    s2.fillet(l2.p1, 2)
    st = s2.status()
    assert st["solved"]
    arcs = [c for c in s2.curves if c["type"] == "arc"]
    assert len(arcs) == 2
    assert min(c["radius"] for c in arcs) == pytest.approx(2)


def test_projected_edges_follow_the_body():
    d = cc.Design("proj", show=False)
    d.param("w", "30 mm")
    base = d.sketch("base", "XY")
    base.rect_center((0, 0), "w", "20 mm")
    d.extrude("block", base, "10 mm")
    body = d.bodies[0]["id"]
    top = d.sketch("top", d.plane("p", "XY", offset="10 mm"))
    face = [i for i in range(6)]
    jid = top.project(body, edges=list(range(12)))
    xs = [p[0] for k, p in top.points.items() if k.startswith(jid)]
    assert max(xs) == pytest.approx(15) and min(xs) == pytest.approx(-15)
    # A circle on a projected corner moves with the block.
    corner = max((k for k in top.points if k.startswith(jid)), key=lambda k: sum(top.points[k]))
    c = top.circle(corner, r=2)
    d.set(w="50 mm")
    assert top.points[c.center][0] == pytest.approx(25)

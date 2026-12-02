"""The constrained sketcher through the Python API (headless)."""

import math

import pytest

import cleancad as cc


def new(name="s"):
    d = cc.Design(name, show=False)
    return d, d.sketch("sk", "XY")


def test_center_rectangle_is_fully_constrained_and_parametric():
    d, s = new()
    d.param("w", "40 mm")
    d.param("h", "24 mm")
    bottom, right, top, left = s.rect_center((0, 0), "w", "h")
    st = s.status()
    assert st["solved"] and st["fully_constrained"], st
    assert st["dof"] == 0
    # Its two dimensions are model parameters that use w and h.
    model = {p["name"]: p["expression"] for p in d.parameters() if not p["user"]}
    assert sorted(model.values()) == ["h", "w"]
    pts = s.points
    assert pts[bottom.p0] == pytest.approx((-20, -12))
    assert pts[top.p0] == pytest.approx((20, 12))
    d.set(w="60 mm")
    assert s.points[right.p0] == pytest.approx((30, -12))


def test_unconstrained_geometry_reports_its_freedom():
    d, s = new()
    l = s.line((3, 4), (10, 6))
    st = s.status()
    assert st["dof"] == 4 and not st["fully_constrained"]
    assert set(st["free_points"]) == {l.p0, l.p1}
    s.fix(l.p0)
    s.horizontal(l)
    p = s.distance(l, value="12 mm")
    assert s.status()["fully_constrained"]
    assert s.points[l.p1] == pytest.approx((15, 4))
    assert d.params[p] == pytest.approx(12)


def test_over_constraining_is_refused():
    # (SolidCraft's policy: what's redundant but holds is kept, a dimension the sketch already
    # determines becomes a driven one; only a conflict is refused. tests/python/test_sketch_policy.py)
    d, s = new()
    bottom, right, top, left = s.rect((0, 0), (30, 20))
    s.parallel(bottom, top)              # already parallel through the horizontals: kept, redundant
    assert s.status()["redundant"]
    s.distance(bottom, value=30)
    got = s.distance(top, value=30)      # the top is as long as the bottom already: driven
    assert {x["id"]: x for x in s.dimensions}[got]["driven"]
    with pytest.raises(cc.OpError, match="over-constrain"):
        s.distance(top, value=40)        # ... and can't be any other length
    with pytest.raises(cc.OpError):
        s.coincident(bottom.p0, bottom.p0)
    # A reference (driven) dimension measures without constraining.
    ref = s.distance(top, driven=True)
    dims = {x["id"]: x for x in s.dimensions}
    assert dims[ref]["driven"] and dims[ref]["value"] == pytest.approx(30)
    assert s.status()["solved"]


def test_drag_keeps_constraints():
    d, s = new()
    l = s.line((0, 0), (10, 0))       # starts at the origin
    s.horizontal(l)
    s.drag(l.p1, (25, 7))
    assert s.points[l.p1] == pytest.approx((25, 0), abs=1e-9)
    # With a length, the end swings round the start towards the cursor.
    s.distance(l, value=10)
    s.drag(l.p1, (-10, 0.5))
    assert s.points[l.p1] == pytest.approx((-10, 0), abs=1e-6)


def test_slot_from_lines_and_tangent_arcs():
    d, s = new()
    d.param("len", "40 mm")
    d.param("r", "6 mm")
    bottom = s.line((0, -6), (40, -6))
    right = s.arc((40, 0), bottom.p1, (40, 6))
    top = s.line(right.end, (0, 6))
    left = s.arc((0, 0), top.p1, bottom.p0)
    for a, b in ((bottom, right), (right, top), (top, left), (left, bottom)):
        s.tangent(a, b)
    s.horizontal(bottom)
    s.equal(left, right)
    s.distance(left.center, right.center, "len")
    s.radius(right, "r")
    st = s.status()
    assert st["fully_constrained"], st
    d.extrude("slot", s, "5 mm")
    area = 40 * 12 + math.pi * 36
    assert d.volume() == pytest.approx(area * 5, rel=1e-6)
    d.set(len="60 mm")
    assert d.volume() == pytest.approx((60 * 12 + math.pi * 36) * 5, rel=1e-6)


def test_angle_and_expression_points():
    d, s = new()
    d.param("w", "50 mm")
    a = s.line((0, 0), (20, 0))
    b = s.line(a.p0, (15, 10))
    s.horizontal(a)
    s.angle(a, b, "30 deg")
    s.distance(a, value=20)
    s.equal(a, b)
    assert s.points[b.p1] == pytest.approx((20 * math.cos(math.pi / 6), 10))
    # An expression coordinate is held by a dimension, so the point follows the parameter.
    c = s.circle(("w / 2", 0), r=2)
    assert s.points[c.center][0] == pytest.approx(25)
    d.set(w="80 mm")
    assert s.points[c.center][0] == pytest.approx(40)


def test_delete_cascades_and_frees_parameters():
    d, s = new()
    l = s.line((1, 1), (11, 1))
    s.horizontal(l)
    p = s.distance(l, value=10)
    assert p in d.params
    s.delete(l)
    data = s._data()
    assert data["curves"] == [] and data["constraints"] == [] and data["dimensions"] == []
    assert data["points"] == {}
    assert p not in d.params
    d.undo()
    assert len(s._data()["curves"]) == 1 and p in d.params


def test_unreachable_value_fails_the_sketch_not_the_app():
    d, s = new()
    d.param("a", "10 mm")
    l1 = s.line((0, 0), (10, 0))
    l2 = s.line(l1.p1, (10, 5))
    s.horizontal(l1)
    s.perpendicular(l1, l2)
    s.distance(l1, value="a")
    s.distance(l1.p0, l2.p1, value="12 mm")
    # The hypotenuse can't be shorter than a side.
    d.set(a="20 mm")
    assert "sk" in d.errors
    d.undo()
    assert d.errors == {}


def test_legacy_inline_curves_still_build():
    d = cc.Design(show=False)
    d.param("w", "30 mm")
    d._add_feature("sketch", "old", {"plane": "XY", "curves": [
        {"id": "c1", "type": "line", "p0": [0, 0], "p1": ["w", 0]},
        {"id": "c2", "type": "line", "p0": ["w", 0], "p1": ["w", 10]},
        {"id": "c3", "type": "arc3", "p0": ["w", 10], "mid": ["w / 2", 15], "p1": [0, 10]},
        {"id": "c4", "type": "line", "p0": [0, 10], "p1": [0, 0]},
    ]})
    d.extrude("e", "old", 2)
    assert d.errors == {}
    assert d.volume() > 30 * 10 * 2


def test_negative_expression_coordinates():
    """A point at ("-w/2", 0) stays on the negative side (its dimension is the distance w/2)."""
    import cleancad as cc
    d = cc.Design(show=False)
    d.param("w", "40 mm")
    d.param("hw", "30 mm")
    s = d.sketch("s", "XY")
    s.rect(("-w/2", 0), ("w/2", "hw"))
    assert d.errors == {}
    d.extrude("e", s, "5 mm")
    assert d.volume() == pytest.approx(40 * 30 * 5)
    d.set(w="60 mm")
    assert d.volume() == pytest.approx(60 * 30 * 5)

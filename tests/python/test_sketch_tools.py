"""The sketch tools that make several things at once: slot, polygon, tangent arc, fillet,
trim, mirror, offset."""

import math

import pytest

import cleancad as cc


def new():
    d = cc.Design("tools", show=False)
    return d, d.sketch("sk", "XY")


def test_slot_extrudes_to_a_stadium():
    d, s = new()
    made = s.slot((0, 0), (30, 0), width="8 mm")
    assert len(made["curves"]) == 5                       # 2 lines, 2 arcs, a construction line
    s.horizontal(made["curves"][4])
    s.distance(made["curves"][4], value=30)
    d.extrude("e", s, 2)
    assert d.volume() == pytest.approx((30 * 8 + math.pi * 16) * 2, rel=1e-6)
    # The width is a parameter: change it.
    width = [x for x in s.dimensions if not x["driven"]][0]["param"]
    d.set(**{width: "10 mm"})
    assert d.volume() == pytest.approx((30 * 10 + math.pi * 25) * 2, rel=1e-6)


def test_polygons():
    d, s = new()
    s.polygon((0, 0), (10, 0), sides=6)
    pts = [p for k, p in s.points.items()]
    assert all(math.hypot(*p) == pytest.approx(10) or math.hypot(*p) == pytest.approx(0) for p in pts)
    d.extrude("hex", s, 1, profiles="all")
    assert d.volume() == pytest.approx(1.5 * math.sqrt(3) * 100, rel=1e-6)
    # Circumscribed: the sides touch the circle.
    d2, s2 = new()
    s2.polygon((0, 0), (10, 0), sides=4, inscribed=False)
    d2.extrude("sq", s2, 1, profiles="all")
    assert d2.volume() == pytest.approx(400, rel=1e-6)


def test_tangent_arc_continues_a_line():
    d, s = new()
    l = s.line((0, 0), (20, 0))
    a = s.tangent_arc(l, (30, 10))
    st = s.status()
    assert st["solved"]
    pts = s.points
    arc = [c for c in s.curves if c["id"] == a][0]
    centre = pts[arc["center"]]
    assert centre == pytest.approx((20, 10))   # radius 10, straight above the line's end
    assert arc["radius"] == pytest.approx(10)


def test_fillet_rounds_a_rectangle_corner():
    d, s = new()
    bottom, right, top, left = s.rect((0, 0), (40, 20))
    s.distance(bottom, value=40)
    s.distance(right, value=20)
    corner = right.p1           # top right
    s.fillet(corner, "5 mm")
    st = s.status()
    assert st["solved"] and st["fully_constrained"], st
    d.extrude("e", s, 1)
    assert d.volume() == pytest.approx(40 * 20 - (25 - math.pi * 25 / 4), rel=1e-6)
    # The lengths still measure to the corner (Fusion's virtual sharp), which stays there.
    assert s.points[corner] == pytest.approx((40, 20))
    # A corner nothing refers to goes.
    d2, s2 = new()
    a = s2.line((0, 0), (10, 0))
    b = s2.line(a.p1, (10, 10))
    s2.fillet(a.p1, 2)
    assert a.p1 not in s2.points


def test_trim_cuts_between_crossings():
    d, s = new()
    h = s.line((0, 0), (30, 0))
    s.line((10, -5), (10, 5))
    s.line((20, -5), (20, 5))
    s.trim(h, (15, 0))               # the middle piece goes
    lines = [c for c in s.curves if c["type"] == "line"]
    assert len(lines) == 4           # the horizontal is now two pieces
    pts = dict(s.points, O=(0.0, 0.0))
    lengths = sorted(math.dist(pts[c["p0"]], pts[c["p1"]]) for c in lines)
    assert lengths == pytest.approx([10, 10, 10, 10])
    # A circle crossed twice becomes an arc.
    c = s.circle((40, 0), r=5)
    s.line((40, -10), (40, 10))
    s.trim(c, (45, 0))
    arcs = [x for x in s.curves if x["type"] == "arc"]
    assert len(arcs) == 1
    a = arcs[0]
    st, en = s.points[a["start"]], s.points[a["end"]]
    assert sorted([st[1], en[1]]) == pytest.approx([-5, 5])


def test_trim_a_circle_away_piece_by_piece():
    # Crossed by two lines: four pieces. The middle of an arc splits it in two (sharing the
    # centre, equal radii; no redundant concentric); once the last piece goes, so does the centre.
    d, s = new()
    c = s.circle((40, 0), r=8)
    centre = [k for k in s.curves if k["id"] == c][0]["center"]
    s.line((35, -20), (35, 20))
    s.line((45, -20), (45, 20))
    pts = set(s.points)
    for at in [(40, 8), (40, -8), (48, 0), (32, 0)]:
        s.trim(None, at)                 # whichever piece is there now
        if at == (40, -8):
            assert len([k for k in s.curves if k["type"] == "arc"]) == 2
    assert [k["type"] for k in s.curves] == ["line", "line"]
    assert centre not in s.points and set(s.points) == pts - {centre}


@pytest.mark.parametrize("gap", [0, 1e-6, -1e-6])
def test_trim_where_curves_end_on_a_curve(gap):
    # Lines drawn onto a circle end on it only as nearly as the solver leaves them: they still cut
    # it (not the whole circle gone), the arc left shares their ends, and the regions close.
    d, s = new()
    s.rect((0, 0), (20, 20))
    c = s.circle((40, 10), r=12)
    x, y = 40 + 12 * math.cos(math.radians(150)), 10 + 12 * math.sin(math.radians(150))
    la = s.line((20, 20), (x + gap, y))
    lb = s.line((20, 0), (x + gap, 20 - y))
    assert len(s.profiles()) == 3    # rectangle, the bridge, the circle
    s.trim(c, (28, 10))              # the arc between the lines: bridge and circle are one
    arc = [k for k in s.curves if k["id"] == c][0]
    assert arc["type"] == "arc"
    assert {arc["start"], arc["end"]} == {la.p1, lb.p1}
    assert len(s.profiles()) == 2
    # A T: the crossbar trimmed to the stem ends at the stem's end (shared).
    a = s.line((0, -40), (40, -40))
    b = s.line((20, -20), (20, -40 + gap))
    s.trim(a, (30, -40))
    bar = [k for k in s.curves if k["id"] == a][0]
    assert b.p1 in (bar["p0"], bar["p1"])


def test_mirror_and_offset():
    d, s = new()
    tri = s.polyline((5, 0), (20, 0), (12, 10), closed=True)
    s.mirror(tri, cc.Y_AXIS)
    assert len([c for c in s.curves if c["type"] == "line"]) == 6
    pts = sorted(s.points.values())
    assert (-20, 0) in [tuple(round(v, 9) for v in p) for p in pts]
    # Offsetting the triangle outwards keeps its shape; one parameter drives it.
    d2, s2 = new()
    sq = s2.polyline((0, 0), (10, 0), (10, 10), (0, 10), closed=True)
    s2.fix(*sq)                      # the original stays put while the offset changes
    s2.offset(sq, 2)                 # a closed chain: outwards
    d2.extrude("ring", s2, 1)
    assert d2.volume() == pytest.approx(14 * 14 - 10 * 10, rel=1e-6)
    params = [x["param"] for x in s2.dimensions]
    d2.set(**{params[0]: "3 mm"})
    assert d2.volume() == pytest.approx(16 * 16 - 10 * 10, rel=1e-6)


def test_offset_chains_like_fusion():
    # A rounded rectangle (lines and tangent arcs) offset outwards as one chain: sharp where it
    # was sharp, the arcs grown, one parameter for all of it, fully held.
    d, s = new()
    s.rect((0, 0), (30, 20))
    for p in [(0, 0), (30, 0), (30, 20), (0, 20)]:
        pid = [k for k, v in dict(s.points, O=(0.0, 0.0)).items() if math.dist(v, p) < 1e-9][0]
        s.fillet(pid, "4 mm")
    loop = [c["id"] for c in s.curves]
    s.fix(*loop)
    dims = {x["id"] for x in s.dimensions}
    s.offset(loop, "2 mm")
    made = [c for c in s.curves if c["id"] not in loop]
    assert [c["type"] for c in made].count("arc") == 4 and len(made) == 8
    assert s.status()["fully_constrained"]
    areas = sorted(p["area"] for p in s.profiles())
    inner = 600 - (4 - math.pi) * 16
    assert areas == pytest.approx([34 * 24 - (4 - math.pi) * 36 - inner, inner], rel=1e-6)
    offs = [x for x in s.dimensions if x["id"] not in dims]
    assert len({x["param"] for x in offs}) == 1
    d.set(**{offs[0]["param"]: "5 mm"})
    assert sum(p["area"] for p in s.profiles()) == pytest.approx(40 * 30 - (4 - math.pi) * 81, rel=1e-6)
    # A slot, inwards: tangent all round.
    d2, s2 = new()
    m = s2.slot((0, 0), (30, 0), width="10 mm")
    slot = [c for c in m["curves"] if not [k for k in s2.curves if k["id"] == c][0].get("construction")]
    s2.offset(slot, 2, flip=True)
    small = [c for c in s2.curves if c["type"] == "arc" and c["id"] not in slot]
    assert len(small) == 2
    for a in small:
        assert math.dist(s2.points[a["start"]], s2.points[a["center"]]) == pytest.approx(3)

def test_fillet_similar_corners_share_one_radius():
    d, s = new()
    s.rect((0, 0), (30, 20))
    corners = [k for k, v in dict(s.points, O=(0.0, 0.0)).items()
               if any(math.dist(v, c) < 1e-9 for c in [(0, 0), (30, 0), (30, 20), (0, 20)])]
    s.fillet(corners, "3 mm")
    arcs = [c for c in s.curves if c["type"] == "arc"]
    assert len(arcs) == 4
    radii = [x for x in s.dimensions if x["type"] == "radius"]
    assert len(radii) == 1                       # one value; the rest held equal
    d.set(**{radii[0]["param"]: "5 mm"})
    for a in arcs:
        assert math.dist(s.points[a["start"]], s.points[a["center"]]) == pytest.approx(5)

def test_tangent_circle_to_circles_and_a_line():
    d, s = new()
    a = s.circle((0, 0), r=10)
    b = s.circle((30, 0), r=10)
    l = s.line((-20, -10), (50, -10))
    s._make("Tangent circle", {"type": "tangent_circle", "curves": [a, b, l], "at": [15, -3]})
    c = [k for k in s.curves if k["type"] == "circle" and k["id"] not in (a, b)][0]
    cp, r = s.points[c["center"]], c["radius"]
    assert math.dist(cp, (0, 0)) == pytest.approx(10 + r)
    assert math.dist(cp, (30, 0)) == pytest.approx(10 + r)
    assert cp[1] + 10 == pytest.approx(r)


def test_project_a_whole_body():
    d = cc.Design("proj", show=False)
    b = d.sketch("base", "XY")
    b.rect((0, 0), (30, 20))
    b.circle((10, 10), r=4)
    d.extrude("blk", b, 10)
    top = d.sketch("top", d.plane("pl", "XY", offset="20 mm"))
    top.project(d.bodies[0]["id"])   # every edge once: the outline and the hole
    assert sorted(c["type"] for c in top.curves) == ["circle", "line", "line", "line", "line"]
    assert len(top.profiles()) == 2

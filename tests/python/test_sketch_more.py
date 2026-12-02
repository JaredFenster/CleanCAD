"""Break, move / copy / rotate / scale, sketch text, rho and spline-end angle dimensions."""

import json
import math

import pytest

import cleancad as cc


def new(name="more"):
    d = cc.Design(name, show=False)
    return d, d.sketch("sk", "XY")


def lines(s):
    return [c for c in s.curves if c["type"] == "line"]


def test_break_a_line_and_a_circle():
    d, s = new()
    a = s.line((0, 0), (30, 0))
    s.line((10, -5), (10, 5))
    s.line((20, -5), (20, 5))
    s.break_curve(a, (15, 0))
    pieces = sorted(sorted([s.points[c["p0"]][0], s.points[c["p1"]][0]]) for c in lines(s)
                    if abs(s.points[c["p0"]][1]) < 1e-9 and abs(s.points[c["p1"]][1]) < 1e-9)
    assert pieces == [pytest.approx([0, 10]), pytest.approx([10, 20]), pytest.approx([20, 30])]
    assert s.status()["solved"]
    # A circle crossed twice breaks into two arcs on its centre.
    d2, s2 = new()
    c = s2.circle((0, 0), r=10)
    s2.line((-20, 0), (20, 0))
    s2.break_curve(c, (0, 10))
    arcs = [k for k in s2.curves if k["type"] == "arc"]
    assert len(arcs) == 2 and all(k["radius"] == pytest.approx(10) for k in arcs)
    with pytest.raises(cc.OpError):
        s2.break_curve(s2.line((30, 30), (40, 30)), (35, 30))   # nothing crosses it


def test_move_copy_and_rotate():
    d, s = new()
    r = s.rect((1, 1), (11, 6))                 # (a corner on the origin would hold it there)
    s.translate(r, (19, 9))
    xs = sorted(p[0] for k, p in s.points.items() if k != "O")
    assert xs[0] == pytest.approx(20) and xs[-1] == pytest.approx(30)
    made = s.copy(r, (0, 20))
    assert len(lines(s)) == 8
    assert len(made["curves"]) == 4
    assert s.status()["solved"]
    # A quarter turn: the rectangle stands up (its H/V constraints swap), 5 wide, 10 tall.
    s.rotate(r, (20, 10), 90)
    pts = [s.points[c[k]] for c in lines(s) if c["id"] in r for k in ("p0", "p1")]
    w = max(p[0] for p in pts) - min(p[0] for p in pts)
    h = max(p[1] for p in pts) - min(p[1] for p in pts)
    assert (w, h) == (pytest.approx(5), pytest.approx(10))
    assert s.status()["solved"]
    # 30 degrees: horizontal / vertical go, the shape turns.
    d3, s3 = new()
    l = s3.line((0, 0), (10, 0))
    s3.horizontal(l)
    s3.rotate([l], (0, 0), 30)
    p1 = s3.points[l.p1]
    assert math.degrees(math.atan2(p1[1], p1[0])) == pytest.approx(30)


def test_scale_scales_its_dimensions():
    d, s = new()
    r = s.rect_center((0, 0), "20 mm", "10 mm")
    s.scale(r, (0, 0), 2)
    d.extrude("e", s, 1)
    assert d.volume() == pytest.approx(40 * 20)
    with pytest.raises(cc.OpError):
        s2 = d.sketch("s2", "XY")
        p = s2.point((5, 5))
        s2.fix(p)
        s2.translate([p], (1, 1))   # fixed geometry stays


def test_text_profiles_follow_its_point_and_height():
    d, s = new("text")
    d.param("th", "10 mm")
    t = s.text("CAD", (2, 2), height="th")
    prof = [p for p in s.profiles() if p.get("text") == t]
    assert len(prof) >= 3                       # C, A (with its hole), D
    box = s.texts[0]["box"]
    assert box[0] >= 1.5 and box[2] > 17          # three letters, 10 mm high
    d.extrude("e", s, 2)
    v0 = d.volume()
    assert v0 > 0
    d.set(th="20 mm")                            # twice the size: four times the area
    assert d.volume() == pytest.approx(4 * v0, rel=0.02)
    s.move(t.at, (50, 0))
    assert s.texts[0]["box"][0] > 45
    s.edit_text(t, text="CC")
    assert s.texts[0]["text"] == "CC"
    s.delete(t)
    assert s.texts == []


def test_text_and_curves_auto_takes_the_curves():
    d, s = new("text2")
    s.rect((0, 0), (100, 30))
    s.text("Hi", (10, 10), height="10 mm")
    d.extrude("plate", s, 3)                     # auto: the plate (with no hole for the text)
    assert d.volume() == pytest.approx(100 * 30 * 3)


def test_a_point_in_a_letter_takes_the_letter_not_the_region_round_it():
    # The letters lie over the rectangle's region (they don't split it): a point on a letter is the letter's.
    d, s = new("text3")
    s.rect((0, 0), (100, 30))
    t = s.text("OA", (10, 10), height="12 mm")
    letters = [p for p in s.profiles() if p.get("text") == t]
    o = min(letters, key=lambda p: p["at"][0])   # the O, its hole kept
    d.extrude("O", s, 3, profiles=[o["at"]])
    assert not d.errors, d.errors
    assert d.volume() == pytest.approx(o["area"] * 3, rel=1e-3)
    data = [f for f in json.loads(d._doc.definition_json())["features"] if f["name"] == "O"][0]["data"]
    assert [r.get("text") for r in data["profiles"]["regions"]] == [t]
    d.delete("O")
    d.extrude("all", s, 2, profiles=[p["at"] for p in letters])
    assert d.volume() == pytest.approx(sum(p["area"] for p in letters) * 2, rel=1e-3)


def test_rho_and_spline_end_angle_dimensions():
    d, s = new()
    c = s.conic((0, 0), (20, 20), (20, 0), rho=0.5)
    s.fix(c.start, c.end, c.apex)
    p = s.rho(c, 0.3)
    mid0 = [k for k in s.curves if k["type"] == "conic"][0]["rho"]
    assert mid0 == pytest.approx(0.3)
    d.set(**{p: 0.7})
    assert [k for k in s.curves if k["type"] == "conic"][0]["rho"] == pytest.approx(0.7)
    with pytest.raises(cc.OpError):
        s.rho(c, 0.4)                            # one rho per conic
    # A line and a spline meeting at its start: the angle between the line and its first leg.
    d2, s2 = new()
    l = s2.line((-10, 0), (0, 0))
    s2.horizontal(l)
    s2.fix(l.p0, l.p1)
    sp = s2.spline(l.p1, (10, 5), (20, 0))
    s2.fix(sp.points[2])
    s2.angle(l, sp, "45 deg")
    a, b = s2.points[sp.points[0]], s2.points[sp.points[1]]
    assert math.degrees(math.atan2(b[1] - a[1], b[0] - a[0])) == pytest.approx(45, abs=1e-6)


def test_rect3_and_point_circles():
    d, s = new()
    s.rect3((1, 1), (11, 11), (1, 11))          # a square on its corner: sides 10 x ~7.07
    d.extrude("e", s, 1)
    assert d.volume() == pytest.approx(math.hypot(10, 10) * math.sqrt(50), rel=1e-6)
    d2, s2 = new()
    a = s2.point((1, 2))
    b = s2.point((11, 2))
    s2.circle2(a, b)
    c = [k for k in s2.curves if k["type"] == "circle"][0]
    assert c["radius"] == pytest.approx(5) and s2.points[c["center"]] == pytest.approx((6, 2))
    s2.drag(b, (21, 2))                          # the points stay on it, across it
    c = [k for k in s2.curves if k["type"] == "circle"][0]
    pa, pb, pc = s2.points[a], s2.points[b], s2.points[c["center"]]
    assert c["radius"] > 6
    assert c["radius"] == pytest.approx(math.dist(pa, pb) / 2, rel=1e-6)
    assert pc == pytest.approx(((pa[0] + pb[0]) / 2, (pa[1] + pb[1]) / 2))
    d3, s3 = new()
    s3.circle3((10, 0), (0, 10), (-10, 0))
    c = [k for k in s3.curves if k["type"] == "circle"][0]
    assert c["radius"] == pytest.approx(10) and s3.points[c["center"]] == pytest.approx((0, 0), abs=1e-9)


def test_tangent_circles_and_chamfer():
    d, s = new()
    # A 3-4-5 triangle: its incircle has radius 1.
    t = s.polyline((1, 1), (5, 1), (1, 4), closed=True)
    ids = [c["id"] for c in s.curves if c["type"] == "line"]
    s.tangent_circle(ids)
    c = [k for k in s.curves if k["type"] == "circle"][0]
    assert c["radius"] == pytest.approx(1) and s.points[c["center"]] == pytest.approx((2, 2))
    d2, s2 = new()
    l1 = s2.line((1, 1), (21, 1))
    l2 = s2.line((1, 1), (1, 21))
    s2.tangent_circle([l1, l2], at=(5, 5), radius="3 mm")
    c = [k for k in s2.curves if k["type"] == "circle"][0]
    assert s2.points[c["center"]] == pytest.approx((4, 4))
    # Chamfer a square's corner by 2 (one parameter): the area loses 2 mm2.
    d3, s3 = new()
    r = s3.rect((1, 1), (11, 11))
    corner = [p for p, xy in s3.points.items() if xy == pytest.approx((11, 11))][0]
    s3.chamfer(corner, "2 mm")
    d3.extrude("e", s3, 1)
    assert d3.volume() == pytest.approx(100 - 2)
    params = [p for p in d3.parameters() if not p["user"]]
    assert len([p for p in params if p["expression"] == "2 mm"]) == 1


def test_intersect_a_body():
    d = cc.Design("isect", show=False)
    base = d.sketch("base", "XY")
    base.circle((0, 0), r=10)
    d.extrude("cyl", base, "20 mm")
    body = d.bodies[0]["id"]
    side = d.sketch("side", "XZ")
    side.intersect(body)
    # The cylinder cut through its axis: a 20 x 20 rectangle of fixed lines.
    lines = [c for c in side.curves if c["type"] == "line"]
    assert len(lines) == 4
    xs = sorted({round(side.points[c[k]][0], 6) for c in lines for k in ("p0", "p1")})
    assert xs == [-10, 10]


def test_text_box_follows_the_letters_and_takes_dimensions():
    # A construction box round a text: its corners held to the letters; a dimension to its left side moves the text;
    # a taller text, a taller box; deleting the text takes the box.
    d = cc.Design("textbox", show=False)
    s = d.sketch("s", "XY")
    t = s.text("AB", (10, 5), height="10 mm", box=True)
    assert d.errors == {}
    lines = [c for c in s.curves if c["type"] == "line" and c.get("construction")]
    assert len(lines) == 4
    box = s.texts[0]["box_points"]
    xs = [s.points[p][0] for p in box]
    ys = [s.points[p][1] for p in box]
    w0, h0 = max(xs) - min(xs), max(ys) - min(ys)
    assert w0 > 5 and 5 < h0 < 12
    s.edit_text(t, height="20 mm")
    xs = [s.points[p][0] for p in box]
    ys = [s.points[p][1] for p in box]
    assert abs((max(ys) - min(ys)) - 2 * h0) < 0.05 * h0
    # Dimension the box's left side from the origin's Y axis: the text moves with it.
    left = [c for c in lines if abs(s.points[c["p0"]][0] - s.points[c["p1"]][0]) < 1e-6 and abs(s.points[c["p0"]][0] - min(xs)) < 1e-6][0]
    s.distance(cc.Y_AXIS, left["id"], "30 mm")
    assert d.errors == {}
    assert abs(min(s.points[p][0] for p in box) - 30) < 1e-6
    s.delete(t)
    assert s.texts == [] and not [c for c in s.curves if c.get("construction")]


def test_project_just_points():
    # A box's corners projected alone: fixed points, no curves, that follow the box.
    d = cc.Design("projpts", show=False)
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), 20, 10)
    d.extrude("E", s, 5)
    k = d.sketch("k", d.faces().normal("+Z").max("Z").first)
    j = k.project(d.bodies[0]["id"], vertices=[0, 1])
    assert d.errors == {}
    projected = [p for p in k.points if p.startswith(j + ".")]
    # Each a fixed point "<j>.<k>"; two that land on one place (a vertical edge's ends, from above) are one point, the
    # second's name an alias of it.
    aliases = {a: b for a, b in k._info().get("aliases", {}).items() if a.startswith(j + ".")}
    assert sorted(projected + list(aliases)) == [j + ".0", j + ".1"]
    assert all(k._position(a) == k.points[b] for a, b in aliases.items())
    assert not [c for c in k.curves if c["id"].startswith(j + ".")]
    # A line drawn to one: it ends on it.
    l = k.line(projected[0], (30, 30))
    assert d.errors == {}


def test_infinite_line():
    d = cc.Design("inf", show=False)
    s = d.sketch("s", "XY")
    l = s.infinite_line((0, 0), (10, 5))
    data = [c for c in s._data()["curves"] if c["id"] == str(l)][0]
    assert data["infinite"] and data["construction"]
    s.angle(l, cc.X_AXIS, "30 deg")
    assert d.errors == {}
    # A point on it, well past its two points: it holds (the line goes on).
    p = s.point((200, 0))
    s.coincident(p, l)
    assert d.errors == {}

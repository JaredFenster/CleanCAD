"""Sketch Project and Intersect, exactly (docs/solidcraft/projection.md): curved bodies' silhouettes, ellipses, B-splines
with their own knots, edges seen end on and edge on, overlaps merged, the outline, ids that stay, older files."""

import json
import math
import os
import time

import pytest

import cleancad as cc

HERE = os.path.dirname(os.path.abspath(__file__))
PARTS = os.path.join(HERE, "..", "parts")
_n = [0]


def sk(d, plane):
    _n[0] += 1
    return d.sketch("sk%d" % _n[0], plane)


def pl(d, base, off):
    _n[0] += 1
    return d.plane("pl%d" % _n[0], base, offset=off)


def projected(s, j):
    return [c for c in s.curves if c["id"].startswith(j + ".")]


def kinds(cs):
    out = {}
    for c in cs:
        out[c["type"]] = out.get(c["type"], 0) + 1
    return out


def areas(s):
    return sorted(p["area"] for p in s.profiles())


def ends(s, c):
    return s.points[c["p0"]], s.points[c["p1"]]


def cylinder(r=10, h=20):
    d = cc.Design("cyl", show=False)
    b = sk(d, "XY")
    b.circle((0, 0), r=r)
    d.extrude("E", b, h)
    return d, d.bodies[0]["id"]


def revolved(curves):
    d = cc.Design("rev", show=False)
    h = sk(d, "XZ")
    curves(h)
    d.revolve("R", h, "Z")
    assert d.errors == {}
    return d, d.bodies[0]["id"]


def sphere():
    def draw(h):
        h.arc((0, 0), (0, -10), (0, 10))
        h.line((0, 10), (0, -10))
    return revolved(draw)


def torus():
    return revolved(lambda h: h.circle((20, 0), r=5))


def cone():
    return revolved(lambda h: h.polyline((0, 0), (10, 0), (0, 20), closed=True))


def rectangle_of(s, cs):
    xs = sorted({round(abs(p[0]), 9) for c in cs for p in ends(s, c)})
    ys = sorted({round(abs(p[1]), 9) for c in cs for p in ends(s, c)})
    return xs, ys


# ---- Cylinders -------------------------------------------------------------------------------

def test_cylinder_from_the_side_is_a_rectangle():
    d, body = cylinder()
    s = sk(d, pl(d, "XZ", -40))
    j = s.project(body)
    assert d.errors == {}
    cs = projected(s, j)
    assert kinds(cs) == {"line": 4}
    assert rectangle_of(s, cs) == ([10], [0, 20])
    assert areas(s) == [pytest.approx(400)]
    # Its curved face alone: the same rectangle (its silhouettes and its rims seen edge on, no seam).
    lat = d.faces(body).type("cylinder").first
    s2 = sk(d, pl(d, "XZ", -40))
    j2 = s2.project(body, face=lat)
    cs2 = projected(s2, j2)
    assert kinds(cs2) == {"line": 4}
    assert areas(s2) == [pytest.approx(400)]


def test_cylinder_from_above_is_one_circle():
    d, body = cylinder()
    lat = d.faces(body).type("cylinder").first
    s = sk(d, pl(d, "XY", 40))
    j = s.project(body, face=lat)
    assert kinds(projected(s, j)) == {"circle": 1}
    s2 = sk(d, pl(d, "XY", 40))
    j2 = s2.project(body)
    cs = projected(s2, j2)
    assert kinds(cs) == {"circle": 1} and cs[0]["radius"] == pytest.approx(10, abs=1e-12)
    assert areas(s2) == [pytest.approx(math.pi * 100, abs=1e-9)]


def test_no_seam_from_the_side_where_it_isnt_a_silhouette():
    # The seam of a cylinder about Z lies at +X: seen from the right (YZ) it'd be a line down the middle. It isn't there.
    d, body = cylinder()
    s = sk(d, pl(d, "YZ", 40))
    j = s.project(body)
    cs = projected(s, j)
    assert kinds(cs) == {"line": 4}
    for c in cs:
        a, b = ends(s, c)
        if abs(a[0] - b[0]) < 1e-9:   # the upright ones: the silhouettes at +-10
            assert abs(abs(a[0]) - 10) < 1e-9


def test_tilted_cylinder_end_is_an_exact_ellipse():
    d = cc.Design("tcyl", show=False)
    p = d.plane("t", type="angle", base="XY", axis="X", angle="40 deg")
    b = sk(d, p)
    b.circle((0, 0), r=10)
    d.extrude("E", b, 15)
    body = d.bodies[0]["id"]
    end = [f for f in d.faces(body) if f["type"] == "plane"][0]
    s = sk(d, pl(d, "XY", -40))
    j = s.project(body, face=end)
    cs = projected(s, j)
    assert kinds(cs) == {"ellipse": 1}
    e = cs[0]
    assert e["major_radius"] == pytest.approx(10, abs=1e-9)
    assert e["minor_radius"] == pytest.approx(10 * math.cos(math.radians(40)), abs=1e-9)
    assert areas(s) == [pytest.approx(math.pi * 100 * math.cos(math.radians(40)), abs=1e-6)]
    # The whole body's outline: the two rims' outer halves (conics) and the two silhouette lines: one profile.
    s2 = sk(d, pl(d, "XY", -50))
    j2 = s2.project(body, outline=True)
    cs2 = projected(s2, j2)
    k = kinds(cs2)
    assert set(k) == {"conic", "line"} and k["line"] == 2
    expect = math.pi * 100 * math.cos(math.radians(40)) + 20 * 15 * math.sin(math.radians(40))
    assert areas(s2) == [pytest.approx(expect, abs=1e-5)]
    # Every edge: both rims whole (ellipses) and the silhouettes.
    s3 = sk(d, pl(d, "XY", -60))
    j3 = s3.project(body)
    assert kinds(projected(s3, j3)) == {"ellipse": 2, "line": 2}


def conic_point(s, c, t):
    a, b, x = s.points[c["start"]], s.points[c["end"]], s.points[c["apex"]]
    w = c["rho"] / (1 - c["rho"])
    b0, b1, b2 = (1 - t) ** 2, 2 * t * (1 - t) * w, t * t
    n = b0 + b1 + b2
    return ((b0 * a[0] + b1 * x[0] + b2 * b[0]) / n, (b0 * a[1] + b1 * x[1] + b2 * b[1]) / n)


def test_a_tilted_arc_is_conics_on_the_exact_ellipse():
    d = cc.Design("tarc", show=False)
    p = d.plane("t", type="angle", base="XY", axis="X", angle="40 deg")
    b = sk(d, p)
    b.arc((0, 0), (10, 0), (-10, 0))
    b.line((-10, 0), (10, 0))
    d.extrude("E", b, 5)
    body = d.bodies[0]["id"]
    rim = [e for e in d.edges(body) if e["type"] == "circle"][0]
    s = sk(d, pl(d, "XY", -40))
    j = s.project(body, edges=[rim])
    cs = projected(s, j)
    assert set(kinds(cs)) == {"conic"} and len(cs) == 2   # 180 degrees: two of 90
    # Every point of them on the circle's projection: x^2 / 10^2 + (y - cy)^2 / (10 cos 40)^2 = 1.
    pts = [conic_point(s, c, t / 10) for c in cs for t in range(11)]
    # The rim's centre is where both conics' ends meet the diameter: the mean of the two outer ends.
    ex = [s.points[c[k]] for c in cs for k in ("start", "end")]
    lo = min(ex, key=lambda q: q[0])
    hi = max(ex, key=lambda q: q[0])
    cx, cy = (lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2
    rb = 10 * math.cos(math.radians(40))
    for q in pts:
        assert ((q[0] - cx) / 10) ** 2 + ((q[1] - cy) / rb) ** 2 == pytest.approx(1, abs=1e-9)


# ---- Spheres, tori, cones ----------------------------------------------------------------------

def test_sphere_is_one_circle_from_anywhere():
    d, body = sphere()
    for plane in (pl(d, "XY", 20), pl(d, "XZ", 20), d.plane("t30", type="angle", base="XY", axis="X", angle="30 deg")):
        s = sk(d, plane)
        j = s.project(body)
        cs = projected(s, j)
        assert kinds(cs) == {"circle": 1}, plane
        assert cs[0]["radius"] == pytest.approx(10, abs=1e-9)
        assert areas(s) == [pytest.approx(math.pi * 100, abs=1e-6)]
    s = sk(d, pl(d, "XY", 25))
    j = s.project(body, face=d.faces(body).first)
    assert kinds(projected(s, j)) == {"circle": 1}
    s = sk(d, pl(d, "XY", 3))
    j = s.intersect(body)
    cs = projected(s, j)
    assert kinds(cs) == {"circle": 1} and cs[0]["radius"] == pytest.approx(math.sqrt(91), abs=1e-9)


def test_torus_both_silhouettes():
    d, body = torus()
    s = sk(d, pl(d, "XY", 20))
    j = s.project(body)
    cs = projected(s, j)
    assert kinds(cs) == {"circle": 2}
    assert sorted(round(c["radius"], 9) for c in cs) == [15, 25]
    assert pytest.approx(400 * math.pi, abs=1e-6) in areas(s)
    # From the side: the two meridians (circles of 5) and the top and bottom seen edge on (lines of 40 at z = +-5).
    s2 = sk(d, pl(d, "XZ", 40))
    j2 = s2.project(body)
    cs2 = projected(s2, j2)
    assert kinds(cs2) == {"circle": 2, "line": 2}
    assert all(c["radius"] == pytest.approx(5, abs=1e-9) for c in cs2 if c["type"] == "circle")
    for c in cs2:
        if c["type"] == "line":
            a, b = ends(s2, c)
            assert abs(a[0] - b[0]) == pytest.approx(40, abs=1e-9) and abs(a[1]) == pytest.approx(5, abs=1e-9)
    s3 = sk(d, "XY")
    j3 = s3.intersect(body)
    assert sorted(round(c["radius"], 9) for c in projected(s3, j3)) == [15, 25]


def test_cone_from_the_side_is_a_triangle():
    d, body = cone()
    s = sk(d, pl(d, "XZ", 40))
    j = s.project(body)
    cs = projected(s, j)
    assert kinds(cs) == {"line": 3}
    assert areas(s) == [pytest.approx(200, abs=1e-9)]


def test_intersect_a_slanted_cut_is_one_ellipse():
    d, body = cylinder()
    pa = d.plane("tilt", type="angle", base="XY", axis="X", angle="30 deg")
    pc = d.plane("mid", pa, offset=10 * math.cos(math.radians(30)))
    s = sk(d, pc)
    j = s.intersect(body)
    assert d.errors == {}
    cs = projected(s, j)
    assert kinds(cs) == {"ellipse": 1}
    assert areas(s) == [pytest.approx(math.pi * 100 / math.cos(math.radians(30)), abs=1e-6)]


# ---- Splines ---------------------------------------------------------------------------------

@pytest.mark.parametrize("waves", [2, 6, 12])
def test_a_spline_comes_through_exactly(waves):
    d = cc.Design("spl", show=False)
    b = sk(d, "XY")
    n = 4 * waves + 1
    pts = [(60.0 * i / (n - 1), 20 + (4 if i % 2 else -4)) for i in range(n)]
    sp = b.spline(*pts)
    b.line(pts[-1], (60, 0))
    b.line((60, 0), (0, 0))
    b.line((0, 0), pts[0])
    a0 = areas(b)
    d.extrude("E", b, 5)
    body = d.bodies[0]["id"]
    top = d.faces(body).normal("+Z").first
    s = sk(d, pl(d, "XY", 10))
    j = s.project(body, face=top)
    assert d.errors == {}
    cs = projected(s, j)
    assert kinds(cs) == {"spline": 1, "line": 3}
    spl = [c for c in cs if c["type"] == "spline"][0]
    P = s.points
    got = [P[p] for p in spl["points"]]
    if math.dist(got[0], pts[0]) > math.dist(got[0], pts[-1]):
        got.reverse()
    assert len(got) == n
    for a, e in zip(got, pts):
        assert a == pytest.approx(e, abs=1e-9)
    assert len(spl["knots"]) == n + spl["degree"] + 1
    assert areas(s) == [pytest.approx(a0[0], abs=1e-9)]
    # Onto a tilted plane: still one spline, its poles an affine image of the original's.
    tp = d.plane("tp", type="angle", base="XY", axis="X", angle="25 deg")
    s2 = sk(d, tp)
    j2 = s2.project(body, face=top)
    spl2 = [c for c in projected(s2, j2) if c["type"] == "spline"]
    assert len(spl2) == 1
    P2 = s2.points
    q = [P2[p] for p in spl2[0]["points"]]
    if math.dist(q[0], (pts[0][0], 0)) > math.dist(q[-1], (pts[0][0], 0)) and abs(q[0][0] - pts[0][0]) > 1e-6:
        q.reverse()
    # u = x (the plane turns about X), v = y cos 25 (the plane's Y the tilted one), up to its offset.
    c25 = math.cos(math.radians(25))
    off = q[0][1] - pts[0][1] * c25
    for a, e in zip(q, pts):
        assert a[0] == pytest.approx(e[0], abs=1e-9)
        assert a[1] == pytest.approx(e[1] * c25 + off, abs=1e-9)


# ---- Overlaps, end on, fillets ------------------------------------------------------------------

def test_l_block_from_the_front_is_five_lines():
    d = cc.Design("L", show=False)
    b = sk(d, "XY")
    b.polyline((0, 0), (30, 0), (30, 10), (10, 10), (10, 20), (0, 20), closed=True)
    d.extrude("E", b, 10)
    body = d.bodies[0]["id"]
    s = sk(d, pl(d, "XZ", -30))
    j = s.project(body)
    cs = projected(s, j)
    assert kinds(cs) == {"line": 5}
    # No overlaps: two lines on one carrier share at most an end.
    segs = [ends(s, c) for c in cs]
    for i, (a, b) in enumerate(segs):
        for c, e in segs[i + 1:]:
            d1 = (b[0] - a[0], b[1] - a[1])
            cr = lambda p: d1[0] * (p[1] - a[1]) - d1[1] * (p[0] - a[0])
            if abs(cr(c)) < 1e-9 and abs(cr(e)) < 1e-9:
                L = math.hypot(*d1)
                t = sorted([((c[0] - a[0]) * d1[0] + (c[1] - a[1]) * d1[1]) / L, ((e[0] - a[0]) * d1[0] + (e[1] - a[1]) * d1[1]) / L])
                assert t[0] >= L - 1e-9 or t[1] <= 1e-9
    assert areas(s) == [pytest.approx(100), pytest.approx(200)]
    assert s.project(body, outline=True)
    assert d.errors == {}


def test_an_edge_seen_end_on_is_a_point():
    d = cc.Design("box", show=False)
    b = sk(d, "XY")
    b.rect((0, 0), (20, 10))
    d.extrude("E", b, 5)
    body = d.bodies[0]["id"]
    vert = d.edges(body).parallel("Z").first
    s = sk(d, pl(d, "XY", 10))
    j = s.project(body, edges=[vert])
    assert d.errors == {}
    assert projected(s, j) == []
    assert j + ".0" in s.points


def test_a_box_from_above_shares_its_corners():
    d = cc.Design("box", show=False)
    b = sk(d, "XY")
    b.rect((0, 0), (30, 20))
    d.extrude("E", b, 10)
    s = sk(d, pl(d, "XY", 20))
    j = s.project(d.bodies[0]["id"])
    cs = projected(s, j)
    assert kinds(cs) == {"line": 4}
    corners = {p for c in cs for p in (c["p0"], c["p1"])}
    assert len(corners) == 4
    aliases = s._info().get("aliases", {})
    assert len(aliases) == 4 and all(v in corners for v in aliases.values())
    # A constraint on either name of a corner: the same point.
    other = next(iter(aliases))
    c = s.circle(other, r=2)
    assert s._position(c.center) == pytest.approx(s.points[aliases[other]])
    assert d.errors == {}


def test_filleted_box_from_above():
    d = cc.Design("fil", show=False)
    b = sk(d, "XY")
    b.rect((0, 0), (40, 20))
    d.extrude("E", b, 10)
    body = d.bodies[0]["id"]
    d.fillet("F", d.edges(body), 3)
    assert d.errors == {}
    body = d.bodies[0]["id"]
    s = sk(d, pl(d, "XY", 30))
    j = s.project(body)
    assert set(kinds(projected(s, j))) <= {"line", "arc", "circle"}
    s2 = sk(d, pl(d, "XY", 40))
    j2 = s2.project(body, outline=True)
    assert kinds(projected(s2, j2)) == {"line": 4, "arc": 4}
    assert areas(s2) == [pytest.approx(800 - (36 - 9 * math.pi), abs=1e-6)]


def test_plate_with_filleted_holes_from_the_front():
    d = cc.Design("holes", show=False)
    b = sk(d, "XY")
    b.rect((0, 0), (200, 200))
    for i in range(10):
        for k in range(10):
            b.circle((10 + 20 * i, 10 + 20 * k), r=3)
    d.extrude("E", b, 5)
    body = d.bodies[0]["id"]
    d.fillet("F", d.edges(body).type("circle"), 1)
    assert d.errors == {}
    body = d.bodies[0]["id"]
    before = json.loads(cc._native.projection_stats())
    t0 = time.time()
    s = sk(d, pl(d, "XZ", -40))
    j = s.project(body)
    cold = time.time() - t0
    cs = projected(s, j)
    assert set(kinds(cs)) <= {"line", "arc", "circle"}   # no splines
    s2 = sk(d, pl(d, "XZ", -50))
    j2 = s2.project(body, outline=True)
    assert kinds(projected(s2, j2)) == {"line": 4}
    assert areas(s2) == [pytest.approx(1000, abs=1e-6)]
    # Editing a sketch doesn't work its projection out again: the cache has it.
    mid = json.loads(cc._native.projection_stats())
    s.point((5, 5))
    s.point((6, 6))
    after = json.loads(cc._native.projection_stats())
    assert after["misses"] == mid["misses"]
    assert after["hits"] > mid["hits"]
    assert cold < 20   # (generous: a debug build on a busy machine)


# ---- Ids that stay ---------------------------------------------------------------------------

def test_ids_stay_through_upstream_changes():
    d = cc.Design("ids", show=False)
    b = d.sketch("b", "XY")
    b.rect((0, 0), (30, 20))
    d.extrude("E", b, 10)
    body = d.bodies[0]["id"]
    top = d.sketch("top", d.plane("p", "XY", offset=20))
    j = top.project(body)
    P = top.points
    corner = [k for k in P if k.startswith(j + ".") and abs(P[k][0] - 30) < 1e-6 and abs(P[k][1] - 20) < 1e-6][0]
    c = top.circle(corner, r=2)
    ids = sorted(x["id"] for x in projected(top, j))
    # A hole upstream: the circle stays, and no curve that was there changes its id.
    b.circle((10, 10), r=3)
    assert d.errors == {}
    assert top.points[c.center] == pytest.approx((30, 20))
    now = {x["id"]: x for x in projected(top, j)}
    assert set(ids) <= set(now)
    # A fillet upstream at the corner at the origin: the circle stays at (30, 20).
    e0 = [e for e in d.edges(body).parallel("Z") if abs(e["c"][0]) < 1e-6 and abs(e["c"][1]) < 1e-6]
    d.rollback("E")
    d.fillet("F", e0[:1], 4)
    d.rollback(None)
    assert d.errors == {}
    assert top.points[c.center] == pytest.approx((30, 20))


def test_a_constraint_on_a_silhouette_that_goes_warns_and_comes_back():
    d = cc.Design("lost", show=False)
    d.param("a", "40 deg")
    p = d.plane("t", type="angle", base="XY", axis="X", angle="a")
    b = sk(d, p)
    b.circle((0, 0), r=10)
    d.extrude("E", b, 15)
    body = d.bodies[0]["id"]
    s = sk(d, pl(d, "XY", -40))
    j = s.project(body)
    lines = [c for c in projected(s, j) if c["type"] == "line"]
    assert len(lines) == 2
    a, e = ends(s, lines[0])
    q = s.point(((a[0] + e[0]) / 2 + 3, (a[1] + e[1]) / 2))
    s.coincident(q, lines[0]["id"])
    assert d.errors == {}
    kid = s._data()["constraints"][-1]["id"]
    # Stood on end: no silhouettes, the constraint left out (said), still in the data.
    d.set(a="0 deg")
    assert any("projected geometry changed" in m for m in d.errors.get(s.name, [])), d.errors
    assert kid in [k["id"] for k in s._data()["constraints"]]
    # Back: it holds again.
    d.set(a="40 deg")
    assert d.errors == {}
    lines = {c["id"]: c for c in projected(s, j) if c["type"] == "line"}
    a, e = ends(s, lines[[k["refs"] for k in s._data()["constraints"] if k["id"] == kid][0][1]])
    x, y = s.points[q]
    assert abs((e[0] - a[0]) * (y - a[1]) - (e[1] - a[1]) * (x - a[0])) < 1e-6


def test_old_files_projections_rebuild_as_they_were():
    # Saved by the build before the rewrite: a box projected whole with a circle on its corner at (30, 20) (j1.1.0 then);
    # a cylinder projected from the front, a point 3 mm left of its seam line j1.0 (at x = 70).
    d = cc.open(os.path.join(PARTS, "legacy_projection.ccd"), show=False)
    assert d.errors == {}
    top = d.sketch_of("Top")
    c = [x for x in top.curves if x["type"] == "circle" and not x.get("projected")][0]
    assert top.points[c["center"]] == pytest.approx((30, 20))
    front = d.sketch_of("Front")
    cs = projected(front, "j1")
    assert kinds(cs) == {"line": 4}
    seam = [x for x in cs if x["id"] == "j1.0"][0]
    a, b = ends(front, seam)
    assert a[0] == pytest.approx(70) and b[0] == pytest.approx(70)   # now the silhouette there
    p = [k for k in front.points if not k.startswith("j") and k != "O"][0]
    assert front.points[p] == pytest.approx((67, 10), abs=1e-6)
    # The next edit keeps what it gives now.
    assert "made" not in front._data()["projections"][0]
    front.point((0, 30))
    assert "made" in front._data()["projections"][0]
    assert d.errors == {}


def test_stored_curves_come_in_exactly(tmp_path):
    # An assembly's reference sketch with an ellipse and a spline, taken into a part: both as they are.
    folder = str(tmp_path)
    part = cc.Design("Plate")
    ps = part.sketch("sk", "XY")
    ps.rect_center((0, 0), 40, 20)
    part.extrude("E", ps, 5)
    path = os.path.join(folder, "Plate.ccd")
    part.save(path)
    asm = cc.Design("Rig", kind="assembly")
    asm.insert_design(path)
    lay = asm.sketch("Layout", "XY")
    lay.ellipse((5, 5), (15, 5), 4)
    lay.spline((0, 20), (10, 30), (20, 15), (30, 25))
    asm.save(os.path.join(folder, "Rig.cca"))
    p = cc.open(path, show=False)
    found = p.assemblies_using()
    s = p.sketch_from_assembly(found[0], "Layout")
    assert p.errors == {}
    cs = [c for c in s.curves if c["id"].startswith("asm.")]
    assert kinds(cs) == {"ellipse": 1, "spline": 1}
    e = [c for c in cs if c["type"] == "ellipse"][0]
    assert e["major_radius"] == pytest.approx(10, abs=1e-9) and e["minor_radius"] == pytest.approx(4, abs=1e-9)
    sp = [c for c in cs if c["type"] == "spline"][0]
    got = [s.points[q] for q in sp["points"]]
    if got[0][0] > got[-1][0]:
        got.reverse()
    assert [tuple(round(v, 9) for v in q) for q in got] == [(0, 20), (10, 30), (20, 15), (30, 25)]


# ---- Project / Intersect options (projection.md 4.10): Projection Link and Construction

def box_and_plane():
    d = cc.Design("opts", show=False)
    d.param("w", "40 mm")
    b = sk(d, "XY")
    b.rect((0, 0), ("w", 30))
    d.extrude("E", b, 10)
    return d, d.bodies[0]["id"]


def xs(s, j):
    out = set()
    for c in projected(s, j):
        if c["type"] == "line":
            for p in ends(s, c):
                out.add(round(p[0], 6))
    return sorted(out)


def test_projection_link_off_is_taken_once():
    d, body = box_and_plane()
    linked = sk(d, pl(d, "XY", 20))
    j1 = linked.project(body, face=d.faces(body).normal("+Z").first)
    frozen = sk(d, pl(d, "XY", 25))
    j2 = frozen.project(body, face=d.faces(body).normal("+Z").first, linked=False)
    assert d.errors == {}
    assert xs(linked, j1) == xs(frozen, j2) == [0, 40]
    assert sorted(c["id"] for c in projected(frozen, j2)) == sorted(c["id"] for c in projected(linked, j1)), "the same ids"
    pj = [p for p in frozen._data()["projections"] if p["id"] == j2][0]
    assert "curves" in pj and pj["linked"] is False and "body" not in pj and "face" not in pj, pj
    assert all(c["projected"] for c in projected(frozen, j2))
    # The body changes: the linked one follows, the other stays as it was.
    d.set(w="60 mm")
    assert d.errors == {}
    assert xs(linked, j1) == [0, 60]
    assert xs(frozen, j2) == [0, 40]
    # A constraint on the frozen geometry holds (plain fixed curves).
    c = frozen.circle((10, 10), r=3)
    frozen.tangent(c, j2 + ".0")
    assert d.errors == {}
    # The body gone altogether: the frozen curves are still there.
    d.suppress("E")
    assert xs(frozen, j2) == [0, 40]
    assert frozen.name not in d.errors, d.errors


def test_projection_construction():
    d, body = box_and_plane()
    s = sk(d, pl(d, "XY", 20))
    j = s.project(body, face=d.faces(body).normal("+Z").first, construction=True)
    assert d.errors == {}
    cs = projected(s, j)
    assert len(cs) == 4 and all(c.get("construction") for c in cs), cs
    assert s.profiles() == [], "construction curves make no profiles"
    # Both at once, and on Intersect too.
    s2 = sk(d, pl(d, "XY", 5))
    j2 = s2.intersect(body, linked=False, construction=True)
    cs = projected(s2, j2)
    assert len(cs) == 4 and all(c.get("construction") for c in cs), cs
    pj = [p for p in s2._data()["projections"] if p["id"] == j2][0]
    assert pj.get("construction") is True and pj.get("linked") is False and "curves" in pj
    d.set(w="60 mm")
    assert xs(s2, j2) == [0, 40], "not linked: stays"
    s3 = sk(d, pl(d, "XY", 6))
    j3 = s3.intersect(body)
    assert xs(s3, j3) == [0, 60] and not any(c.get("construction") for c in projected(s3, j3))

"""d.classify / d.inside / d.distance / d.surface_samples / d.fit_placement: point queries on bodies, many points at once
(cc/kernel/Query.h), and the rigid fit of one body onto another of its shape."""
import math
import os
import time

import numpy as np
import pytest

import cleancad as cc


def block(d, name="Block"):
    s = d.sketch(name + " sketch", "XY")
    s.rect((0, 0), (10, 10))
    return d.extrude(name, s, 10)


def cylinder(d, r=7.0, h=20.0):
    s = d.sketch("c", "XY")
    s.circle((0, 0), r=r)
    return d.extrude("Cyl", s, h)


def test_inside_outside_and_on_a_box():
    d = cc.Design("q", show=False)
    block(d)
    b = d.bodies[0]["id"]
    pts = [(5, 5, 5), (5, 5, 15), (10, 5, 5), (-1e-3, 5, 5), (1e-3, 5, 5), (0, 0, 0)]
    assert d.classify(b, pts).tolist() == [1, -1, 0, -1, 1, 0]
    assert d.inside(b, pts).tolist() == [True, False, True, False, True, True]
    assert d.inside(b, pts, boundary=False).tolist() == [True, False, False, False, True, False]
    assert d.inside("Body1", (5, 5, 5)) is True and d.classify(b, (20, 0, 0)) == -1


def test_exact_next_to_a_curved_surface_where_the_triangles_cant_tell():
    d = cc.Design("q", show=False)
    cylinder(d)
    b = d.bodies[0]["id"]
    # Between two of the triangles' corners the chord is inside the circle: a point just inside the circle there is outside
    # the triangles. The classifier on the B-rep says.
    angles = np.linspace(0, 2 * math.pi, 361)[:-1]
    inner = np.c_[6.9999 * np.cos(angles), 6.9999 * np.sin(angles), np.full(360, 10.0)]
    outer = np.c_[7.0001 * np.cos(angles), 7.0001 * np.sin(angles), np.full(360, 10.0)]
    assert d.inside(b, inner, tol=1e-6).all()
    assert not d.inside(b, outer, tol=1e-6).any()
    near = d.distance(outer, b)
    assert near["distance"] == pytest.approx(np.full(360, 1e-4), abs=1e-9), "exact on the cylinder"
    assert np.linalg.norm(near["point"][:, :2], axis=1) == pytest.approx(np.full(360, 7.0), abs=1e-9)
    rough = d.distance(outer, b, exact=False)
    assert np.abs(rough["distance"] - 1e-4).max() < 7 * 2e-3 * 3, "on the triangles: within their chord error"


def test_distance_signs_faces_and_one_point():
    d = cc.Design("q", show=False)
    block(d)
    b = d.bodies[0]["id"]
    r = d.distance([(5, 5, 20), (5, 5, 9), (13, 14, 5)], b)
    assert r["distance"] == pytest.approx([10, -1, 5], abs=1e-9)
    assert r["point"] == pytest.approx(np.array([(5, 5, 10), (5, 5, 10), (10, 10, 5)]), abs=1e-9)
    top = d.faces(b).normal("+Z").max("Z").first
    assert r["face"][0] == r["face"][1] == top["topo"]
    one = d.distance((5, 5, 12), "Body1")
    assert one["distance"] == pytest.approx(2) and one["face"] == top["topo"]


def test_a_body_of_an_occurrence_is_queried_where_it_is(tmp_path):
    p = cc.Design("part", show=False)
    block(p)
    path = os.path.join(str(tmp_path), "part.ccd")
    p.save(path)
    a = cc.Design("asm", kind="assembly", show=False)
    q = a.insert_design(path, transform=(100, 0, 0), name="P:1")
    body = a.bodies[0]["id"] + "@" + str(q)
    assert a.inside(body, [(105, 5, 5), (5, 5, 5)]).tolist() == [True, False]
    r = a.distance((105, 5, 13), body)
    assert r["distance"] == pytest.approx(3) and r["point"] == pytest.approx((105, 5, 10))
    s = a.surface_samples(body, 200)
    assert s.shape == (200, 3) and s[:, 0].min() >= 100 - 1e-9


def test_many_points_at_once_are_quick():
    d = cc.Design("q", show=False)
    cylinder(d)
    b = d.bodies[0]["id"]
    rng = np.random.default_rng(3)
    pts = rng.uniform((-10, -10, -5), (10, 10, 25), (20000, 3))
    t = time.perf_counter()
    got = d.inside(b, pts)
    seconds = time.perf_counter() - t
    want = (np.hypot(pts[:, 0], pts[:, 1]) <= 7) & (pts[:, 2] >= 0) & (pts[:, 2] <= 20)
    assert (got == want).all()
    assert seconds < 5, seconds


def test_a_mesh_body_by_its_triangles(tmp_path):
    src = cc.Design("src", show=False)
    block(src)
    stl = os.path.join(str(tmp_path), "b.stl")
    src.export(stl)
    d = cc.Design("mesh", show=False)
    m = d.import_file(stl)["bodies"][0]
    assert d.classify(m, [(5, 5, 5), (5, 5, 12), (5, 5, 10)]).tolist() == [1, -1, 0]
    assert d.distance((5, 5, 12), m)["distance"] == pytest.approx(2, abs=1e-6)


def l_shape(d, name):
    s = d.sketch(name + " s", "XY")
    s.polyline((0, 0), (30, 0), (30, 8), (8, 8), (8, 20), (0, 20), closed=True)
    d.extrude(name, s, 5)
    return d.bodies[-1]["id"]


def test_fit_placement_puts_one_body_onto_another_of_its_shape():
    d = cc.Design("fit", show=False)
    first = l_shape(d, "L")
    # The same shape somewhere else: turned 30 degrees about a tilted axis and moved.
    a = math.radians(30)
    axis = np.array([1.0, 2.0, 2.0]) / 3
    K = np.array([[0, -axis[2], axis[1]], [axis[2], 0, -axis[0]], [-axis[1], axis[0], 0]])
    R = np.eye(3) + math.sin(a) * K + (1 - math.cos(a)) * K @ K
    M = np.hstack([R, np.array([[40.0], [-15.0], [12.0]])])
    d.move_body("Copy", [first], matrix=[float(v) for v in M.reshape(-1)], copy=True)
    second = [b["id"] for b in d.bodies if b["id"] != first][0]
    fit = d.fit_placement(first, second)
    assert fit["rms"] < 1e-3 and fit["max"] < 5e-3 and fit["reverse_rms"] < 1e-3, fit
    assert np.asarray(fit["transform"]).reshape(3, 4) == pytest.approx(M, abs=1e-3)
    d.fit_placement(first, second, apply="move", name="Onto")
    both = d.interference()
    assert both and both[0]["volume"] == pytest.approx(d.body(second)["volume"], rel=1e-3), both


def test_fit_placement_moves_an_occurrence(tmp_path):
    p = cc.Design("part", show=False)
    l_shape(p, "L")
    path = os.path.join(str(tmp_path), "l.ccd")
    p.save(path)
    a = cc.Design("asm", kind="assembly", show=False)
    q1 = a.insert_design(path, name="L:1")
    q2 = a.insert_design(path, transform={"x": 50, "y": 10, "rz": 90}, name="L:2")
    body = a.bodies[0]["id"]
    fit = a.fit_placement(body + "@" + str(q1), body + "@" + str(q2), apply="occurrence")
    assert fit["rms"] < 1e-3, fit
    assert a.world(q1) == pytest.approx(a.world(q2), abs=1e-3)

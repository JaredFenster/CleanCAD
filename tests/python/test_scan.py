"""cc.scan: from a noisy mesh to a constrained, dimensioned, solid model."""
import math
import os
import struct

import numpy as np
import pytest

import cleancad as cc

scan = cc.scan


def write_stl(path, v, f):
    with open(path, "wb") as out:
        out.write(b"\0" * 80)
        out.write(struct.pack("<I", len(f)))
        for t in f:
            out.write(struct.pack("<3f", 0, 0, 0))
            for k in t:
                out.write(struct.pack("<3f", *v[k]))
            out.write(struct.pack("<H", 0))


def noisy_scan(tmp_path, build, sigma=0.03, name="scan", deflection=0.05, seed=1):
    """A body made here, meshed, every point jiggled, as an STL into a new design."""
    src = cc.Design("truth", show=False)
    build(src)
    src.tessellate("T", deflection=deflection)
    v, f = scan.arrays(src, "Body1")
    v = v + np.random.default_rng(seed).normal(0, sigma, v.shape)
    p = tmp_path / (name + ".stl")
    write_stl(p, v, f)
    d = cc.Design("reverse", show=False)
    made = d.import_file(str(p))
    d.rename_body(made["bodies"][0], "Scan")
    return d


def slot_with_hole(d):
    """A slot 36 between centres and 24 wide, 6 thick about Z = 0, a 10 hole in the middle."""
    s = d.sketch("sk", "XY")
    s.slot((-18, 0), (18, 0), width=24)
    s.circle((0, 0), d="10 mm")
    d.extrude("E", s, 3, direction="symmetric")
    assert not d.errors, d.errors


def test_inspect_says_what_it_is(tmp_path):
    d = noisy_scan(tmp_path, slot_with_hole)
    info = scan.inspect(d, "Scan")
    assert info["closed"]
    assert info["size"][0] == pytest.approx(60, abs=0.5)
    assert info["size"][2] == pytest.approx(6, abs=0.5)
    # Sigma 0.03 of noise on each point.
    assert 0.005 < info["noise"]["median"] < 0.08
    assert info["planes"], "two big flats, at least"
    assert abs(info["planes"][0]["normal"][2]) > 0.98


def test_arrays_are_the_mesh(tmp_path):
    d = noisy_scan(tmp_path, slot_with_hole)
    v, f = scan.arrays(d, "Scan")
    assert v.shape[1] == 3 and f.shape[1] == 3
    assert f.max() < len(v)


def test_planes_on_a_box():
    d = cc.Design("t", show=False)
    d.box("B", 40, 30, 20)
    d.tessellate("T")
    found = scan.planes(d, "Body1")
    assert len(found) == 6
    assert found[0]["area"] == pytest.approx(1200)
    assert abs(found[0]["normal"][2]) == pytest.approx(1)
    assert found[0]["rms"] == pytest.approx(0, abs=1e-6)


def test_align_lays_it_flat_and_square():
    d = cc.Design("t", show=False)
    d.box("B", 60, 20, 8)
    d.tessellate("T")
    d.move_body("Tilt", ["Body1"], rx="25 deg", ry="-40 deg", rz="17 deg", x=30, y=-12, z=7)
    assert not d.errors, d.errors
    r = scan.align(d, "Body1")
    assert not d.errors, d.errors
    lo, hi = d.bodies[0]["bbox"]
    size = [hi[i] - lo[i] for i in range(3)]
    assert size[0] == pytest.approx(60, abs=0.01)
    assert size[1] == pytest.approx(20, abs=0.01)
    assert size[2] == pytest.approx(8, abs=0.01)
    assert lo[2] == pytest.approx(0, abs=0.01)
    assert (hi[0] + lo[0]) / 2 == pytest.approx(0, abs=0.01)
    # A move like any other: undo takes it back.
    d.undo()
    assert d.bodies[0]["bbox"][1][2] - d.bodies[0]["bbox"][0][2] > 9


def test_section_loops(tmp_path):
    d = noisy_scan(tmp_path, slot_with_hole)
    sec = scan.section(d, "Scan", "XY", 0.5)
    assert len(sec) == 2
    assert all(sec.closed)
    sizes = sorted(np.ptp(p[:, 0]) for p in sec.loops)
    assert sizes[0] == pytest.approx(10, abs=0.3)
    assert sizes[1] == pytest.approx(60, abs=0.3)


def test_section_that_misses(tmp_path):
    d = noisy_scan(tmp_path, slot_with_hole)
    assert len(scan.section(d, "Scan", "XY", 500)) == 0
    with pytest.raises(ValueError):
        scan.fit_section(d, "Scan", "XY", "x", offset=500)


def test_fit_loop_circle_and_slot():
    a = np.linspace(0, 2 * np.pi, 200, endpoint=False)
    rng = np.random.default_rng(2)
    circle = np.column_stack([3 + 7 * np.cos(a), -2 + 7 * np.sin(a)]) + rng.normal(0, 0.02, (200, 2))
    f = scan.fit_loop(circle, 0.1)
    assert f["type"] == "circle"
    assert f["radius"] == pytest.approx(7, abs=0.02)
    assert f["center"] == pytest.approx([3, -2], abs=0.02)
    right = np.column_stack([18 + 12 * np.sin(np.linspace(0, np.pi, 60)), 12 * np.cos(np.linspace(0, np.pi, 60))])
    left = np.column_stack([-18 - 12 * np.sin(np.linspace(0, np.pi, 60)), -12 * np.cos(np.linspace(0, np.pi, 60))])
    top = np.column_stack([np.linspace(-18, 18, 40), np.full(40, 12.0)])
    bottom = top[::-1] * [1, -1]
    slot = np.vstack([right, bottom, left, top])
    f = scan.fit_loop(slot, 0.1)
    assert f["type"] == "slot"
    assert f["radius"] == pytest.approx(12, abs=0.05)
    assert np.linalg.norm(np.subtract(f["c1"], f["c0"])) == pytest.approx(36, abs=0.1)


def test_fit_loop_polygon_finds_corners():
    corners = np.array([[0, 0], [50, 0], [50, 30], [20, 30], [0, 10]], float)
    pts = []
    for a, b in zip(corners, np.roll(corners, -1, axis=0)):
        pts += [a + (b - a) * t for t in np.linspace(0, 1, 40, endpoint=False)]
    p = np.array(pts) + np.random.default_rng(3).normal(0, 0.02, (len(pts), 2))
    f = scan.fit_loop(p, 0.15)
    assert f["type"] == "chain"
    assert len(f["pieces"]) == 5
    assert all(q["type"] == "line" for q in f["pieces"])
    got = np.array([q["a"] for q in f["pieces"]])
    for c in corners:
        assert np.linalg.norm(got - c, axis=1).min() < 0.1


def test_snap():
    assert scan.snap(11.97) == 12
    assert scan.snap(4.52) == 4.5
    assert scan.snap(3.333) == pytest.approx(3.3)
    assert scan.snap(47.03) == 47


def test_mesh_to_parametric(tmp_path):
    'CleanCAD test mesh to parametric.'
    d = noisy_scan(tmp_path, slot_with_hole)
    res = scan.fit_section(d, "Scan", "XY", "outline", offset=0.5, tol=0.2)
    assert res["dof"] == 0, res
    assert sorted(res["loops"]) == ["circle", "slot"]
    assert res["fit"]["p90_mm"] < 0.15
    values = sorted(round(q["value"], 3) for q in res["sketch"].dimensions if not q.get("driven"))
    assert values == [10.0, 12.0, 36.0]        # hole diameter, slot radius, centre distance: no more, no less
    # The sketch stands on the slice at Z = 0.5, and the part runs from Z = -3 to 3.
    d.extrude("body", res["sketch"], 6, op="new", start_offset="-3.5 mm")
    assert not d.errors, d.errors
    dev = scan.deviation(d, "Scan")
    assert dev["mesh_to_body"]["p90_mm"] < 0.1
    assert dev["body_to_mesh"]["p90_mm"] < 0.1
    cyl = scan.fit_cylinder(d, "Scan", (5, 0, 0), radius=7)
    assert cyl["radius"] == pytest.approx(5, abs=0.05)
    assert abs(cyl["axis_dir"][2]) == pytest.approx(1, abs=1e-3)


def test_it_stays_parametric(tmp_path):
    d = noisy_scan(tmp_path, slot_with_hole)
    res = scan.fit_section(d, "Scan", "XY", "outline", offset=0.5, tol=0.2)
    s = res["sketch"]
    assert res["dof"] == 0
    for q in s.dimensions:
        if q["value"] == pytest.approx(10.0):
            d.set(**{q["param"]: "14 mm"})
            break
    d.extrude("body", s, 6, op="new")
    assert not d.errors, d.errors
    circles = [c for c in s.curves if c["type"] == "circle"]
    assert circles[0]["radius"] == pytest.approx(7, abs=1e-6)


def l_bracket(d):
    s = d.sketch("sk", "XY")
    s.polyline((0, 0), (60, 0), (60, 10), (15, 10), (15, 40), (0, 40), closed=True)
    d.extrude("E", s, 20)
    assert not d.errors, d.errors


def test_a_polygon_outline_snaps_square(tmp_path):
    d = noisy_scan(tmp_path, l_bracket, deflection=0.05, sigma=0.02)
    d.mesh_remesh("Dense", edge_length=2)
    res = scan.fit_section(d, "Scan", "XY", "outline", offset=10, tol=0.15)
    assert res["loops"] == ["chain"]
    s = res["sketch"]
    lines = [c for c in s.curves if c["type"] == "line" and not c.get("construction")]
    assert len(lines) == 6
    kinds = [k[0] for k in res["intent"]]
    assert kinds.count("horizontal") + kinds.count("vertical") >= 5
    assert res["dof"] == 0, s.status()
    values = sorted(round(q["value"], 3) for q in s.dimensions if not q.get("driven"))
    for v in (10, 15, 60):
        assert float(v) in values, values


def test_deviation_of_a_good_and_a_bad_body(tmp_path):
    d = noisy_scan(tmp_path, slot_with_hole, sigma=0.01)
    r = d.sketch("good", "XY")
    r.slot((-18, 0), (18, 0), width=24)
    r.circle((0, 0), d="10 mm")
    d.extrude("B", r, 3, direction="symmetric", op="new")
    good = scan.deviation(d, "Scan")
    assert good["mesh_to_body"]["p90_mm"] < 0.03
    d.edit("B", distance="10 mm")
    bad = scan.deviation(d, "Scan")
    assert bad["mesh_to_body"]["max_mm"] > 1
    assert bad["body_to_mesh"]["max_mm"] > 1


def test_body_review_points_at_the_place(tmp_path):
    d = noisy_scan(tmp_path, slot_with_hole, sigma=0.01)
    r = d.sketch("wrong", "XY")
    r.slot((-18, 0), (18, 0), width=24)
    # The hole is missing from this body: the review should find it there.
    d.extrude("B", r, 3, direction="symmetric", op="new")
    rev = scan.body_review(d, "Scan", tolerance=0.2)
    assert rev["places"], rev
    worst = rev["places"][0]
    assert math.hypot(worst["at"][0], worst["at"][1]) < 8
    assert worst["kind"] == "too much"
    assert rev["within"] < 1


def test_fit_params_finds_named_values():
    d = cc.Design("t", show=False)
    d.param("w", "30 mm")
    d.param("h", "12 mm")
    s = d.sketch("sk", "XY")
    s.rect_center((0, 0), "w", "h")
    target = []
    for x in np.linspace(-20, 20, 30):
        target += [(x, 7.5), (x, -7.5)]
    for y in np.linspace(-7, 7, 12):
        target += [(20.02, y), (-19.98, y)]
    r = scan.fit_params(d, s, ["w", "h"], np.array(target), round_to=0.5, tol=0.3)
    assert r["values"]["w"] == pytest.approx(40, abs=0.01)
    assert r["values"]["h"] == pytest.approx(15, abs=0.01)
    assert r["p90_mm"] < 0.1
    assert d.params["w"] == pytest.approx(40)


def test_fit_params_shrugs_off_a_stray_point():
    d = cc.Design("t", show=False)
    d.param("w", "30 mm")
    s = d.sketch("sk", "XY")
    s.circle((0, 0), d="w")
    a = np.linspace(0, 2 * np.pi, 100, endpoint=False)
    target = list(np.column_stack([20 * np.cos(a), 20 * np.sin(a)]))
    target += [np.array([40.0, 0.0])] * 3     # a stray
    r = scan.fit_params(d, s, ["w"], np.array(target), tol=0.3)
    assert r["values"]["w"] == pytest.approx(40, abs=0.3)


def test_surface_from_a_region(tmp_path):
    def dome(d):
        d.sphere("S", 200)
    src = noisy_scan(tmp_path, dome, sigma=0.02, deflection=0.01)
    made = scan.surface(src, "Cap", "Scan", box=[[-40, -40, 80], [40, 40, 101]])
    assert not src.errors, src.errors
    b = [x for x in src.bodies if x["kind"] == "surface"]
    assert len(b) == 1
    # It covers the region it was asked for, square to it, and stays on the sphere (scatter 0.02, chords of 0.1) all over.
    v, _ = scan.arrays(src, b[0]["name"])
    assert np.ptp(v[:, 0]) == pytest.approx(80, abs=8) and np.ptp(v[:, 1]) == pytest.approx(80, abs=8)
    r = np.linalg.norm(v, axis=1)
    assert np.abs(r - 100).max() < 0.6


def test_noise_isnt_fooled_by_curvature(tmp_path):
    def dome(d):
        d.sphere("S", 200)
    for sigma in (0.0, 0.05):
        d = noisy_scan(tmp_path, dome, sigma=sigma, deflection=0.1, name="n%d" % int(sigma * 100))
        n = scan.noise(d, "Scan")
        # Chords of 0.1 on the true sphere, and whatever is put on top.
        assert n["median"] < 0.02 + 1.5 * sigma, n
        if sigma:
            assert n["median"] > 0.5 * sigma, n


def test_surface_refuses_what_isnt_a_height_field(tmp_path):
    def ball(d):
        d.sphere("S", 40)
    src = noisy_scan(tmp_path, ball, sigma=0.01, deflection=0.1)
    scan.surface(src, "All", "Scan")
    assert "All" in src.errors
    assert "height" in str(src.errors["All"]) or "over" in str(src.errors["All"])


def test_workflow_runs_end_to_end(tmp_path):
    d = noisy_scan(tmp_path, slot_with_hole)
    # Bring it up off the plane so it's a one-way extrude.
    d.move_body("Up", ["Scan"], z=3)
    r = scan.workflow(d, "Scan", offset=3.0, height=6, name="part", symmetric=True)
    assert r["section"]["dof"] == 0
    assert r["deviation"]["mesh_to_body"]["p90_mm"] < 0.15
    assert r["seconds"] < 10
    assert not d.errors, d.errors



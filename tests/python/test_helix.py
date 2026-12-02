"""Helices exactly: Coil's sections (volumes against Pappus for a screw motion), the Helix curve (points on the true helix), a
sweep along it and a twisted sweep (every point of the result the distance from the axis its profile had), and a groove cut
into a drum by each."""
import math

import numpy as np
import pytest

import cleancad as cc


def design():
    return cc.Design("helix", show=False)


def radii(d, body, axis_point=(0, 0), axis="z"):
    """The distance from the axis (Z through axis_point) of every point of the body's faces as meshed (points on the faces)."""
    pts, _ = cc.scan.arrays(d, body)
    return np.hypot(pts[:, 0] - axis_point[0], pts[:, 1] - axis_point[1]), pts


def sector(s, r0, r1, half_deg):
    """An annular sector about the sketch's origin, r0..r1, -half..+half degrees."""
    a = math.radians(half_deg)
    l1 = s.line((r0 * math.cos(-a), r0 * math.sin(-a)), (r1 * math.cos(-a), r1 * math.sin(-a)))
    l2 = s.line((r0 * math.cos(a), r0 * math.sin(a)), (r1 * math.cos(a), r1 * math.sin(a)))
    s.arc((0, 0), l1.p1, l2.p1)
    s.arc((0, 0), l1.p0, l2.p0)
    return (r0 + r1) / 2, 0.0


# ---- Coil sections


@pytest.mark.parametrize("shape", ["square", "triangle_external", "triangle_internal"])
@pytest.mark.parametrize("position", ["center", "inside", "outside"])
def test_coil_section_volume_is_pappus_for_a_screw(shape, position):
    d = design()
    D, p, n, s = 30.0, 6.0, 3.0, 2.0
    d.coil("C", D, p, n, s, section_shape=shape, section_position=position)
    assert not d.errors, d.errors
    t = s if shape == "square" else s * math.sqrt(3) / 2
    rho0 = {"center": 0.0, "inside": -t / 2, "outside": t / 2}[position]
    area = s * s if shape == "square" else s * t / 2
    centroid = rho0 + {"square": 0.0, "triangle_external": -t / 6, "triangle_internal": t / 6}[shape]
    expected = area * 2 * math.pi * (D / 2 + centroid) * n
    assert d.bodies[0]["volume"] == pytest.approx(expected, rel=1e-4)
    r, _ = radii(d, d.bodies[0])
    assert r.min() == pytest.approx(D / 2 + rho0 - t / 2, abs=1e-4)
    assert r.max() == pytest.approx(D / 2 + rho0 + t / 2, abs=1e-4)


def test_coil_height_or_revolutions_and_its_hand():
    a = design()
    a.coil("A", 20, 5, 4, 1.5, section_shape="square")
    b = design()
    b.coil("B", 20, 5, None, 1.5, section_shape="square", height=20)
    c = design()
    c.coil("C", 20, None, 4, 1.5, section_shape="square", height=20, left_handed=True)
    for x in (a, b, c):
        assert not x.errors, x.errors
    va = a.bodies[0]["volume"]
    assert b.bodies[0]["volume"] == pytest.approx(va, rel=1e-6)
    assert c.bodies[0]["volume"] == pytest.approx(va, rel=1e-4)
    lo, hi = a.bodies[0]["bbox"]
    assert hi[2] - lo[2] == pytest.approx(20 + 1.5, abs=1e-3)


def face_kinds(d, b=None):
    out = {}
    for f in d.faces(b or d.bodies[0]["id"]):
        out[f["type"]] = out.get(f["type"], 0) + 1
    return out


@pytest.mark.parametrize("left", [False, True])
def test_square_coil_is_built_face_by_face(left):
    """As Fusion's: the sides at one radius true cylinders (half-turn pieces, joined up to a turn), the walls ruled
    B-spline faces half a turn each; the volume Pappus's to 1e-9 (the sweep's was 1e-8 off)."""
    d = design()
    D, p, n, s = 6.0, 0.925, 6, 0.55
    d.coil("C", D, p, n, s, section_shape="square", left_handed=left)
    assert not d.errors, d.errors
    kinds = face_kinds(d)
    assert kinds == {"cylinder": 12, "bspline": 24, "plane": 2}, kinds
    assert d.measure(d.bodies[0]["id"])["volume"] == pytest.approx(s * s * 2 * math.pi * D / 2 * n, rel=1e-9)
    assert d.bodies[0]["volume"] == pytest.approx(s * s * 2 * math.pi * D / 2 * n, rel=1e-7)
    r = [f["r"] for f in d.faces().type("cylinder")]
    assert sorted(set(round(x, 9) for x in r)) == [D / 2 - s / 2, D / 2 + s / 2]
    # One made before (no "exact" in its data) is swept as it was: B-spline faces all round.
    e = design()
    e._add_feature("primitive", "Old", {"kind": "coil", "op": "new", "diameter": "6 mm", "pitch": "0.925 mm", "revolutions": "6",
                                        "section": "0.55 mm", "section_shape": "square", "left_handed": left})
    assert not e.errors, e.errors
    assert face_kinds(e) == {"bspline": 48, "plane": 2}, face_kinds(e)
    assert e.measure(e.bodies[0]["id"])["volume"] == pytest.approx(d.measure(d.bodies[0]["id"])["volume"], rel=1e-6)


def test_triangular_coil_has_its_cylinder():
    d = design()
    d.coil("C", 30, 6, 3, 2, section_shape="triangle_internal")
    assert not d.errors, d.errors
    kinds = face_kinds(d)
    assert kinds.get("cylinder") and kinds.get("bspline"), kinds
    t = 2 * math.sqrt(3) / 2
    assert [f["r"] for f in d.faces().type("cylinder")][0] == pytest.approx(15 + t / 2)


def test_circular_coil_is_as_it_was_and_refusals():
    d = design()
    d.coil("Spring", 30, 6, 4, 2)
    assert not d.errors
    assert d.bodies[0]["volume"] == pytest.approx(4 * math.hypot(math.pi * 30, 6) * math.pi, rel=0.02)
    d.coil("Thick", 30, 6, 4, 2, section_shape="hexagon")
    assert "section_shape" in str(d.errors)
    e = design()
    e.coil("Steep", 10, 4, 4, 1, section_shape="square", taper="40 deg")
    assert "taper" in str(e.errors)


def test_tapered_coil_narrows_as_it_rises():
    d = design()
    d.coil("T", 30, 6, 3, 2, section_shape="square", taper="10 deg")
    assert not d.errors, d.errors
    r, pts = radii(d, d.bodies[0])
    top = pts[:, 2] > pts[:, 2].max() - 0.5
    bottom = pts[:, 2] < pts[:, 2].min() + 0.5
    assert r[top].max() < r[bottom].max() - 2.5   # 18 mm up, 10 degrees in: 3.2 mm narrower


# ---- The Helix curve


def unwrap(points):
    p = np.asarray(points)
    return p, np.unwrap(np.arctan2(p[:, 1], p[:, 0]))


def test_helix_points_lie_on_the_true_helix():
    d = design()
    h = d.helix("H", diameter=20, pitch=5, revolutions=5.4)
    assert not d.errors, d.errors
    (hx,) = d.helices
    p, th = unwrap(hx["points"])
    assert len(p) > 100 and hx["edges"] == 11
    assert np.abs(np.hypot(p[:, 0], p[:, 1]) - 10).max() < 1e-6
    assert np.abs(p[:, 2] - 5 * th / (2 * math.pi)).max() < 1e-6
    assert th[-1] == pytest.approx(5.4 * 2 * math.pi, abs=1e-9) and th[0] == pytest.approx(0, abs=1e-12)
    assert hx["length"] == pytest.approx(5.4 * math.hypot(math.pi * 20, 5), rel=1e-7)
    assert h.curve == {"sketch": hx["id"], "curve": "helix"}


def test_left_handed_tapered_and_on_an_axis():
    d = design()
    d.helix("L", diameter=10, height=12, pitch=3, left_handed=True)
    d.helix("T", diameter=20, pitch=4, revolutions=3, taper="10 deg", center=(50, 0))
    d.helix("A", axis="X", diameter=8, pitch=2, revolutions=2, start_angle="90 deg")
    assert not d.errors, d.errors
    hs = {h["name"]: h for h in d.helices}
    p, th = unwrap(hs["L"]["points"])
    assert th[-1] == pytest.approx(-4 * 2 * math.pi, abs=1e-9)   # (left-handed: clockwise seen from above)
    assert np.abs(p[:, 2] - 3 * (-th) / (2 * math.pi)).max() < 1e-6
    p = np.asarray(hs["T"]["points"]) - [50, 0, 0]
    r = np.hypot(p[:, 0], p[:, 1])
    assert np.abs(r - (10 - p[:, 2] * math.tan(math.radians(10)))).max() < 1e-6
    p = np.asarray(hs["A"]["points"])   # about X: y, z go round, x rises
    assert np.abs(np.hypot(p[:, 1], p[:, 2]) - 4).max() < 1e-6
    assert p[0] == pytest.approx([0, 0, 4], abs=1e-9) or p[0] == pytest.approx([0, 0, -4], abs=1e-9)
    assert p[-1][0] == pytest.approx(4, abs=1e-9)
    d.edit("L", diameter=14)
    assert np.abs(np.hypot(*np.asarray({h["name"]: h for h in d.helices}["L"]["points"])[:, :2].T) - 7).max() < 1e-6


def test_helix_follows_parameters_and_refuses_what_cant_be():
    d = design()
    d.param("dia", "12 mm")
    d.helix("H", diameter="dia", pitch=2, height=10)
    d.set(dia="16 mm")
    p = np.asarray(d.helices[0]["points"])
    assert np.abs(np.hypot(p[:, 0], p[:, 1]) - 8).max() < 1e-6
    d.helix("Bad", diameter=10, pitch=2)
    assert "revolutions" in str(d.errors)


# ---- Sweeps


def sector_profile(d, name="prof", plane="XY"):
    s = d.sketch(name, plane)
    sector(s, 2.0, 3.6, 15)
    return s


def test_sweep_along_a_helix_keeps_every_point_its_distance_from_the_axis():
    d = design()
    s = sector_profile(d)
    h = d.helix("H", diameter=5.6, pitch=3, revolutions=5.4)
    d.sweep("S", s, h)
    assert not d.errors, d.errors
    r, pts = radii(d, d.bodies[0])
    assert abs(r.min() - 2.0) < 1e-4 and abs(r.max() - 3.6) < 1e-4, (r.min(), r.max())
    assert pts[:, 2].max() == pytest.approx(5.4 * 3, abs=1e-4)
    # A screw motion of a flat region square to the axis: its volume is the area times the rise.
    area = math.radians(30) / 2 * (3.6 ** 2 - 2.0 ** 2)
    assert d.bodies[0]["volume"] == pytest.approx(area * 5.4 * 3, rel=1e-4)


def test_sweep_along_a_helix_of_a_section_through_the_axis():
    d = design()
    s = d.sketch("thread", "XZ")
    s.rect((2.0, -0.5), (3.6, 0.5))
    d.sweep("S", s, d.helix("H", diameter=5.6, pitch=3, revolutions=4))   # (the name works as the path too)
    assert not d.errors, d.errors
    r, _ = radii(d, d.bodies[0])
    assert abs(r.min() - 2.0) < 1e-4 and abs(r.max() - 3.6) < 1e-4, (r.min(), r.max())
    assert d.bodies[0]["volume"] == pytest.approx(1.6 * 1.0 * 2 * math.pi * 2.8 * 4, rel=1e-4)


def test_twist_along_a_straight_path_is_exact():
    """The reported case: a sector r 2.0-3.6 swept up the axis with 5.4 turns of twist (it wandered from r 1.78 to 4.11)."""
    d = design()
    s = sector_profile(d)
    p = d.sketch("path", "XZ")
    line = p.line((0, 0), (0, 16.2))
    d.sweep("S", s, p.ref(line), twist="1944 deg")
    assert not d.errors, d.errors
    r, pts = radii(d, d.bodies[0])
    assert abs(r.min() - 2.0) < 1e-4 and abs(r.max() - 3.6) < 1e-4, (r.min(), r.max())
    assert abs(abs(pts[:, 2]).max() - 16.2) < 1e-4
    area = math.radians(30) / 2 * (3.6 ** 2 - 2.0 ** 2)
    assert d.bodies[0]["volume"] == pytest.approx(area * 16.2, rel=1e-4)
    # The other way round (a negative twist) mirrors it: the same volume and bounds.
    e = design()
    s2 = sector_profile(e)
    p2 = e.sketch("path", "XZ")
    e.sweep("S", s2, p2.ref(p2.line((0, 0), (0, 16.2))), twist="-1944 deg")
    assert e.bodies[0]["volume"] == pytest.approx(area * 16.2, rel=1e-4)


def test_twist_along_a_curve_still_builds_close():
    d = design()
    s = d.sketch("prof", "XY")
    s.rect_center((0, 0), 4, 2)
    p = d.sketch("path", "XZ")
    a = p.line((0, 0), (0, 20))
    b = p.tangent_arc(a, (10, 30))
    d.sweep("S", s, [p.ref(a), p.ref(b)], twist="180 deg")
    assert not d.errors, d.errors
    # (Volume: the rectangle's area times the path's length, as a sweep's is, while the bend is gentle.)
    length = 20 + 10 * math.pi / 2
    assert d.bodies[0]["volume"] == pytest.approx(8 * length, rel=2e-3)


# ---- A groove round a drum, by each


def drum(d):
    d.cylinder("Drum", 7.2, 20)
    return d.bodies[0]["volume"]


def test_groove_by_a_coil():
    d = design()
    v0 = drum(d)
    d.plane("P", base="XY", offset=2)
    d.coil("G", 7.2, 3, 5.4, 1.2, section_shape="square", section_position="inside", plane="P", op="cut")
    assert not d.errors, d.errors
    removed = 1.2 * 1.2 * 2 * math.pi * (3.6 - 0.6) * 5.4
    assert v0 - d.bodies[0]["volume"] == pytest.approx(removed, rel=1e-4)
    t = design()
    t0 = drum(t)
    t.plane("P", base="XY", offset=2)
    t.coil("G", 7.2, 3, 5.4, 1.2, section_shape="triangle_internal", section_position="inside", plane="P", op="cut")
    assert not t.errors, t.errors
    h = 1.2 * math.sqrt(3) / 2
    assert t0 - t.bodies[0]["volume"] == pytest.approx(1.2 * h / 2 * 2 * math.pi * (3.6 - h / 3) * 5.4, rel=1e-4)


def test_groove_by_a_sweep_along_a_helix():
    d = design()
    v0 = drum(d)
    s = d.sketch("groove", "XZ")
    s.rect((3.0, 1.5), (4.1, 2.5))   # (out past the drum: only what's inside is cut)
    d.sweep("G", s, d.helix("H", diameter=7, pitch=3, revolutions=5.4, plane=d.plane("P", base="XY", offset=2)), op="cut")
    assert not d.errors, d.errors
    assert v0 - d.bodies[0]["volume"] == pytest.approx(0.6 * 1.0 * 2 * math.pi * 3.3 * 5.4, rel=1e-4)


def test_groove_by_a_twisted_sweep():
    d = design()
    v0 = drum(d)
    d.plane("P", base="XY", offset=2)
    s = d.sketch("groove", "P")
    sector(s, 3.0, 4.0, 20)   # (out past the drum)
    p = d.sketch("path", "XZ")
    line = p.line((0, 2), (0, 18.2))
    d.sweep("G", s, p.ref(line), twist="1944 deg", op="cut")
    assert not d.errors, d.errors
    area = math.radians(40) / 2 * (3.6 ** 2 - 3.0 ** 2)
    assert v0 - d.bodies[0]["volume"] == pytest.approx(area * 16.2, rel=1e-4)

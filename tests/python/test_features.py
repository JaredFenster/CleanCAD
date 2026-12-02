"""Phase 4 solid features through the Python API, headless: holes, threads, revolve, sweep,
loft, construction geometry, sketches on faces."""

import math

import pytest

import cleancad as cc


def plate(w="40 mm", h="24 mm", t="6 mm"):
    d = cc.Design("plate", show=False)
    d.param("w", w)
    d.param("h", h)
    d.param("t", t)
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), "w", "h")
    d.extrude("plate", s, "t")
    return d


def top_sketch(d, name="top"):
    """A sketch on the plate's top face (it follows the face)."""
    return d.sketch(name, d.faces().normal("+Z").max("Z").first)


def test_simple_hole_through_all_from_sketch_points():
    d = plate()
    s = top_sketch(d)
    s.point((10, 0))
    s.point((-10, 0))
    d.hole("H", s, diameter="5 mm", extent="all")
    assert d.errors == {}
    assert d.volume() == pytest.approx(40 * 24 * 6 - 2 * math.pi * 2.5 ** 2 * 6)
    # The sketch is on the top face: a thicker plate keeps the holes through.
    d.set(t="10 mm")
    assert d.errors == {}
    assert d.volume() == pytest.approx(40 * 24 * 10 - 2 * math.pi * 2.5 ** 2 * 10)


def test_blind_hole_with_drill_tip_and_counterbore():
    d = plate()
    s = top_sketch(d)
    d.hole("H", s, points=["O"], diameter="6 mm", depth="4 mm", tip="flat", type="counterbore",
           cbore_diameter="10 mm", cbore_depth="2 mm")
    assert d.errors == {}
    removed = math.pi * 5 ** 2 * 2 + math.pi * 3 ** 2 * 2
    assert d.volume() == pytest.approx(40 * 24 * 6 - removed)
    names = {n for f in d.faces() for n in f["names"]}
    hid = d._feature("H")["id"]
    for part in ("wall", "cbore", "cbore_floor", "floor"):
        assert any(n.startswith("%s:%s." % (hid, part)) for n in names), part
    d.edit("H", tip="angle")
    tip = math.pi * 3 ** 2 * (3 / math.tan(math.radians(59))) / 3
    assert d.volume() == pytest.approx(40 * 24 * 6 - removed - tip)


def test_countersink_and_tapped_holes():
    d = plate()
    s = top_sketch(d)
    s.point((10, 0))
    d.hole("CS", s, size="M5", tap="clearance", type="countersink", extent="all",
           csink_diameter="10 mm", csink_angle="90 deg")
    assert d.errors == {}
    s2 = top_sketch(d, "taps")
    s2.point((-10, 0))
    d.hole("T", s2, size="M6", tap="tapped", depth="5 mm", tip="flat")
    assert d.errors == {}
    th = d.info()["threads"]
    assert len(th) == 1 and th[0]["designation"] == "M6x1" and th[0]["internal"]
    walls = d.faces().type("cylinder").radius(2.5)   # the M6 tap drill: 5 mm
    assert len(walls) == 1
    clear = d.faces().type("cylinder").radius(2.75)   # M5 normal clearance: 5.5 mm
    assert len(clear) == 1


def test_modeled_thread_on_a_rod():
    d = cc.Design("rod", show=False)
    s = d.sketch("c", "XY")
    s.circle((0, 0), d="8 mm")
    d.extrude("rod", s, "20 mm")
    v0 = d.volume()
    d.thread("T", d.faces().type("cylinder"), modeled=True, length="12 mm")
    assert d.errors == {}
    assert v0 * 0.8 < d.volume() < v0 * 0.98
    d2 = cc.Design("rod2", show=False)
    s = d2.sketch("c", "XY")
    s.circle((0, 0), d="8 mm")
    d2.extrude("rod", s, "20 mm")
    d2.thread("T", d2.faces().type("cylinder"))
    assert d2.info()["threads"][0]["designation"] == "M8x1.25"


def test_revolve_full_and_partial():
    d = cc.Design("ring", show=False)
    s = d.sketch("prof", "XZ")
    s.rect((10, 0), (20, 5))
    d.revolve("R", s, "Z")
    assert d.errors == {}
    assert d.volume() == pytest.approx(math.pi * (20 ** 2 - 10 ** 2) * 5)
    d.edit("R", extent="angle", angle="90 deg")
    assert d.volume() == pytest.approx(math.pi * (20 ** 2 - 10 ** 2) * 5 / 4)
    d.edit("R", direction="symmetric", angle="180 deg")
    assert d.volume() == pytest.approx(math.pi * (20 ** 2 - 10 ** 2) * 5 / 2)
    names = {n for f in d.faces() for n in f["names"]}
    rid = d._feature("R")["id"]
    assert rid + ":start" in names and rid + ":end" in names


def test_revolve_about_a_sketch_line():
    d = cc.Design("cone", show=False)
    s = d.sketch("prof", "XZ")
    axis = s.line((0, 0), (0, 10), construction=True)
    s.polyline((0, 0), (5, 0), (0, 10), closed=True)
    d.revolve("R", s, s.ref(axis))
    assert d.errors == {}
    assert d.volume() == pytest.approx(math.pi * 25 * 10 / 3, rel=1e-6)


def test_sweep_along_line_and_arc():
    d = cc.Design("pipe", show=False)
    path = d.sketch("path", "XZ")
    l1 = path.line((0, 0), (0, 30))
    prof = d.sketch("prof", "XY")
    prof.circle((0, 0), r="2 mm")
    d.sweep("S", prof, path.ref(l1))
    assert d.errors == {}
    assert d.volume() == pytest.approx(math.pi * 4 * 30, rel=1e-6)
    # A bend: a quarter arc of radius 20 after the line.
    a = path.arc((20, 30), (20, 50), l1.p1)   # counter-clockwise: the quarter from the top to the line
    d.edit("S", path=[path.ref(l1), path.ref(a)])
    assert d.errors == {}
    assert d.volume() == pytest.approx(math.pi * 4 * (30 + math.pi * 20 / 2), rel=1e-4)


def test_sweep_with_twist_keeps_volume():
    d = cc.Design("twist", show=False)
    path = d.sketch("path", "XZ")
    l1 = path.line((0, 0), (0, 40))
    prof = d.sketch("prof", "XY")
    prof.rect_center((0, 0), "6 mm", "3 mm")
    d.sweep("S", prof, path.ref(l1), twist="90 deg")
    assert d.errors == {}
    assert d.volume() == pytest.approx(6 * 3 * 40, rel=2e-2)


def test_loft_square_to_square_and_to_point():
    d = cc.Design("loft", show=False)
    a = d.sketch("a", "XY")
    a.rect_center((0, 0), "10 mm", "10 mm")
    d.plane("P10", "XY", offset="10 mm")
    b = d.sketch("b", "P10")
    b.rect_center((0, 0), "10 mm", "10 mm")
    d.loft("L", [a, b])
    assert d.errors == {}
    assert d.volume() == pytest.approx(1000, rel=1e-6)
    d.point("apex", type="vertex", point=(0, 0, 10))
    d.loft("L2", [a, {"point": "apex"}], after="apex")
    d.suppress("L")
    assert d.errors == {}
    assert d.volume() == pytest.approx(1000 / 3, rel=1e-4)


def test_construction_variants():
    d = plate()
    top = d.faces().normal("+Z").max("Z").first
    bottom = d.faces().normal("-Z").first
    d.plane("mid", type="midplane", a=top, b=bottom)
    edge = d.edges().parallel("X").min("Y").max("Z").first
    d.plane("ang", type="angle", axis=edge, base="XY", angle="90 deg")
    d.plane("three", type="three_points", points=[(0, 0, 0), (1, 0, 0), (0, 1, 1)])
    d.axis("ax", type="two_planes", a="XZ", b="YZ")
    d.point("pt", type="three_planes", planes=["XY", "XZ", "YZ"])
    d.point("c", type="edge_plane", edge="ax", plane="mid")
    assert d.errors == {}
    info = d.info()
    planes = {p["name"]: p for p in info["planes"]}
    assert planes["mid"]["origin"][2] == pytest.approx(3)
    assert abs(planes["ang"]["normal"][2]) == pytest.approx(0, abs=1e-9)   # vertical through the edge
    assert abs(planes["ang"]["normal"][1]) == pytest.approx(1)
    axes = {a["name"]: a for a in info["axes"]}
    assert abs(axes["ax"]["direction"][2]) == pytest.approx(1)
    pts = {p["name"]: p for p in info["points"]}
    assert pts["pt"]["point"] == pytest.approx([0, 0, 0], abs=1e-9)
    assert pts["c"]["point"] == pytest.approx([0, 0, 3], abs=1e-9)
    # A sketch on the midplane follows the plate's thickness.
    s = d.sketch("on_mid", "mid")
    s.circle((0, 0), r="3 mm")
    d.extrude("pin", s, "20 mm", direction="symmetric", op="cut")
    d.set(t="10 mm")
    assert d.errors == {}
    assert d.info()["points"][1]["point"][2] == pytest.approx(5)
    assert d.volume() == pytest.approx(40 * 24 * 10 - math.pi * 9 * 10)


def test_extrude_taper_and_to_object():
    d = cc.Design("t", show=False)
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), "20 mm", "20 mm")
    d.extrude("E", s, "10 mm", taper="-10 deg")
    assert d.errors == {}
    k = 10 * math.tan(math.radians(10))
    top = 20 - 2 * k
    frustum = 10 / 3 * (20 * 20 + top * top + 20 * top)
    assert d.volume() == pytest.approx(frustum, rel=1e-6)
    d.edit("E", taper=None)
    d.plane("roof", "XY", offset="15 mm", after="s")
    d.edit("E", extent="to", to="roof")
    assert d.errors == {}
    assert d.volume() == pytest.approx(20 * 20 * 15)


def test_plane_at_an_angle_on_a_sketch_line_starts_from_the_sketch():
    d = cc.Design("t", show=False)
    s = d.sketch("s", "XY")
    line = s.line((0, 0), (20, 0))
    d.plane("Flat", type="angle", axis=s.ref(line), angle="0 deg")
    d.plane("Up", type="angle", axis=s.ref(line), angle="90 deg")
    d.plane("Tilted", type="angle", axis=s.ref(line), angle="30 deg")
    assert not d.errors, d.errors
    planes = {p["name"]: p for p in d.info()["planes"]}
    assert abs(planes["Flat"]["normal"][2]) == pytest.approx(1, abs=1e-6), "at 0, the sketch's own plane"
    assert abs(planes["Up"]["normal"][2]) == pytest.approx(0, abs=1e-6)
    assert abs(planes["Tilted"]["normal"][2]) == pytest.approx(math.cos(math.radians(30)), abs=1e-6)


def test_a_pattern_flips_along_its_direction():
    d = cc.Design("t", show=False)
    s = d.sketch("c", "XY")
    s.circle((0, 0), d="4 mm")
    d.extrude("E", s, 2)
    d.rectangular_pattern("P", "X", 3, "10 mm", bodies=["Body1"], flip=True)
    assert not d.errors, d.errors
    assert sorted(round(b["bbox"][0][0]) for b in d.bodies) == [-22, -12, -2]
    d.edit("P", flip=False)
    assert sorted(round(b["bbox"][0][0]) for b in d.bodies) == [-2, 8, 18]


def test_a_circular_pattern_flips_the_way_round():
    d = cc.Design("t", show=False)
    s = d.sketch("c", "XY")
    s.circle((20, 0), d="4 mm")
    d.extrude("E", s, 2)
    d.circular_pattern("P", "Z", 2, "90 deg", bodies=["Body1"], flip=True)
    assert not d.errors, d.errors
    assert any(b["bbox"][1][1] < -15 for b in d.bodies), [b["bbox"] for b in d.bodies]

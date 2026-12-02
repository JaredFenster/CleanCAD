"""The Surface tab: open bodies, from curves and faces, trimmed, extended, stitched into solids."""
import math

import cleancad as cc
import pytest


def sketch_line():
    d = cc.Design("s", show=False)
    s = d.sketch("sk", "XY")
    l = s.line((0, 0), (40, 0))
    return d, s, l


def surface_of(d, name="Body1"):
    b = d.body(name)
    return b


def test_extrude_a_line_is_a_surface():
    d, s, l = sketch_line()
    d.surface_extrude("E", [s.ref(l)], 20)
    assert not d.errors, d.errors
    b = surface_of(d)
    assert b["kind"] == "surface"
    assert b["solids"] == 0 and b["faces"] == 1
    assert b["volume"] == 0
    assert b["area"] == pytest.approx(800)
    assert b["bbox"][1][2] == pytest.approx(20, abs=1e-3)


def test_extrude_directions():
    d, s, l = sketch_line()
    d.surface_extrude("E", [s.ref(l)], 20, direction="symmetric")
    assert d.bodies[0]["bbox"][0][2] == pytest.approx(-10, abs=1e-3)
    d.edit("E", direction="two", distance2="5 mm")
    assert d.bodies[0]["bbox"][0][2] == pytest.approx(-5, abs=1e-3)
    assert d.bodies[0]["bbox"][1][2] == pytest.approx(20, abs=1e-3)
    d.edit("E", direction="one", flip=True)
    assert d.bodies[0]["bbox"][0][2] == pytest.approx(-20, abs=1e-3)
    d.edit("E", distance="0 mm")
    assert "E" in d.errors


def test_extrude_follows_the_sketch():
    d, s, l = sketch_line()
    d.param("w", "40 mm")
    s.length(l, "w")
    d.surface_extrude("E", [s.ref(l)], 20)
    d.set(w="60 mm")
    assert d.bodies[0]["area"] == pytest.approx(1200)


def test_extrude_a_closed_chain_stays_a_surface():
    d = cc.Design("s", show=False)
    s = d.sketch("sk", "XY")
    c = s.circle((0, 0), d="20 mm")
    d.surface_extrude("E", [s.ref(c)], 10)
    assert not d.errors, d.errors
    b = d.bodies[0]
    assert b["solids"] == 0
    assert b["area"] == pytest.approx(math.pi * 20 * 10)


def test_extrude_along_a_direction_for_edges():
    d = cc.Design("s", show=False)
    d.box("B", 10, 10, 10)
    e = d.edges("Body1").parallel("X").max("Z").first
    d.surface_extrude("E", [e], 5, along="Z")
    assert not d.errors, d.errors
    assert d.bodies[1]["area"] == pytest.approx(50)


def test_revolve_a_line():
    d = cc.Design("s", show=False)
    s = d.sketch("sk", "XZ")
    l = s.line((10, 0), (10, 30))
    d.surface_revolve("R", [s.ref(l)], "Z")
    assert not d.errors, d.errors
    b = d.bodies[0]
    assert b["kind"] == "surface"
    assert b["area"] == pytest.approx(2 * math.pi * 10 * 30, rel=1e-3)
    d.edit("R", angle="90 deg")
    assert d.bodies[0]["area"] == pytest.approx(math.pi / 2 * 10 * 30, rel=1e-3)


def test_sweep_a_line_along_a_path():
    d = cc.Design("s", show=False)
    p = d.sketch("path", "XY")
    path = p.line((0, 0), (0, 50))
    q = d.sketch("prof", "XZ")
    l = q.line((-5, 0), (5, 0))
    d.surface_sweep("S", [q.ref(l)], [p.ref(path)])
    assert not d.errors, d.errors
    assert d.bodies[0]["area"] == pytest.approx(500)
    assert d.bodies[0]["kind"] == "surface"


def test_loft_two_circles():
    d = cc.Design("s", show=False)
    a = d.sketch("a", "XY")
    ca = a.circle((0, 0), d="20 mm")
    d.plane("up", base="XY", offset=30)
    b = d.sketch("b", "up")
    cb = b.circle((0, 0), d="20 mm")
    d.surface_loft("L", [[a.ref(ca)], [b.ref(cb)]])
    assert not d.errors, d.errors
    assert d.bodies[0]["area"] == pytest.approx(math.pi * 20 * 30, rel=0.01)
    assert d.bodies[0]["solids"] == 0
    assert d.bodies[0]["kind"] == "surface"


def test_patch_flat():
    d = cc.Design("s", show=False)
    s = d.sketch("sk", "XY")
    c = s.circle((0, 0), d="20 mm")
    d.patch("P", [s.ref(c)])
    assert not d.errors, d.errors
    assert d.bodies[0]["area"] == pytest.approx(math.pi * 100)


def test_patch_over_a_non_flat_loop():
    # Six edges round a cube, a loop that doesn't lie in any plane.
    d = cc.Design("s", show=False)
    d.box("B", 10, 10, 10)
    es = d.edges("Body1")
    loop = [es.near(p, 1).first for p in [(0, -5, 0), (5, 0, 0), (5, 5, 5), (0, 5, 10), (-5, 0, 10), (-5, -5, 5)]]
    d.patch("P", loop)
    assert not d.errors, d.errors
    s = d.bodies[1]
    assert s["kind"] == "surface"
    # It spans the loop and is curved: more than any one flat face of the cube.
    assert s["area"] > 100


def test_patch_refuses_an_open_chain():
    d, s, l = sketch_line()
    d.patch("P", [s.ref(l)])
    assert "P" in d.errors and "closed" in str(d.errors["P"])


def test_offset_faces():
    d = cc.Design("s", show=False)
    d.box("B", 10, 20, 5)
    top = d.faces("Body1").normal("+Z").first
    d.surface_offset("O", [top], 3)
    assert not d.errors, d.errors
    s = d.bodies[1]
    assert s["kind"] == "surface"
    assert s["bbox"][0][2] == pytest.approx(8, abs=1e-3)
    assert s["area"] == pytest.approx(200)
    assert d.bodies[0]["kind"] == "solid"


def test_trim_with_a_plane_keeps_the_larger():
    d, s, l = sketch_line()
    d.surface_extrude("E", [s.ref(l)], 20)
    d.plane("cut", base="YZ", offset=30)
    d.surface_trim("T", ["Body1"], tool="cut")
    assert not d.errors, d.errors
    assert d.bodies[0]["area"] == pytest.approx(600)
    d.edit("T", keep="smaller")
    assert d.bodies[0]["area"] == pytest.approx(200)


def test_trim_removes_the_piece_picked():
    d, s, l = sketch_line()
    d.surface_extrude("E", [s.ref(l)], 20)
    d.plane("cut", base="YZ", offset=30)
    d.surface_trim("T", ["Body1"], tool="cut", remove=[(5, 0, 10)])
    assert d.bodies[0]["area"] == pytest.approx(200)
    assert d.bodies[0]["bbox"][0][0] == pytest.approx(30, abs=1e-3)


def test_trim_with_a_surface_and_with_curves():
    d, s, l = sketch_line()
    d.surface_extrude("E", [s.ref(l)], 20)
    q = d.sketch("cutter", "XZ")
    arc = q.line((20, -5), (20, 30))
    d.surface_trim("T", ["Body1"], curves=[q.ref(arc)])
    assert not d.errors, d.errors
    assert d.bodies[0]["area"] == pytest.approx(400)


def test_trim_that_misses_warns():
    d, s, l = sketch_line()
    d.surface_extrude("E", [s.ref(l)], 20)
    d.plane("cut", base="YZ", offset=100)
    d.surface_trim("T", ["Body1"], tool="cut")
    assert "T" in d.errors and "divide" in str(d.errors["T"])
    assert d.bodies[0]["area"] == pytest.approx(800)


def holed_surface():
    d = cc.Design("s", show=False)
    s = d.sketch("sk", "XY")
    s.rect((-20, -20), (20, 20))
    s.circle((0, 0), d="10 mm")
    d.extrude("E", s, 1)
    top = d.faces("Body1").normal("+Z").max("Z").first
    d.surface_offset("O", [top], 5)
    assert not d.errors, d.errors
    return d


def test_untrim_fills_holes():
    d = holed_surface()
    a = d.bodies[1]["area"]
    f = d.faces(d.bodies[1]["name"]).first
    d.untrim("U", [f])
    assert not d.errors, d.errors
    assert d.bodies[1]["area"] == pytest.approx(a + math.pi * 25, rel=1e-3)


def test_untrim_all_grows_the_face():
    d = holed_surface()
    f = d.faces(d.bodies[1]["name"]).first
    d.untrim("U", [f], mode="all")
    assert not d.errors, d.errors
    assert d.bodies[1]["area"] > 1600 * 1.5


def test_extend_a_free_edge():
    d, s, l = sketch_line()
    d.surface_extrude("E", [s.ref(l)], 20)
    e = d.edges("Body1").parallel("X").max("Z").first
    d.surface_extend("X", [e], 5)
    assert not d.errors, d.errors
    assert d.bodies[0]["bbox"][1][2] == pytest.approx(25, abs=1e-3)
    assert d.bodies[0]["area"] == pytest.approx(1000)


def test_extend_refuses_a_shared_edge():
    d = cc.Design("s", show=False)
    d.box("B", 10, 10, 10)
    e = d.edges("Body1").first
    d.surface_extend("X", [e], 5)
    assert "X" in d.errors and "free edge" in str(d.errors["X"])


def box_of_patches():
    d = cc.Design("s", show=False)
    s = d.sketch("sk", "XY")
    pts = [(0, 0), (10, 0), (10, 10), (0, 10)]
    lines = [s.line(pts[i], pts[(i + 1) % 4]) for i in range(4)]
    for i, l in enumerate(lines):
        d.surface_extrude(f"W{i}", [s.ref(l)], 10)
    bottom = d.sketch("b", "XY")
    bottom.rect((0, 0), (10, 10))
    q = bottom.curves
    d.plane("up", base="XY", offset=10)
    top = d.sketch("t", "up")
    top.rect((0, 0), (10, 10))
    return d, bottom, top


def test_stitch_open_stays_a_surface():
    d, _, _ = box_of_patches()
    names = [b["name"] for b in d.bodies]
    d.stitch("St", names)
    assert "St" in d.errors and "open" in str(d.errors["St"])
    assert len(d.bodies) == 1
    assert d.bodies[0]["faces"] == 4
    assert d.bodies[0]["kind"] == "surface"


def test_stitch_closed_is_a_solid():
    d, bottom, top = box_of_patches()
    d.patch("Pb", [bottom.ref(c["id"]) for c in bottom.curves if not c.get("builtin")][:4])
    d.patch("Pt", [top.ref(c["id"]) for c in top.curves if not c.get("builtin")][:4])
    assert not d.errors, d.errors
    d.stitch("St", [b["name"] for b in d.bodies])
    assert not d.errors, d.errors
    assert len(d.bodies) == 1
    b = d.bodies[0]
    assert b["kind"] == "solid"
    assert b["volume"] == pytest.approx(1000)


def test_unstitch():
    d = cc.Design("s", show=False)
    d.box("B", 10, 10, 10)
    d.unstitch("U", ["Body1"])
    assert not d.errors, d.errors
    assert len(d.bodies) == 6
    assert all(b["kind"] == "surface" and b["area"] == pytest.approx(100) for b in d.bodies)


def test_thicken_makes_a_solid():
    d, s, l = sketch_line()
    d.surface_extrude("E", [s.ref(l)], 20)
    d.thicken("T", d.faces("Body1"), "2 mm")
    assert not d.errors, d.errors
    solid = [b for b in d.bodies if b["kind"] == "solid"]
    assert solid and solid[0]["volume"] == pytest.approx(1600)


def test_solid_features_leave_surfaces_alone():
    d, s, l = sketch_line()
    d.surface_extrude("E", [s.ref(l)], 20)
    d.box("B", 10, 10, 10, center=(50, 50))
    # A cut asked of everything: the surface isn't touched.
    q = d.sketch("c", "XY")
    q.circle((50, 50), d="4 mm")
    d.extrude("H", q, 10, op="cut")
    assert not d.errors, d.errors
    assert d.bodies[0]["area"] == pytest.approx(800)
    # Named, it says why.
    r = d.sketch("c2", "XY")
    r.circle((20, 0), d="4 mm")
    d.extrude("H2", r, 10, op="cut", bodies=["Body1"])
    assert "H2" in d.errors and "surface" in str(d.errors["H2"]).lower()


def test_mirror_and_move_a_surface():
    d, s, l = sketch_line()
    d.surface_extrude("E", [s.ref(l)], 20)
    d.mirror("M", "YZ", bodies=["Body1"])
    assert not d.errors, d.errors
    assert len(d.bodies) == 2
    assert d.bodies[1]["bbox"][0][0] == pytest.approx(-40, abs=1e-3)
    d.move_body("Mv", ["Body1"], z=10)
    assert d.bodies[0]["bbox"][0][2] == pytest.approx(10, abs=1e-3)


def test_surface_saves_and_exports(tmp_path):
    d, s, l = sketch_line()
    d.surface_extrude("E", [s.ref(l)], 20)
    f = tmp_path / "s.ccd"
    d.save(f)
    assert cc.open(f).bodies[0]["kind"] == "surface"
    p = tmp_path / "s.step"
    d.export(str(p))
    e = cc.Design("e", show=False)
    e.import_file(str(p))
    assert e.bodies[0]["area"] == pytest.approx(800)
    assert e.bodies[0]["kind"] == "surface"


def test_undo_and_preview():
    d, s, l = sketch_line()
    before = len(d.bodies)
    r = d.surface_extrude("E", [s.ref(l)], 20, preview=True)
    assert len(d.bodies) == before
    d.surface_extrude("E", [s.ref(l)], 20)
    assert len(d.bodies) == 1
    d.undo()
    assert len(d.bodies) == 0

"""Phase 4 body and face features: shell, combine, mirror, patterns, move, scale, split,
thicken, boundary fill, offset / move / delete / replace face, draft, split face, rib, web."""

import math

import pytest

import cleancad as cc


def box(d, name="box", w=20, h=20, t=20, at=(0, 0), plane="XY"):
    s = d.sketch(name + "_sk", plane)
    s.rect_center(at, "%g mm" % w, "%g mm" % h)
    d.extrude(name, s, "%g mm" % t)
    return d.bodies[-1]["id"]


def design(name="t"):
    return cc.Design(name, show=False)


def test_shell_open_and_hollow():
    d = design()
    box(d)
    d.shell("S", d.faces().normal("+Z"), "2 mm")
    assert d.errors == {}
    assert d.volume() == pytest.approx(8000 - 16 * 16 * 18, rel=1e-6)
    d.edit("S", thickness="3 mm")
    assert d.volume() == pytest.approx(8000 - 14 * 14 * 17, rel=1e-6)
    e = design()
    b = box(e)
    e.shell("S", bodies=[b], thickness="2 mm")
    assert e.errors == {}
    assert e.volume() == pytest.approx(8000 - 16 ** 3, rel=1e-6)


def test_pattern_along_an_edge_that_runs_backwards():
    # The plate's front top edge runs -X: the hole's copies went off the plate ("cut doesn't
    # touch any body"). They go the way along the edge where they land on it; Flip still flips.
    d = design()
    s = d.sketch("base", "XY")
    s.rect((0, 0), (80, 50))
    d.extrude("Plate", s, 10)
    d.hole("H", face=d.faces().normal("+Z").max("Z").first, at=[(15, 15, 10)], diameter="6 mm", extent="all")
    front = d.edges().parallel("X").min("Y").max("Z").first
    d.rectangular_pattern("P", front, 3, "20 mm", features=["H"])
    assert d.errors == {}
    assert d.volume() == pytest.approx(80 * 50 * 10 - 3 * math.pi * 9 * 10)


def test_shell_swallows_a_small_chamfer():
    # A 1 mm chamfer on a hole's rim, shelled 2 mm from the bottom: the chamfer's offset vanishes
    # (OCCT's plain thick solid is invalid there). The void is the one without the chamfer.
    def plate(chamfer):
        d = design()
        s = d.sketch("base", "XY")
        s.rect((0, 0), (60, 40))
        d.extrude("E", s, 8)
        t = d.sketch("top", "XY")
        t.circle((45, 20), d="10 mm")
        d.extrude("H", t, 8, op="cut")
        if chamfer:
            d.chamfer("C", d.edges().type("circle").max("Z"), "1 mm")
        before = d.volume()
        d.shell("S", [d.faces().normal("-Z").first], "2 mm")
        assert d.errors == {}
        return before - d.volume()
    assert plate(True) == pytest.approx(plate(False), rel=1e-6)


def test_shell_after_tangent_fillet():
    # OCCT's thick solid hands the body back unchanged when the removed face is tangent to a
    # fillet: the shell is then cut from the offset body (a 2 mm wall, open at the top).
    d = design()
    box(d, w=40, h=30, t=20)
    full = d.volume()
    d.fillet("F", d.edges().parallel("X").max("Z").min("Y"), "3 mm")
    filleted = d.volume()
    d.shell("S", d.faces().normal("+Z").max("Z"), "2 mm")
    assert d.errors == {}
    void = 36 * 26 * 18 - (1 - math.pi / 4) * 36          # inside, its r1 fillet at the rim
    assert filleted < full
    assert d.volume() == pytest.approx(filleted - void, abs=80)   # (less the rim's lip)
    assert d.volume() < filleted / 2


def test_combine():
    d = design()
    a = box(d, "a")
    b = box(d, "b", at=(10, 0))
    d.combine("J", a, [b])
    assert d.errors == {}
    assert len(d.bodies) == 1
    assert d.volume() == pytest.approx(20 * 30 * 20)
    d.edit("J", op="cut")
    assert d.volume() == pytest.approx(10 * 20 * 20)
    d.edit("J", op="intersect", keep_tools=True)
    assert len(d.bodies) == 2
    assert d.volume() == pytest.approx(10 * 20 * 20 + 8000)


def test_mirror_bodies_and_features():
    d = design()
    a = box(d, "a", at=(20, 0))
    d.mirror("M", "YZ", bodies=[a])
    assert d.errors == {}
    assert len(d.bodies) == 2
    xs = sorted(round(b["bbox"][0][0]) for b in d.bodies)
    assert xs == [-30, 10]
    # A hole, mirrored as a feature: two holes.
    top = d.sketch("top", d.faces(a).normal("+Z").first)
    top.point((25, 5))
    d.hole("H", top, diameter="4 mm", extent="all")
    d.mirror("MH", "XZ", features=["H"])
    assert d.errors == {}
    assert d.body(a)["volume"] == pytest.approx(8000 - 2 * math.pi * 4 * 20)


def test_patterns():
    d = design()
    plate = box(d, "plate", 60, 40, 5)
    top = d.sketch("top", d.faces(plate).normal("+Z").first)
    top.point((-20, -10))
    d.hole("H", top, diameter="4 mm", extent="all")
    d.rectangular_pattern("P", "X", 3, "20 mm", direction2="Y", count2=2, spacing2="20 mm", features=["H"])
    assert d.errors == {}
    assert d.volume() == pytest.approx(60 * 40 * 5 - 6 * math.pi * 4 * 5)
    d.edit("P", count=2)
    assert d.volume() == pytest.approx(60 * 40 * 5 - 4 * math.pi * 4 * 5)
    # Circular pattern of a body: 6 pins.
    e = design()
    s = e.sketch("pin_sk", "XY")
    s.circle((20, 0), r="2 mm")
    e.extrude("pin", s, "5 mm")
    e.circular_pattern("C", "Z", 6, bodies=[e.bodies[0]["id"]])
    assert e.errors == {}
    assert len(e.bodies) == 6
    assert e.volume() == pytest.approx(6 * math.pi * 4 * 5)
    # Path pattern along a line: 4 copies over 30 mm.
    f = design()
    b = box(f, "b", 4, 4, 4)
    path = f.sketch("path", "XY")
    ln = path.line((0, 0), (30, 0))
    f.path_pattern("PP", path.ref(ln), 4, bodies=[b])
    assert f.errors == {}
    assert sorted(round(x["bbox"][0][0]) for x in f.bodies) == [-2, 8, 18, 28]


def test_face_pattern_uses_the_features_that_made_them():
    d = design()
    plate = box(d, "plate", 60, 40, 5)
    top = d.sketch("top", d.faces(plate).normal("+Z").first)
    top.circle((-20, 0), r="3 mm")
    d.extrude("pocket", top, "-2 mm", op="cut")
    pocket_faces = d.faces().created_by(d, "pocket")
    d.rectangular_pattern("P", "X", 3, "20 mm", faces=pocket_faces)
    assert d.errors == {}
    assert d.volume() == pytest.approx(60 * 40 * 5 - 3 * math.pi * 9 * 2, rel=1e-6)


def test_move_copy_and_scale():
    d = design()
    b = box(d)
    d.move_body("M", [b], x="10 mm", z="5 mm")
    assert d.body(b)["bbox"][0] == pytest.approx([0, -10, 5], abs=1e-5)
    d.move_body("C", [b], axis="Z", angle="90 deg", copy=True)
    assert len(d.bodies) == 2
    d.scale("S", [b], factor=2)
    assert d.body(b)["volume"] == pytest.approx(8 * 8000)
    d.scale("S2", [b], factors=(1, 1, 0.5))
    assert d.body(b)["volume"] == pytest.approx(4 * 8000, rel=1e-6)


def test_split_body_thicken_boundary_fill():
    d = design()
    b = box(d)
    d.split_body("SP", [b], "YZ")
    assert d.errors == {}
    assert len(d.bodies) == 2
    assert [x["volume"] for x in d.bodies] == pytest.approx([4000, 4000])
    names = {n for f in d.faces() for n in f["names"]}
    sid = d._feature("SP")["id"]
    assert sid + ":split.pos" in names and sid + ":split.neg" in names
    # Thicken the top face of one half.
    e = design()
    box(e)
    e.thicken("T", e.faces().normal("+Z"), "3 mm")
    assert e.errors == {}
    assert len(e.bodies) == 2
    assert e.bodies[1]["volume"] == pytest.approx(20 * 20 * 3)
    # Boundary fill: a cylinder cut by two planes.
    f = design()
    s = f.sketch("c", "XY")
    s.circle((0, 0), r="10 mm")
    f.extrude("cyl", s, "30 mm")
    f.plane("p1", "XY", offset="10 mm")
    f.plane("p2", "XY", offset="20 mm")
    f.boundary_fill("BF", [f.bodies[0]["id"], "p1", "p2"], cells=[(0, 0, 15)])
    assert f.errors == {}
    assert f.bodies[-1]["volume"] == pytest.approx(math.pi * 100 * 10, rel=1e-6)


def test_offset_move_delete_replace_face():
    d = design()
    box(d)
    d.offset_face("O", d.faces().normal("+Z"), "3 mm")
    assert d.errors == {}
    assert d.volume() == pytest.approx(20 * 20 * 23)
    d.move_face("MF", d.faces().normal("+X"), x="-5 mm")
    assert d.volume() == pytest.approx(15 * 20 * 23)
    d.plane("roof", "XY", offset="10 mm")
    d.replace_face("RF", d.faces().normal("+Z"), "roof")
    assert d.errors == {}
    assert d.volume() == pytest.approx(15 * 20 * 10)
    # Delete a fillet: the corner comes back.
    e = design()
    box(e)
    e.fillet("F", e.edges().parallel("Z").max("X").max("Y"), "4 mm")
    v = e.volume()
    e.delete_face("D", e.faces().created_by(e, "F"))
    assert e.errors == {}
    assert e.volume() == pytest.approx(8000)
    assert e.volume() > v
    # A hole grows by offsetting its wall (a round face).
    f = design()
    box(f)
    top = f.sketch("top", f.faces().normal("+Z").first)
    top.circle((0, 0), r="3 mm")
    f.extrude("hole", top, "-20 mm", op="cut")
    f.offset_face("OH", f.faces().type("cylinder"), "-1 mm")
    assert f.errors == {}
    assert f.volume() == pytest.approx(8000 - math.pi * 16 * 20, rel=1e-5)


def test_draft_and_split_face():
    d = design()
    box(d)
    sides = d.faces().normal("+X") + d.faces().normal("-X")
    d.draft("DR", sides, "XY", "5 deg")
    assert d.errors == {}
    k = 20 * math.tan(math.radians(5))
    # Both sides lean: each takes away (or adds) a triangle k x 20 x 20 / 2.
    assert abs(d.volume() - 8000) == pytest.approx(2 * k * 20 * 20 / 2, rel=1e-4)
    e = design()
    box(e)
    e.split_face("SF", e.faces().normal("+Z"), "YZ")
    assert e.errors == {}
    tops = e.faces().normal("+Z")
    assert len(tops) == 2
    sid = e._feature("SF")["id"]
    assert sorted(n for f in tops for n in f["names"] if n.startswith(sid)) == [sid + ":piece.neg", sid + ":piece.pos"]


def test_rib_and_web():
    # An L bracket: a floor and a wall; a rib in the corner on the mid plane.
    d = design()
    s = d.sketch("L", "XZ")
    s.polyline((0, 0), (40, 0), (40, 5), (5, 5), (5, 40), (0, 40), closed=True)
    d.extrude("bracket", s, "20 mm", direction="symmetric", measure="whole")
    v0 = d.volume()
    r = d.sketch("rib_sk", "XZ")
    r.line((5, 30), (30, 5))
    d.rib("R", r, "3 mm")
    assert d.errors == {}
    # The triangle between the line and the corner: legs 25, area 312.5, 3 thick.
    assert d.volume() - v0 == pytest.approx(312.5 * 3, rel=1e-6)
    # A web: a tray (floor + four walls) and a line across, from a plane at the rim, down.
    e = design()
    s = e.sketch("floor", "XY")
    s.rect_center((0, 0), "40 mm", "30 mm")
    e.extrude("tray", s, "20 mm")
    e.shell("open", e.faces().normal("+Z"), "2 mm")
    v1 = e.volume()
    e.plane("rim", "XY", offset="20 mm")
    w = e.sketch("web_sk", "rim")
    w.line((0, -5), (0, 5))
    e.web("W", w, "2 mm")
    assert e.errors == {}
    # Across the inside (26 between the walls), 2 thick, 18 down to the floor.
    assert e.volume() - v1 == pytest.approx(26 * 2 * 18, rel=1e-6)


def test_mirrored_ring_with_a_solver_crumb_fillets():
    # A ring revolved about an axis a solver left 2e-12 off vertical, mirrored about its own flat face and
    # joined: its round faces' seams came out in two pieces (OCCT's merge angle, 1e-12, was finer than
    # the crumb) and no edge on them would fillet ("the fillet gave an invalid solid").
    d = design()
    s = d.sketch("s", "XZ")
    s.polyline((2.5, 1.25), (2.8, 1.25), (2.8, 1.15), (3.7, 1.15), (3.7, 1.25), (4.0, 1.25), (4.0, 0), (2.5, -2.25e-11), closed=True)
    axis = s.line((0, 0), (1.67e-12, 2.28))
    d.revolve("R", s, s.ref(axis))
    bottom = d.faces().normal("-Z").first
    d.mirror("M", bottom, bodies=[d.bodies[0]["id"]], op="join")
    assert d.errors == {}
    corners = [e for e in d.edges(d.bodies[0]["name"]) if e["type"] == "circle" and (abs(e["r"] - 4.0) < 1e-6 or abs(e["r"] - 2.5) < 1e-6)]
    assert len(corners) == 4
    d.fillet("F", corners, "0.2 mm")
    assert d.errors == {}


def test_mirror_and_pattern_copy_fillets_and_chamfers_in_timeline_order():
    # A slot cut, then a chamfer on an edge the cut made: mirrored together, the copy is cut and chamfered too (the
    # chamfer has no tool solid of its own: what it took away is copied, after the cut it sits on).
    d = design()
    plate = box(d, "plate", 60, 40, 10)
    top = d.sketch("slot", d.faces(plate).normal("+Z").first)
    top.rect_center((0, 12), "20 mm", "6 mm")
    d.extrude("Cut", top, "-4 mm", op="cut")
    v_cut = d.volume()
    assert v_cut == pytest.approx(60 * 40 * 10 - 20 * 6 * 4)
    rim = d.edges().created_by(d, "Cut").parallel("X").max("Z").max("Y").first
    d.chamfer("Ch", [rim], "1 mm")
    v_ch = d.volume()
    assert v_ch == pytest.approx(v_cut - 20 * 0.5)
    # Picked out of order: built in the timeline's.
    d.mirror("M", "XZ", features=["Ch", "Cut"])
    assert d.errors == {}
    assert d.volume() == pytest.approx(v_ch - 20 * 6 * 4 - 20 * 0.5, rel=1e-6)
    # A fillet on a boss, patterned with it: each copy rounded.
    d2 = design("t2")
    base = box(d2, "base", 80, 20, 5)
    s = d2.sketch("boss_sk", d2.faces(base).normal("+Z").first)
    s.rect_center((-30, 0), "10 mm", "10 mm")
    d2.extrude("Boss", s, "10 mm", op="join")
    edge = d2.edges().parallel("Z").max("Z").min("X").min("Y").first
    v0 = d2.volume()
    d2.fillet("R", [edge], "2 mm")
    loss = v0 - d2.volume()
    assert loss == pytest.approx((4 - math.pi) * 10, rel=1e-3)
    d2.rectangular_pattern("P", "X", 3, "25 mm", features=["Boss", "R"])
    assert d2.errors == {}
    assert d2.volume() == pytest.approx(80 * 20 * 5 + 3 * (1000 - loss), rel=1e-6)


def test_mirror_of_a_mirror_and_a_pattern_of_one():
    # A slot in a corner, mirrored across XZ, then the slot and its mirror mirrored across YZ: one in each corner.
    d = design()
    plate = box(d, "plate", 80, 60, 10)
    top = d.sketch("slot", d.faces(plate).normal("+Z").first)
    top.rect_center((25, 18), "12 mm", "6 mm")
    d.extrude("Cut", top, "-4 mm", op="cut")
    slot = 12 * 6 * 4
    d.mirror("M1", "XZ", features=["Cut"])
    assert d.errors == {}
    assert d.volume() == pytest.approx(80 * 60 * 10 - 2 * slot)
    d.mirror("M2", "YZ", features=["Cut", "M1"])
    assert d.errors == {}
    assert d.volume() == pytest.approx(80 * 60 * 10 - 4 * slot)
    # A pattern of a mirror: the mirrored slot again, 20 mm on (clear of it).
    d.undo()
    d.rectangular_pattern("P", "X", 2, "-20 mm", features=["M1"])
    assert d.errors == {}
    assert d.volume() == pytest.approx(80 * 60 * 10 - 3 * slot)
    # A mirror of bodies made by a mirror: the copies again, as bodies of their own.
    e = design("t3")
    a = box(e, "a", 10, 10, 10, at=(20, 20))
    e.mirror("MB", "XZ", bodies=[a])
    e.mirror("MM", "YZ", features=["MB"])
    assert e.errors == {}
    assert len(e.bodies) == 3


def test_a_profile_with_others_touching_its_edge_extrudes_without_splits():
    # A rectangle with a smaller one standing on its top edge: the big one extruded alone is a plain box, six faces (its
    # top side was three, split where the other touched), the merged face keeping each name.
    d = design()
    s = d.sketch("s", "XY")
    s.polyline((0, 0), (40, 0), (40, 20), (20, 20), (10, 20), (0, 20), closed=True)   # its top: three lines, as drawn
    s.rect((10, 20), (20, 30))
    d.extrude("E", s, 5, profiles=[(5, 5)])
    assert d.errors == {}
    assert d.bodies[0]["faces"] == 6
    top = [f for f in d.topology(d.bodies[0]["name"])["faces"] if abs(f["c"][1] - 20) < 1e-6]
    assert len(top) == 1 and len(top[0]["names"]) == 3

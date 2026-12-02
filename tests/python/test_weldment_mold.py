"""Weldments, mould tools, mates, equations and global variables: what SolidWorks has that Fusion puts differently."""
import math

import pytest

import cleancad as cc


def frame(w=200, h=100):
    d = cc.Design("frame", show=False)
    d.param("w", "%g mm" % w)
    s = d.sketch("path", "XY")
    a = s.line((0, 0), (w, 0))
    b = s.line(a.p1, (w, h))
    c = s.line(b.p1, (0, h))
    e = s.line(c.p1, a.p0)
    return d, s, [a, b, c, e]


def test_a_single_member_is_its_section_times_length():
    d, s, lines = frame()
    d.structural_member("M", [s.ref(lines[0])], "square_tube", width=40, thickness=3)
    assert not d.errors, d.errors
    assert len(d.bodies) == 1
    area = 40 * 40 - 34 * 34
    assert d.bodies[0]["volume"] == pytest.approx(area * 200, rel=1e-6)
    rows = d.cut_list()
    assert rows == [{"profile": "Tube 40x40x3", "length": pytest.approx(200), "quantity": 1, "bodies": [d.bodies[0]["name"]]}]


@pytest.mark.parametrize("profile,kw,area", [
    ("rect_tube", {"width": 60, "height": 40, "thickness": 4}, 60 * 40 - 52 * 32),
    ("pipe", {"width": 40, "thickness": 3}, math.pi * (20 ** 2 - 17 ** 2)),
    ("round_bar", {"width": 20}, math.pi * 100),
    ("flat_bar", {"width": 50, "height": 8}, 400),
    ("angle", {"width": 50, "height": 40, "thickness": 5}, 50 * 5 + 35 * 5),
    ("channel", {"width": 30, "height": 60, "thickness": 4, "flange": 5}, 60 * 4 + 2 * 26 * 5),
    ("i_beam", {"width": 50, "height": 100, "thickness": 5, "flange": 8}, 2 * 50 * 8 + 84 * 5),
])
def test_every_section(profile, kw, area):
    d, s, lines = frame()
    d.structural_member("M", [s.ref(lines[0])], profile, **kw)
    assert not d.errors, d.errors
    assert d.bodies[0]["volume"] == pytest.approx(area * 200, rel=1e-4)


def test_a_frame_with_mitred_corners():
    d, s, lines = frame()
    d.structural_member("Frame", [s.ref(l) for l in lines], "square_tube", width=40, thickness=3, corner="miter")
    assert not d.errors, d.errors
    assert len(d.bodies) == 4
    # Outside the path by half a section, all round.
    lo = [min(b["bbox"][0][i] for b in d.bodies) for i in range(3)]
    hi = [max(b["bbox"][1][i] for b in d.bodies) for i in range(3)]
    assert lo == pytest.approx([-20, -20, -20], abs=1e-3)
    assert hi == pytest.approx([220, 120, 20], abs=1e-3)
    # Mitred: no overlaps, and they fill the corner.
    assert d.interference() == []
    # Each is its centre length of section: a mitre takes as much as it adds.
    area = 40 * 40 - 34 * 34
    assert sum(b["volume"] for b in d.bodies) == pytest.approx(area * 600, rel=1e-3)
    rows = {(r["profile"], round(r["length"], 3)): r["quantity"] for r in d.cut_list()}
    assert rows == {("Tube 40x40x3", 240.0): 2, ("Tube 40x40x3", 140.0): 2}, rows


def test_butt_joints_dont_overlap_and_the_first_runs_through():
    d, s, lines = frame()
    d.structural_member("Frame", [s.ref(l) for l in lines[:2]], "square_tube", width=40, thickness=3, corner="butt")
    assert not d.errors, d.errors
    assert len(d.bodies) == 2
    assert d.interference() == []
    first, second = d.bodies
    assert first["bbox"][1][0] == pytest.approx(220, abs=1e-3), "the first runs out to the far side"
    assert second["bbox"][0][1] == pytest.approx(20, abs=1e-3), "the second stops against it"


def test_no_trim():
    d, s, lines = frame()
    d.structural_member("Frame", [s.ref(l) for l in lines[:2]], "round_bar", width=20, corner="none")
    assert not d.errors, d.errors
    assert d.bodies[0]["volume"] == pytest.approx(math.pi * 100 * 200, rel=1e-3)
    assert d.bodies[1]["volume"] == pytest.approx(math.pi * 100 * 100, rel=1e-3)


def test_a_t_junction():
    d = cc.Design("t", show=False)
    s = d.sketch("path", "XY")
    a = s.line((0, 0), (100, 0))
    b = s.line(a.p1, (200, 0))
    c = s.line(a.p1, (100, 80))
    d.structural_member("T", [s.ref(a), s.ref(b), s.ref(c)], "square_tube", width=20, thickness=2)
    assert not d.errors, d.errors
    assert len(d.bodies) == 3
    assert d.interference() == []


def test_it_follows_the_sketch_and_parameters():
    d, s, lines = frame()
    d.param("t", "3 mm")
    d.structural_member("M", [s.ref(lines[0])], "square_tube", width=40, thickness="t")
    d.set(t="5 mm")
    assert d.bodies[0]["volume"] == pytest.approx((1600 - 30 * 30) * 200, rel=1e-6)
    assert d.cut_list()[0]["profile"] == "Tube 40x40x5"
    s.drag(lines[0].p1, (300, 0))
    assert d.bodies[0]["bbox"][1][0] == pytest.approx(300, abs=1e-3)


def test_rotation_turns_the_section():
    d, s, lines = frame()
    d.structural_member("M", [s.ref(lines[0])], "flat_bar", width=50, height=8)
    plain = d.bodies[0]["bbox"]
    d.edit("M", rotation="90 deg")
    turned = d.bodies[0]["bbox"]
    assert plain[1][1] - plain[0][1] == pytest.approx(50, abs=1e-3)
    assert turned[1][1] - turned[0][1] == pytest.approx(8, abs=1e-3)


def test_refusals():
    d, s, lines = frame()
    d.structural_member("A", [s.ref(lines[0])], "square_tube", width=40, thickness=30)
    assert "wall" in str(d.errors["A"])
    d.delete("A")
    d.structural_member("B", [s.ref(lines[0])], "hexagon", width=40)
    assert "profile" in str(d.errors["B"])
    d.delete("B")
    arc = s.arc3((300, 0), (320, 20), (340, 0))
    d.structural_member("C", [s.ref(arc)], "pipe", width=20, thickness=2)
    assert "straight" in str(d.errors["C"])
    d.delete("C")
    d.structural_member("E", [s.ref(lines[0])], "square_tube", width=40, thickness=3, corner="fancy")
    assert "corner" in str(d.errors["E"])


def test_a_gusset_and_an_end_cap():
    d, s, lines = frame()
    d.structural_member("Frame", [s.ref(l) for l in lines[:2]], "square_tube", width=40, thickness=3, corner="miter")
    assert not d.errors, d.errors
    bottom, right = d.bodies
    # The inside faces of the corner: the bottom member's +Y face, the right member's -X face.
    a = d.faces(bottom["name"]).normal("+Y").max("Y").first
    b = d.faces(right["name"]).normal("-X").min("X").first
    d.gusset("G", a, b, leg1=30, thickness=5)
    assert not d.errors, d.errors
    g = [x for x in d.bodies if x["name"] not in (bottom["name"], right["name"])][0]
    assert g["volume"] == pytest.approx(0.5 * 30 * 30 * 5, rel=1e-6)
    assert g["bbox"][1][0] == pytest.approx(180, abs=1e-3), "up against the right member"
    assert g["bbox"][0][1] == pytest.approx(20, abs=1e-3), "up against the bottom"
    assert g["bbox"][1][2] - g["bbox"][0][2] == pytest.approx(5, abs=1e-3)
    # The open end of the bottom member.
    open_end = [f for f in d.faces(bottom["name"]).normal("-X")][0]
    before = len(d.bodies)
    d.end_cap("Cap", open_end, thickness=4)
    assert not d.errors, d.errors
    assert len(d.bodies) == before + 1
    cap = d.bodies[-1]
    assert cap["volume"] == pytest.approx(40 * 40 * 4, rel=1e-6), "closes the hole too"
    assert cap["bbox"][0][0] == pytest.approx(-4, abs=1e-3)


def test_gusset_refusals():
    d = cc.Design("t", show=False)
    d.box("B", 40, 40, 40)
    top = d.faces().normal("+Z").first
    bottom = d.faces().normal("-Z").first
    d.gusset("G", top, bottom, leg1=10, thickness=2)
    assert "parallel" in str(d.errors["G"])


def cup():
    d = cc.Design("cup", show=False)
    d.cylinder("C", diameter=40, height=30)
    return d


def test_mold_tool_makes_two_halves_round_the_part():
    d = cc.Design("t", show=False)
    d.box("Part", 40, 30, 20)
    part = d.bodies[0]
    d.mold_tool("Mold", part["name"], margin=10)
    assert not d.errors, d.errors
    assert len(d.bodies) == 3
    halves = [b for b in d.bodies if b["id"] != part["id"]]
    block = 60 * 50 * 40
    assert sum(b["volume"] for b in halves) == pytest.approx(block - 40 * 30 * 20, rel=1e-6)
    z = sorted(b["bbox"][1][2] for b in halves)
    assert z == pytest.approx([10, 30], abs=1e-3), "split through the part's middle"
    assert d.interference(bodies=[h["id"] for h in halves]) == []


def test_mold_shrink_and_parting():
    d = cc.Design("t", show=False)
    d.box("Part", 40, 30, 20)
    part = d.bodies[0]
    d.mold_tool("Mold", part["name"], margin=10, shrink=1.1, parting="5 mm")
    assert not d.errors, d.errors
    halves = [b for b in d.bodies if b["id"] != part["id"]]
    # The void is 1.1 cubed the part's volume, for what the material gives back cooling.
    w, h, t = 44, 33, 22
    assert sum(b["volume"] for b in halves) == pytest.approx((w + 20) * (h + 20) * (t + 20) - w * h * t, rel=1e-6)
    assert min(b["bbox"][1][2] for b in halves) == pytest.approx(5, abs=1e-3)
    d.edit("Mold", parting="500 mm")
    assert "parting" in str(d.errors["Mold"])


def test_mold_along_another_pull():
    d = cc.Design("t", show=False)
    d.box("Part", 40, 30, 20)
    part = d.bodies[0]
    d.mold_tool("Mold", part["name"], margin=5, pull="X")
    assert not d.errors, d.errors
    halves = [b for b in d.bodies if b["id"] != part["id"]]
    xs = sorted(b["bbox"][1][0] for b in halves)
    assert xs == pytest.approx([0, 25], abs=1e-3)


def test_undercuts_are_found():
    d = cc.Design("t", show=False)
    d.box("Part", 40, 40, 40)
    # A side pocket: seen from neither above nor below.
    d.plane("P", base="YZ", offset=20)
    s = d.sketch("side", "P")
    s.rect_center((0, 20), 10, 10)
    d.extrude("Pocket", s, 8, op="cut", flip=True)
    assert not d.errors, d.errors
    assert d.bodies[0]["volume"] == pytest.approx(64000 - 800)
    r = d.undercuts("Body1", "Z")
    assert r["undercut"], r
    assert r["cavity"], "its top lifts off upward"
    assert r["core"], "its bottom downward"
    # From the side, the pocket pulls clean.
    r = d.undercuts("Body1", "X")
    assert not r["undercut"], r
    plain = cc.Design("p", show=False)
    plain.box("B", 10, 10, 10)
    r = plain.undercuts("Body1", "Z")
    assert not r["undercut"] and len(r["either"]) == 4 and len(r["cavity"]) == 1 and len(r["core"]) == 1, r


def two_parts():
    d = cc.Design("assy", show=False)
    a = d.component("Base")
    d.box("BaseBody", 100, 100, 10)
    d.activate()
    b = d.component("Block", transform=(0, 0, 50))
    d.box("BlockBody", 20, 20, 20)
    d.activate()
    d.ground(a)
    base, block = [x["id"] for x in d.bodies]
    top = d.faces(base, occurrence=a).normal("+Z").first
    bottom = d.faces(block, occurrence=b).normal("-Z").first
    return d, a, b, top, bottom


def block_z(d, b):
    return d.world_point(b, (0, 0, 0))[2]


def test_coincident_mate():
    d, a, b, top, bottom = two_parts()
    d.mate("Sit", "coincident", top, bottom)
    assert not d.errors, d.errors
    assert block_z(d, b) == pytest.approx(10, abs=1e-6), "the block's underside on the base's top"
    assert d.joints[0]["type"] == "planar"


def test_distance_mate():
    d, a, b, top, bottom = two_parts()
    d.mate("Gap", "distance", top, bottom, distance="7 mm")
    assert not d.errors, d.errors
    assert block_z(d, b) == pytest.approx(17, abs=1e-6)


def test_lock_and_concentric_mates():
    d = cc.Design("assy", show=False)
    a = d.component("Base")
    d.cylinder("Shaft", diameter=10, height=60)
    d.activate()
    b = d.component("Ring", transform=(40, 0, 0))
    s = d.sketch("ring", "XY")
    s.circle((0, 0), d="10 mm")
    s.circle((0, 0), d="30 mm")
    d.extrude("RingBody", s, 8, profiles=[(12, 0)])
    d.activate()
    d.ground(a)
    assert not d.errors, d.errors
    shaft = d.faces(d.bodies[0]["id"], occurrence=a).type("cylinder").first
    ring = d.edges(d.bodies[1]["id"], occurrence=b).type("circle").radius(5).first
    d.mate("Axis", "concentric", shaft, ring)
    assert not d.errors, d.errors
    p = d.world_point(b, (0, 0, 0))
    assert math.hypot(p[0], p[1]) == pytest.approx(0, abs=1e-6)
    assert d.joints[0]["type"] == "cylindrical"
    d2, a2, b2, top, bottom = two_parts()
    was = d2.world_point(b2, (0, 0, 0))
    d2.mate("Fix", "lock", a2, b2)
    assert not d2.errors, d2.errors
    assert d2.joints[0]["type"] == "rigid"
    assert d2.world_point(b2, (0, 0, 0)) == pytest.approx(was, abs=1e-6), "locked where it stands"


def axis_of(d, q, local):
    o = d.world_point(q, (0, 0, 0))
    p = d.world_point(q, local)
    v = [p[i] - o[i] for i in range(3)]
    n = math.sqrt(sum(x * x for x in v))
    return [x / n for x in v]


def tilted_parts():
    d, a, b, top, bottom = two_parts()
    d.move_occurrence(b, z=50, rx=12, ry=-7)
    return d, a, b, top, d.faces(d.bodies[1]["id"], occurrence=b).normal("-Z").first


def test_parallel_mate_from_where_it_stands():
    d, a, b, top, bottom = tilted_parts()
    was = d.world_point(b, (0, 0, 0))
    d.mate("Level", "parallel", top, bottom)
    assert not d.errors, d.errors
    assert d.joints[0]["type"] == "parallel"
    z = axis_of(d, b, (0, 0, 1))
    assert abs(z[2]) == pytest.approx(1, abs=1e-6), "its faces now parallel"
    now = d.world_point(b, (0, 0, 0))
    assert math.dist(now, was) < 8, "it moved only as far as levelling took it, not onto the base"
    # Still free to slide, every way, and to turn about the normal.
    r = d.drive("Level", {"slide3": "30 mm", "rotation": "40 deg"})
    assert r["ok"], r
    assert abs(axis_of(d, b, (0, 0, 1))[2]) == pytest.approx(1, abs=1e-6)
    assert d.joint_value("Level", "slide3") == pytest.approx(30, abs=1e-6)


def test_perpendicular_and_angle_mates():
    d, a, b, top, bottom = tilted_parts()
    d.mate("Square", "perpendicular", top, bottom)
    assert not d.errors, d.errors
    assert axis_of(d, b, (0, 0, 1))[2] == pytest.approx(0, abs=1e-6), "its underside's normal across the base's"
    d2, a2, b2, top2, bottom2 = tilted_parts()
    d2.param("lean", "30 deg")
    d2.mate("Lean", "angle", top2, bottom2, angle="lean")
    assert not d2.errors, d2.errors
    z = axis_of(d2, b2, (0, 0, 1))
    assert math.degrees(math.acos(z[2])) == pytest.approx(30, abs=1e-5), "0 deg would be facing, as a coincident mate"
    d2.set(lean="50 deg")
    z = axis_of(d2, b2, (0, 0, 1))
    assert math.degrees(math.acos(z[2])) == pytest.approx(50, abs=1e-5), "it follows the parameter"
    r = d2.drive("Lean", {"rotation": "90 deg", "rotation2": "20 deg"})
    assert r["ok"], r
    z = axis_of(d2, b2, (0, 0, 1))
    assert math.degrees(math.acos(z[2])) == pytest.approx(50, abs=1e-5), "turning keeps the angle"
    with pytest.raises(ValueError, match="angle"):
        d2.mate("X", "angle", top2, bottom2)


def test_tangent_mate():
    d = cc.Design("assy", show=False)
    a = d.component("Base")
    d.box("Plate", 100, 100, 10)
    d.activate()
    b = d.component("Roller", transform={"x": 0, "y": 0, "z": 40, "ry": 90})
    d.cylinder("Drum", diameter=16, height=60)
    d.activate()
    d.ground(a)
    top = d.faces(d.bodies[0]["id"], occurrence=a).normal("+Z").first
    drum = d.faces(d.bodies[1]["id"], occurrence=b).type("cylinder").first
    d.mate("Roll", "tangent", drum, top)   # (either way round)
    assert not d.errors, d.errors
    assert d.joints[0]["type"] == "tangent"
    axis = axis_of(d, b, (0, 0, 1))
    assert axis[2] == pytest.approx(0, abs=1e-6), "its axis lies along the plate"
    o = d.world_point(b, (0, 0, 0))
    assert o[2] == pytest.approx(10 + 8, abs=1e-6), "its side on the plate's top"
    r = d.drive("Roll", {"slide1": "15 mm", "rotation": "30 deg", "rotation2": "45 deg"})
    assert r["ok"], r
    assert d.world_point(b, (0, 0, 0))[2] == pytest.approx(18, abs=1e-6)
    assert axis_of(d, b, (0, 0, 1))[2] == pytest.approx(0, abs=1e-6)
    with pytest.raises(ValueError, match="cylinder"):
        d.mate("X", "tangent", top, top)


def test_mates_it_doesnt_have_say_what_instead():
    d, a, b, top, bottom = two_parts()
    with pytest.raises(ValueError, match="joint"):
        d.mate("X", "symmetric", top, bottom)
    with pytest.raises(ValueError, match="distance"):
        d.mate("X", "distance", top, bottom)
    with pytest.raises(ValueError, match="coincident"):
        d.mate("X", "nonsense", top, bottom)


def test_equations_and_global_variables():
    d = cc.Design("t", show=False)
    d.global_variable("span", "120 mm")
    s = d.sketch("sk", "XY")
    s.rect_center((0, 0), "span", "20 mm")
    d.extrude("E", s, 5)
    name = next(q["param"] for q in s.dimensions if q["value"] == pytest.approx(20))
    d.equation(name, "span / 3")
    assert d.params[name] == pytest.approx(40)
    assert d.bodies[0]["volume"] == pytest.approx(120 * 40 * 5)
    rows = d.equations
    assert {"name": name, "expression": "span / 3", "value": pytest.approx(40)} in rows
    assert not [r for r in rows if r["name"] == "span"], "a plain value isn't an equation"
    assert d.global_variables == {"span": pytest.approx(120)}
    with pytest.raises(cc.OpError):
        d.equation("span", "span * 2")

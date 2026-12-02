"""What building parts through Python worker turned up (2026-11-10): each a friction or bug met while modelling, fixed."""

import math
import os
import tempfile

import numpy as np
import pytest

import cleancad as cc


def test_zero_beside_an_expression_puts_the_point_on_the_axis():
    d = cc.Design("axis0", show=False)
    d.param("bc", "72 mm")
    s = d.sketch("s", "XY")
    s.point(("bc/2", 0))
    st = s.status()
    assert st["dof"] == 0 and st["fully_constrained"] and not st["redundant"]
    s2 = d.sketch("s2", "XY")
    s2.point((0, "bc/3"))
    assert s2.status()["dof"] == 0
    d.set(bc="80 mm")
    assert [v for k, v in s.points.items() if k != "O"][0] == pytest.approx((40, 0))
    # A plain number beside a plain number still holds nothing (as before).
    s3 = d.sketch("s3", "XY")
    s3.point((5, 0))
    assert s3.status()["dof"] == 2


def handle(d):
    d.param("span", "100 mm"); d.param("rise", "40 mm"); d.param("rod", "10 mm")
    path = d.sketch("path", "XZ")
    l1 = path.line(("-span/2", 0), ("-span/2", "rise"))
    a = path.tangent_arc(l1, ("span/2", "rise"))
    l2 = path.line(a.p1, ("span/2", 0))
    prof = d.sketch("rod", "XY")
    prof.circle(("-span/2", 0), d="rod")
    return path, l1, a, l2, prof


def test_tangent_arc_returns_its_ends_and_holds_its_expression_end():
    d = cc.Design("handle", show=False)
    path, l1, a, l2, prof = handle(d)
    assert str(a.p0) == str(l1.p1) and {str(a.start), str(a.end)} == {str(a.p0), str(a.p1)}
    assert path.points[str(a.p1)] == pytest.approx((50, 40))
    assert path.status()["dof"] == 0 and not path.status()["redundant"]
    # A sketch fillet's arc has its points too.
    s = d.sketch("f", "XY")
    ln = s.rect_center((0, 0), 40, 20)
    arc = s.fillet(ln[0].p0, 3)
    assert arc.center in s.points and arc.start in s.points and arc.end in s.points


def test_sweep_along_one_curve_takes_its_chain_and_follows_parameters():
    d = cc.Design("handle", show=False)
    path, l1, a, l2, prof = handle(d)
    assert [r["curve"] for r in path.chain(l2)] == [str(l1), str(a), str(l2)]
    d.sweep("Handle", prof, path.ref(l1))
    assert d.bodies[0]["volume"] == pytest.approx(math.pi * 25 * (80 + math.pi * 50), rel=1e-6)
    d.set(span="120 mm", rod="12 mm")   # the arc's end was free before: the right leg leaned
    assert d.bodies[0]["volume"] == pytest.approx(math.pi * 36 * (80 + math.pi * 60), rel=1e-6)
    d2 = cc.Design("handle2", show=False)
    path, l1, a, l2, prof = handle(d2)
    d2.sweep("Handle", prof, path)   # a whole sketch as the path
    assert d2.bodies[0]["volume"] == pytest.approx(math.pi * 25 * (80 + math.pi * 50), rel=1e-6)


@pytest.mark.parametrize("dist", ["-2 mm", "-gap", -2, "2 mm"])
def test_offset_side_by_sign_whatever_its_form(dist):
    d = cc.Design("off", show=False)
    d.param("gap", "2 mm")
    s = d.sketch("o", "XY")
    ln = s.rect_center((0, 0), 40, 20)
    s.fillet([l.p0 for l in ln], 3)
    s.offset([c["id"] for c in s.curves if not c.get("construction")], dist)
    inward = not (isinstance(dist, str) and not dist.startswith("-"))
    assert max(v[0] for v in s.points.values()) == pytest.approx(20 if inward else 22)
    if dist == "-gap":   # the dimension keeps the parameter, as a length
        d.set(gap="3 mm")
        xs = sorted({round(abs(v[0]), 6) for v in s.points.values()})
        assert 17 in xs and 20 in xs


def test_sketch_frame_on_a_face_and_world_points():
    d = cc.Design("frame", show=False)
    s = d.sketch("b", "XY")
    s.rect_center((0, 0), 40, 20)
    d.extrude("B", s, 30)
    face = d.faces().normal("+Y").max("Y").first
    f = d.sketch("on", face)
    fr = f.frame
    assert fr["normal"] == pytest.approx([0, 1, 0], abs=1e-9)
    assert np.dot(fr["x"], fr["y"]) == pytest.approx(0, abs=1e-12)
    uv = f.to_sketch((5, 10, 12))
    assert f.to_world(uv) == pytest.approx((5, 10, 12))
    f.point(uv)
    d.hole("H", f, diameter="4 mm", depth="5 mm")
    hole = d.faces().type("cylinder").radius(2).first
    assert hole.c[0] == pytest.approx(5) and hole.c[2] == pytest.approx(12)
    assert d.sketch("xz", "XZ").frame["y"] == pytest.approx([0, 0, 1], abs=1e-12)


def test_flat_pattern_stays_on_the_base_when_a_cut_splits_it():
    d = cc.Design("sheet", show=False)
    d.param("fh", "30 mm")
    d.sheet_rule("Rule", thickness="2 mm", bend_radius="2 mm", k_factor=0.44)
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), 80, 60)
    d.flange("Base", s)
    d.flange("F1", edges=[d.edges().near((0, 30, 2)).first], height="fh")
    # A slot across the base: its flat sides now in two pieces each.
    c = d.sketch("cut", "XY")
    c.rect((10, -40), (16, 26))
    d.extrude("Slot", c, extent="all", op="cut", direction="symmetric")
    d.flat_pattern("Flat")
    d.set(fh="40 mm")   # the flange (80 x 40) beats either base piece alone
    lo, hi = d.bodies[-1]["bbox"]
    assert hi[2] - lo[2] == pytest.approx(2, abs=1e-5)   # still flat on XY, not stood up on the flange


def test_a_second_base_view_goes_where_nothing_is():
    d = cc.Design("dr", show=False)
    s = d.sketch("o", "XY")
    s.rect_center((0, 0), 100, 60)
    d.extrude("Box", s, 38)
    dr = d.drawing("Sheet1", size="A3")
    v = dr.view("front")
    dr.projected(v, "right")
    dr.projected(v, "top")
    dr.view("iso")
    dr.bom()
    boxes = [x["bounds"] for x in dr.geometry()["views"]]
    assert len(boxes) == 4
    for i, a in enumerate(boxes):
        for b in boxes[i + 1:]:
            assert not (a[0] < b[2] and b[0] < a[2] and a[1] < b[3] and b[1] < a[3]), (a, b)
    iso = boxes[3]
    assert iso[2] <= 420 - 10 and iso[3] <= 297 - 10 and iso[0] >= 10 and iso[1] >= 10


def test_views_placed_for_you_stay_on_the_sheet():
    d = cc.Design("cube", show=False)
    d.box("B", 60, 60, 60)
    dr = d.drawing("S", size="A3", scale=2)   # front and top, 120 mm each, one above the other: ran off the top
    v = dr.view("front")
    dr.projected(v, "top")
    dr.projected(v, "right")
    g = dr.geometry()["views"]
    for b in (x["bounds"] for x in g):
        assert b[0] >= 10 and b[1] >= 10 and b[2] <= 410 and b[3] <= 287, b
    front, top, right = g
    assert top["at"][0] == pytest.approx(front["at"][0]) and right["at"][1] == pytest.approx(front["at"][1])   # still in line
    hinge = cc.Design("deep", show=False)
    hinge.box("B", 65, 60, 65)
    assert hinge.drawing("S", size="A3").geometry()["scale"] == 1   # 2:1 has no room for the top view


def test_remesh_keeps_off_a_flat_faces_notch():
    src = cc.Design("L", show=False)
    s = src.sketch("o", "XY")
    s.polyline((0, 0), (60, 0), (60, 8), (8, 8), (8, 40), (0, 40), closed=True)
    src.extrude("E", s, 30)
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "l.stl")
        src.export(path)
        d = cc.Design("rm", show=False)
        m = d.import_file(path)["bodies"][0]
    d.mesh_remesh("M", edge_length=1.0, iterations=5)
    v, f = cc.scan.arrays(d, m)
    mid = v[f].mean(axis=1)
    assert int(((mid[:, 0] > 8.01) & (mid[:, 1] > 8.01)).sum()) == 0   # nothing in the L's notch
    assert cc.scan.inspect(d, m)["closed"]
    s2 = d.sketch("o", "XY")
    s2.polyline((0, 0), (60, 0), (60, 8), (8, 8), (8, 40), (0, 40), closed=True)
    d.extrude("E", s2, 30)
    solid = [b for b in d.bodies if b["kind"] == "solid"][0]["id"]
    assert cc.scan.deviation(d, m, bodies=[solid])["mesh_to_body"]["max_mm"] < 0.01


def test_overconstrained_joint_says_how_far_apart():
    d = cc.Design("asm", show=False)
    a = d.component("A")
    s = d.sketch("a", "XY"); s.rect_center((0, 0), 10, 10); d.extrude("A", s, 4)
    d.activate()
    b = d.component("B")
    s = d.sketch("b", "XY"); s.rect_center((0, 0), 10, 10); d.extrude("B", s, 4)
    d.activate()
    d.ground(a, True)
    # A revolute on the ground plane, then a slider 3 mm above it: a stack of offsets that doesn't add up.
    d.joint("J1", "revolute", a=d.origin(geometry="XY"), b=b)
    d.joint("J2", "slider", a=d.origin(geometry="XY"), b=b, axis="x", offset="3 mm")
    bad = [m for name, _, status, msgs in d.timeline() if status == "error" for m in msgs]
    assert bad and "over-constrained" in bad[0] and "3 mm apart" in bad[0], bad


def test_selection_of_and_radial():
    d = cc.Design("sel", show=False)
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), 40, 20)
    s.circle((0, 0), d="6 mm")
    d.extrude("B", s, 5)
    top = d.faces().normal("+Z").max("Z").first
    outline = d.edges().of(top)
    assert len(outline) == 5 and all(abs(e.c[2] - 5) < 1e-9 for e in outline)   # 4 sides and the hole's rim
    side = d.edges().parallel("Z").first
    assert len(d.faces().of(side)) == 2
    assert len(d.edges().of(top).radial("Z", max=3.5)) == 1   # the hole's rim, not the sides
    assert len(d.edges().parallel("Z").radial("Z", min=20)) == 4


def test_activate_takes_an_occurrence_or_a_name():
    d = cc.Design("act", show=False)
    p = d.component("Base")
    d.activate()
    d.activate("Base:1")
    assert d.active_component == p.component
    d.activate()
    d.activate("Base")
    assert d.active_component == p.component
    d.activate()
    d.rename_component("Base", "Plate")
    assert [c["name"] for c in d.components if c["id"] == p.component] == ["Plate"]


def test_structural_members_trim_against_other_members():
    d = cc.Design("frame", show=False)
    d.param("TH", "500 mm")
    d.plane("TopPlane", base="XY", offset="TH")
    st = d.sketch("top", "TopPlane")
    rl = st.rect_center((0, 0), 600, 400)
    d.structural_member("Top", [st.ref(l) for l in rl], "square_tube", width=40, thickness=3)
    sf = d.sketch("legs", "XZ")
    legs = [sf.line((-300, 0), (-300, "TH")), sf.line((300, 0), (300, "TH"))]
    d.structural_member("Legs", [sf.ref(l) for l in legs], "square_tube", width=40, thickness=3, trim=["Top"])
    sb = d.sketch("brace", "XZ")
    br = sb.line((-300, 150), (300, 150))
    d.structural_member("Brace", [sb.ref(br)], "pipe", width=30, thickness=2, trim="Legs")
    assert not d.errors and d.interference() == []
    lengths = {(r["profile"], round(r["length"], 3)): r["quantity"] for r in d.cut_list()}
    assert lengths[("Tube 40x40x3", 480.0)] == 2      # up to the rail's underside, not its centreline
    assert ("Pipe 30x2", 560.0) in lengths             # between the legs' faces
    d.set(TH="600 mm")
    assert ("Tube 40x40x3", 580.0) in {(r["profile"], round(r["length"], 3)) for r in d.cut_list()}


def test_undercuts_a_through_hole_is_not_one():
    d = cc.Design("bx", show=False)
    d.box("B", 20, 10, 5)
    s = d.sketch("h", "XY")
    s.circle((0, 0), d="4 mm")
    d.extrude("H", s, extent="all", op="cut")
    d.fillet("R", d.edges().parallel("Z").radial("Z", min=5), "1 mm")   # convex rounds
    b = d.bodies[0]["id"]
    u = d.undercuts(b, "Z")
    hole = d.faces(b).type("cylinder").radius(2).first["topo"]
    assert u["undercut"] == [], u
    assert hole in u["either"]


def test_a_sketch_conflict_says_what_it_conflicts_with():
    d = cc.Design("conf", show=False)
    s = d.sketch("s", "XY")
    bottom, right, top, left = s.rect((0, 0), (30, 20))
    s.distance(bottom, value=30)
    with pytest.raises(cc.OpError) as e:
        s.distance(top, value=40)
    msg = str(e.value)
    assert "conflicts with" in msg and "(distance d1 on " in msg, msg


def test_measure_an_edge_gives_its_ends_and_middle():
    d = cc.Design("m", show=False)
    d.box("B", 20, 10, 5)
    e = d.edges().parallel("X").max("Y").max("Z").first
    m = d.measure(e)
    assert m["midpoint"] == pytest.approx(e.c, abs=1e-9)
    assert sorted([m["start"][0], m["end"][0]]) == pytest.approx(sorted([p[0] for p in e.ends]))


def test_edit_says_a_misspelt_field():
    d = cc.Design("e", show=False)
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), 20, 20)
    d.extrude("E", s, 5)
    with pytest.raises(ValueError, match="did you mean 'distance'"):
        d.edit("E", distanse="4 mm")
    d.edit("E", distance="6 mm", flip2=False, taper2="1 deg")   # real fields, a second side's too
    assert d.bodies[0]["volume"] == pytest.approx(2400)


def test_fit_loop_of_a_rounded_rectangle_has_no_sliver_at_its_seam():
    # 80 x 40, corners rounded 5: the point furthest from the middle is inside a round, where the loop used to start.
    rng = np.random.default_rng(3)
    pts = []
    for cx, cy, a0 in ((35, 15, 0), (-35, 15, 90), (-35, -15, 180), (35, -15, 270)):
        for t in np.linspace(math.radians(a0), math.radians(a0 + 90), 40):
            pts.append((cx + 5 * math.cos(t), cy + 5 * math.sin(t)))
        nxt = {0: (-35, 20), 90: (-40, -15), 180: (35, -20), 270: (40, 15)}[a0]
        end = pts[-1]
        for s in np.linspace(0, 1, 120)[1:-1]:
            pts.append((end[0] + (nxt[0] - end[0]) * s, end[1] + (nxt[1] - end[1]) * s))
    p = np.array(pts) + rng.normal(0, 0.01, (len(pts), 2))
    got = cc.scan.fit_loop(p, tol=0.1)
    kinds = sorted(x["type"] for x in got["pieces"])
    assert kinds == ["arc"] * 4 + ["line"] * 4, [(x["type"], np.round(x["a"], 2).tolist(), np.round(x["b"], 2).tolist()) for x in got["pieces"]]


def test_a_joint_at_a_world_point_is_on_the_ground():
    d = cc.Design("pt", show=False)
    g = d.component("G")
    s = d.sketch("s", "XY")
    s.circle((0, 0), r=10)
    d.extrude("G", s, 5)
    d.activate()
    d.joint("J", "revolute", a=d.origin(point=(60, 0, 0)), b=g)   # was "'a': say which occurrence"
    assert d.timeline()[-1][2] == "ok", d.timeline()[-1]
    d.drive("J", 90)
    t = [o for o in d.occurrences if o["path"] == str(g)][0]["transform"]
    assert (t[3], t[7]) == pytest.approx((60, 0), abs=1e-9)


def test_a_material_by_a_near_name_says_which():
    d = cc.Design("mat", show=False)
    d.box("B", 10, 10, 10)
    with pytest.raises(ValueError, match="Steel, Mild"):
        d.material(["Body1"], "Steel")
    d.material(["Body1"], "Steel, Mild")
    assert d.mass_properties()["mass"] > 7


def test_an_element_taken_before_a_change_is_the_same_face_after():
    d = cc.Design("stale", show=False)
    s = d.sketch("p", "XY")
    s.rect((0, 0), (120, 80))
    d.extrude("Plate", s, 8)
    top = d.faces().normal("+Z").max("Z").first          # taken now ...
    h = d.sketch("h", top)
    h.point((10, 10))
    d.hole("H", h, diameter="6 mm", extent="all")        # ... the faces renumbered
    k = d.sketch("on_top", top)                          # used after: still the top, not whatever has its old number
    assert k.frame["normal"] == pytest.approx([0, 0, 1], abs=1e-9)
    side = d.faces().normal("+X").first
    c = d.sketch("cut", "XY")
    c.rect((100, -10), (130, 90))
    d.extrude("Trim", c, extent="all", op="cut", direction="symmetric")   # the +X side is cut away, a new one there
    with pytest.raises(ValueError, match="query it again"):
        d.sketch("gone", side)


def test_scan_help_shows_as_text():
    assert "\n" in repr(cc.scan.help("fit_value")) and not repr(cc.scan.help()).startswith("'")

"""The Sheet Metal tab: rules, flanges, bends, unfold, refold, flat patterns."""
import math

import cleancad as cc
import pytest

T, R, K = 2.0, 3.0, 0.44


def plate(w=100, h=50):
    d = cc.Design("sheet", show=False)
    d.sheet_rule("Rule", thickness=T, bend_radius=R, k_factor=K)
    s = d.sketch("sk", "XY")
    s.rect((0, 0), (w, h))
    d.flange("Base", s)
    assert not d.errors, d.errors
    return d


def size(b):
    lo, hi = b["bbox"]
    return [hi[i] - lo[i] for i in range(3)]


def allowance(angle=math.pi / 2, r=R, t=T, k=K):
    return angle * (r + k * t)


def top_edge(d, x=None):
    es = d.edges("Body1").parallel("Y").max("Z")
    return es.max("X").first if x is None else es.near((x, 25, T), 1).first


def test_plate_takes_the_rule():
    d = plate()
    b = d.bodies[0]
    assert size(b)[2] == pytest.approx(T, abs=1e-3)
    assert b["volume"] == pytest.approx(100 * 50 * T)
    assert d.sheet_info("Body1")["thickness"] == pytest.approx(T)


def test_rule_is_parametric():
    d = cc.Design("sheet", show=False)
    d.param("gauge", "1.5 mm")
    d.sheet_rule("Rule", thickness="gauge", bend_radius="gauge * 2")
    s = d.sketch("sk", "XY")
    s.rect((0, 0), (10, 10))
    d.flange("Base", s)
    assert d.bodies[0]["volume"] == pytest.approx(150)
    d.set(gauge="3 mm")
    assert d.bodies[0]["volume"] == pytest.approx(300)
    assert d.sheet_info("Body1")["radius"] == pytest.approx(6)


def test_rule_refuses_nonsense():
    d = cc.Design("sheet", show=False)
    d.sheet_rule("Rule", thickness="-1 mm")
    assert "Rule" in d.errors
    d.edit("Rule", thickness="1 mm", k_factor=3)
    assert "k_factor" in str(d.errors["Rule"])


def test_flange_adds_a_wall_and_a_bend():
    d = plate()
    d.flange("F", edges=top_edge(d), height=30)
    assert not d.errors, d.errors
    b = d.bodies[0]
    assert b["solids"] == 1
    # The bend's a quarter of a ring, then 30 of straight wall, all as wide as the plate.
    sector = math.pi / 4 * ((R + T) ** 2 - R ** 2) * 50
    assert b["volume"] == pytest.approx(100 * 50 * T + sector + 30 * T * 50, rel=1e-3)
    lo, hi = b["bbox"]
    assert hi[0] == pytest.approx(100 + R + T, abs=0.05)
    assert hi[2] == pytest.approx(T + R + 30, abs=0.05)


def test_flange_flip_and_angle():
    d = plate()
    d.flange("F", edges=top_edge(d), height=30, flip=True)
    assert not d.errors, d.errors
    assert d.bodies[0]["bbox"][0][2] < -30
    d.edit("F", flip=False, angle="45 deg")
    b = d.bodies[0]
    assert not d.errors, d.errors
    expected = T + R * (1 - math.cos(math.pi / 4)) + 30 * math.sin(math.pi / 4)
    assert b["bbox"][1][2] >= expected - 0.1


def test_flange_height_datum():
    d = plate()
    d.flange("F", edges=top_edge(d), height=30, datum="outside")
    assert not d.errors, d.errors
    assert d.bodies[0]["bbox"][1][2] == pytest.approx(T + R + 30 - (R + T), abs=0.05)
    d.edit("F", height="1 mm")
    assert "F" in d.errors


def test_flange_refuses_a_curved_edge():
    d = cc.Design("sheet", show=False)
    s = d.sketch("sk", "XY")
    s.circle((0, 0), d="50 mm")
    d.flange("Base", s)
    d.flange("F", edges=d.edges("Body1").max("Z").first, height=10)
    assert "straight" in str(d.errors["F"])


def test_adjoining_flanges_leave_the_corner_open():
    d = plate()
    es = d.edges("Body1").max("Z")
    right = es.parallel("Y").max("X").first
    back = es.parallel("X").max("Y").first
    d.flange("F", edges=[right, back], height=20)
    assert not d.errors, d.errors
    b = d.bodies[0]
    assert b["solids"] == 1
    assert d.interference() == []
    # Each stops short of the corner by the bend and thickness.
    assert b["volume"] < 100 * 50 * T + 20 * T * 150 + math.pi / 4 * ((R + T) ** 2 - R ** 2) * 150


def test_unfold_one_flange_has_the_right_length():
    d = plate()
    d.flange("F", edges=top_edge(d), height=30)
    d.unfold("U")
    assert not d.errors, d.errors
    b = d.bodies[0]
    assert b["solids"] == 1
    sz = sorted(size(b))
    assert sz[0] == pytest.approx(T, abs=1e-3)
    assert sz[2] == pytest.approx(100 + allowance() + 30, abs=0.01)
    assert sz[1] == pytest.approx(50, abs=0.01)
    assert b["volume"] == pytest.approx(T * 50 * (130 + allowance()), rel=1e-4)
    info = d.sheet_info("Body1")
    assert info["flat"]
    assert len(info["bends"]) == 1
    assert info["bends"][0]["angle"] == pytest.approx(90)
    assert info["bends"][0]["radius"] == pytest.approx(R)
    # The bend's line: square across, in the middle of its flat zone.
    a, e = info["bends"][0]["a"], info["bends"][0]["b"]
    assert a[0] == pytest.approx(100 + allowance() / 2, abs=0.01)
    assert e[0] == pytest.approx(100 + allowance() / 2, abs=0.01)


def test_k_factor_changes_the_flat_length():
    d = plate()
    d.flange("F", edges=top_edge(d), height=30)
    d.edit("Rule", k_factor=0.3)
    d.unfold("U")
    assert not d.errors, d.errors
    sz = sorted(size(d.bodies[0]))
    assert sz[2] == pytest.approx(130 + allowance(k=0.3), abs=0.01)


def test_unfold_a_box_of_four_walls():
    d = plate(60, 40)
    es = d.edges("Body1").max("Z")
    d.flange("F", edges=[es.parallel("Y").max("X").first, es.parallel("Y").min("X").first,
                         es.parallel("X").max("Y").first, es.parallel("X").min("Y").first], height=15)
    assert not d.errors, d.errors
    d.unfold("U")
    assert not d.errors, d.errors
    b = d.bodies[0]
    assert b["solids"] == 1
    sz = sorted(size(b))
    assert sz[0] == pytest.approx(T, abs=1e-3)
    assert sz[2] == pytest.approx(60 + 2 * (allowance() + 15), abs=0.02)
    assert sz[1] == pytest.approx(40 + 2 * (allowance() + 15), abs=0.02)
    assert len(d.sheet_info("Body1")["bends"]) == 4


def test_unfold_two_bends_in_a_row():
    d = plate()
    d.flange("F", edges=top_edge(d), height=30)
    # On the wall's far end, the straight edge at the top.
    outer = d.edges("Body1").parallel("Y").max("Z").max("X").first
    d.flange("G", edges=outer, height=20)
    assert not d.errors, d.errors
    d.unfold("U")
    assert not d.errors, d.errors
    sz = sorted(size(d.bodies[0]))
    # Thin, and one long stretch: plate, bend, wall, bend, wall.
    assert sz[0] == pytest.approx(T, abs=1e-3)
    assert sz[2] == pytest.approx(100 + allowance() + 30 + allowance() + 20, abs=0.05)


def test_flat_length_is_the_same_from_either_face():
    d = plate()
    d.flange("F", edges=top_edge(d), height=30)
    bottom = d.faces("Body1").normal("-Z").min("Z").first
    d.unfold("U", face=bottom)
    assert not d.errors, d.errors
    sz = sorted(size(d.bodies[0]))
    assert sz[2] == pytest.approx(130 + allowance(), abs=0.01)


def test_refold_gets_the_part_back():
    d = plate()
    d.flange("F", edges=top_edge(d), height=30)
    v = d.bodies[0]["volume"]
    bb = d.bodies[0]["bbox"]
    d.unfold("U")
    d.refold("Rf")
    assert not d.errors, d.errors
    b = d.bodies[0]
    assert b["volume"] == pytest.approx(v, rel=1e-6)
    assert b["bbox"][1][2] == pytest.approx(bb[1][2], abs=1e-3)
    assert not d.sheet_info("Body1")["flat"]


def test_a_hole_cut_flat_goes_back_with_the_refold():
    d = plate()
    d.flange("F", edges=top_edge(d), height=30)
    d.unfold("U")
    # In the wall's flat stretch: past the plate and the bend.
    x = 100 + allowance() + 15
    s = d.sketch("cut", d.faces("Body1").normal("+Z").max("Z").first)
    s.circle((x, 25), d="10 mm")
    d.extrude("H", s, -10, op="cut")
    assert not d.errors, d.errors
    hole_volume = math.pi * 25 * T
    flat_v = d.bodies[0]["volume"]
    d.refold("Rf")
    assert not d.errors, d.errors
    b = d.bodies[0]
    # Back in the wall, standing up at x = 100 + R + T side.
    assert b["bbox"][1][2] > 30
    expected = 100 * 50 * T + math.pi / 4 * ((R + T) ** 2 - R ** 2) * 50 + 30 * T * 50 - hole_volume
    assert b["volume"] == pytest.approx(expected, rel=2e-3)
    hit = d.faces("Body1").type("cylinder").radius(5)
    assert len(hit) >= 1


def test_refold_warns_for_a_cut_across_a_bend():
    d = plate()
    d.flange("F", edges=top_edge(d), height=30)
    d.unfold("U")
    x = 100 + allowance() / 2
    s = d.sketch("cut", d.faces("Body1").normal("+Z").max("Z").first)
    s.circle((x, 25), d="4 mm")
    d.extrude("H", s, -10, op="cut")
    d.refold("Rf")
    assert "Rf" in d.errors and "across a bend" in str(d.errors["Rf"])


def test_refold_with_nothing_unfolded_says_so():
    d = plate()
    d.refold("Rf")
    assert "Rf" in d.errors


def test_unfold_twice_says_so():
    d = plate()
    d.flange("F", edges=top_edge(d), height=30)
    d.unfold("U")
    d.unfold("U2")
    assert "U2" in d.errors


def test_contour_flange_lengths():
    d = cc.Design("sheet", show=False)
    d.sheet_rule("Rule", thickness=T, bend_radius=R, k_factor=K)
    s = d.sketch("sk", "XY")
    a = s.line((0, 0), (50, 0))
    b = s.line(a.p1, (50, 40))
    c = s.line(b.p1, (90, 40))
    d.contour_flange("C", [s.ref(a), s.ref(b), s.ref(c)], width=25)
    assert not d.errors, d.errors
    body = d.bodies[0]
    assert body["solids"] == 1
    assert size(body)[2] == pytest.approx(25, abs=1e-3)
    d.unfold("U")
    assert not d.errors, d.errors
    sz = sorted(size(d.bodies[0]))
    assert sz[0] == pytest.approx(T, abs=1e-3)
    assert sz[1] == pytest.approx(25, abs=0.01)
    # Each corner's setback is off the lines on both sides of it: inner radius one way, outer the other.
    assert len(d.sheet_info("Body1")["bends"]) == 2


def test_contour_flange_flip_and_refusals():
    d = cc.Design("sheet", show=False)
    d.sheet_rule("Rule", thickness=T, bend_radius=R)
    s = d.sketch("sk", "XY")
    a = s.line((0, 0), (50, 0))
    b = s.line(a.p1, (50, 40))
    d.contour_flange("C", [s.ref(a), s.ref(b)], width=10, flip=True)
    assert not d.errors, d.errors
    assert d.bodies[0]["bbox"][0][1] <= -T + 0.01 or d.bodies[0]["bbox"][1][0] >= 50 + T - 0.01
    d.edit("C", width="0 mm")
    assert "C" in d.errors
    e = cc.Design("sheet2", show=False)
    q = e.sketch("sk", "XY")
    arc = q.arc3((0, 0), (10, 10), (20, 0))
    e.contour_flange("C", [q.ref(arc)], width=10)
    assert "straight" in str(e.errors["C"])


def test_bend_along_a_line():
    d = plate()
    s = d.sketch("line", d.faces("Body1").normal("+Z").max("Z").first)
    l = s.line((60, -10), (60, 60))
    d.sheet_bend("B", d.faces("Body1").normal("+Z").max("Z").first, [s.ref(l)], angle="90 deg")
    assert not d.errors, d.errors
    b = d.bodies[0]
    assert b["solids"] == 1
    # Flat length conserved: what was beyond the line is now up the wall, less the bend's share.
    wall = 40 - allowance()
    assert b["bbox"][1][2] == pytest.approx(T + R + wall, abs=0.05)
    d.unfold("U")
    assert not d.errors, d.errors
    sz = sorted(size(d.bodies[0]))
    assert sz[2] == pytest.approx(100, abs=0.02)
    assert sz[1] == pytest.approx(50, abs=0.02)


@pytest.mark.parametrize("at,back", [("start", 0.0), ("center", 0.5), ("end", 1.0)])
def test_bend_line_at_the_bends_start_centre_or_end(at, back):
    # A flat pattern's bend line (Fusion's DXF BEND layer) is the bend's centre: the bend starts half its allowance
    # before it. at="end": the whole allowance before it, the moving flat starting at the line.
    d = plate()
    face = d.faces("Body1").normal("+Z").max("Z").first
    s = d.sketch("line", face)
    l = s.line((60, -10), (60, 60))
    d.sheet_bend("B", face, [s.ref(l)], angle="90 deg", at=at)
    assert not d.errors, d.errors
    b = d.bodies[0]
    assert b["solids"] == 1
    start = 60 - back * allowance()
    lo, hi = b["bbox"]
    # The wall's outer face: the bend's start + its radius + the sheet; its top: what was past the bend's flat length.
    assert hi[0] == pytest.approx(start + R + T, abs=0.02)
    assert hi[2] == pytest.approx(T + R + (100 - start - allowance()), abs=0.05)
    # The bend's quarter ring in place of its flat length, wherever the line is.
    assert b["volume"] == pytest.approx(100 * 50 * T - allowance() * T * 50 + math.pi / 4 * ((R + T) ** 2 - R ** 2) * 50, rel=1e-4)
    d.unfold("U")
    assert not d.errors, d.errors
    assert sorted(size(d.bodies[0]))[2] == pytest.approx(100, abs=0.02)
    info = d.sheet_info("Body1")
    # Unfolded, the bend's centreline is where a flat pattern draws it: at the line for "center".
    mid = (info["bends"][0]["a"][0] + info["bends"][0]["b"][0]) / 2
    assert mid == pytest.approx(start + allowance() / 2, abs=0.02)


def test_bend_at_refuses_nonsense():
    d = plate()
    face = d.faces("Body1").normal("+Z").max("Z").first
    s = d.sketch("line", face)
    l = s.line((0.5, -10), (0.5, 60))
    with pytest.raises(ValueError):
        d.sheet_bend("B", face, [s.ref(l)], at="middle")
    # The bend would start before the plate does.
    d.sheet_bend("B", face, [s.ref(l)], at="end", other_side=True)
    assert "B" in d.errors


def wall_face(d):
    return d.faces("Body1").normal("+X").max("X").first


def test_flange_over_part_of_an_edge():
    
    d = plate(100, 65)
    d.flange("F", edges=top_edge(d), height=28)
    full = d.bodies[0]["volume"] - 100 * 65 * T
    d.edit("F", extent="symmetric", width="36 mm")
    assert not d.errors, d.errors
    b = d.bodies[0]
    assert b["solids"] == 1
    assert b["volume"] - 100 * 65 * T == pytest.approx(full * 36 / 65, rel=1e-4)
    w = wall_face(d)
    assert w.c[1] == pytest.approx(32.5, abs=1e-6)
    assert b["bbox"][1][2] == pytest.approx(T + R + 28, abs=0.05)
    # Two offsets in from the ends: 5 and 24, 36 left. From the other end, mirrored.
    d.edit("F", extent="offsets", offset1="5 mm", offset2="24 mm")
    assert not d.errors, d.errors
    assert d.bodies[0]["volume"] - 100 * 65 * T == pytest.approx(full * 36 / 65, rel=1e-4)
    y1 = wall_face(d).c[1]
    assert y1 == pytest.approx(23, abs=1e-6) or y1 == pytest.approx(42, abs=1e-6)
    d.edit("F", other_end=True)
    assert wall_face(d).c[1] == pytest.approx(65 - y1, abs=1e-6)
    # A width from one end.
    d.edit("F", extent="from_end", offset1="0 mm", width="10 mm", offset2=None, other_end=False)
    assert not d.errors, d.errors
    y2 = wall_face(d).c[1]
    assert y2 == pytest.approx(5, abs=1e-6) or y2 == pytest.approx(60, abs=1e-6)
    assert d.bodies[0]["volume"] - 100 * 65 * T == pytest.approx(full * 10 / 65, rel=1e-4)


def test_flange_extent_from_python_and_its_refusals():
    d = plate(100, 65)
    d.flange("F", edges=top_edge(d), height=28, width=36)   # width alone: symmetric
    assert not d.errors, d.errors
    assert wall_face(d).c[1] == pytest.approx(32.5, abs=1e-6)
    assert d.timeline()[-1][0] == "F"
    d.edit("F", width="70 mm")
    assert "past the edge" in str(d.errors["F"])
    d.edit("F", extent="offsets", offset1="40 mm", offset2="30 mm")
    assert "F" in d.errors
    with pytest.raises(ValueError):
        d.flange("G", edges=top_edge(d), height=10, extent="half")


def test_flange_extent_with_a_corner_neighbour():
    # Adjoining flanges stop short of their shared corner; one covering part of its edge stops where its extent says
    # when that's further in.
    d = plate()
    es = d.edges("Body1").max("Z")
    right = es.parallel("Y").max("X").first
    back = es.parallel("X").max("Y").first
    d.flange("F", edges=[right, back], height=20, extent="symmetric", width=20)
    assert not d.errors, d.errors
    assert d.bodies[0]["solids"] == 1
    assert d.interference() == []


def test_a_plate_from_an_outline_cut_up_by_crossing_curves_says_so():
    # Holes drawn across the outline (a DXF read without its OCS): every sliver its own plate. Said, not silent.
    d = cc.Design("sheet", show=False)
    d.sheet_rule("Rule", thickness=T, bend_radius=R)
    s = d.sketch("sk", "XY")
    s.rect((0, 0), (100, 50))
    for x in (0, 50, 100):
        s.circle((x, 0), r=5)
    d.flange("Base", s)
    assert len(d.bodies) > 1
    msg = " ".join(d.errors.get("Base", []))
    assert "%d bodies from one outline" % len(d.bodies) in msg and "crossing" in msg
    # Islands (a ring and the disc in its hole) are two outlines: nothing to say.
    e = cc.Design("sheet2", show=False)
    e.sheet_rule("Rule", thickness=T, bend_radius=R)
    q = e.sketch("sk", "XY")
    q.rect((0, 0), (100, 50))
    q.rect((20, 10), (80, 40))
    q.circle((50, 25), r=5)
    e.flange("Base", q)
    assert len(e.bodies) == 2
    assert not e.errors, e.errors


def test_bend_keeps_a_notch_in_the_section():
    d = cc.Design("sheet", show=False)
    d.sheet_rule("Rule", thickness=T, bend_radius=R, k_factor=K)
    s = d.sketch("sk", "XY")
    s.rect((0, 0), (100, 50))
    s.rect((50, 20), (70, 30))
    d.flange("Base", s)
    assert not d.errors, d.errors
    q = d.sketch("line", d.faces("Body1").normal("+Z").max("Z").first)
    l = q.line((60, -10), (60, 60))
    d.sheet_bend("B", d.faces("Body1").normal("+Z").max("Z").first, [q.ref(l)])
    assert not d.errors, d.errors
    assert d.bodies[0]["solids"] == 1


def test_flat_pattern_is_a_new_body_and_exports(tmp_path):
    d = plate()
    d.flange("F", edges=top_edge(d), height=30)
    folded = d.bodies[0]["volume"]
    d.flat_pattern("Flat")
    assert not d.errors, d.errors
    assert len(d.bodies) == 2
    assert d.bodies[0]["volume"] == pytest.approx(folded)
    flat = d.bodies[1]
    info = d.sheet_info(flat["name"])
    assert info["pattern"] and len(info["bends"]) == 1
    p = tmp_path / "flat.dxf"
    d.export_flat(str(p), flat["name"])
    text = p.read_text()
    assert "BEND" in text and "OUTER_PROFILES" in text and text.rstrip().endswith("EOF")
    # It reads back as a drawing with the outline.
    e = cc.Design("e", show=False)
    s = e.sketch("sk", "XY")
    s.import_file(str(p))
    assert len(s.curves) >= 4


def test_export_flat_refuses_a_folded_part(tmp_path):
    d = plate()
    d.flange("F", edges=top_edge(d), height=30)
    with pytest.raises(Exception):
        d.export_flat(str(tmp_path / "x.dxf"), "Body1")


def test_an_imported_part_unfolds(tmp_path):
    d = plate()
    d.flange("F", edges=top_edge(d), height=30)
    p = tmp_path / "p.step"
    d.export(str(p))
    e = cc.Design("e", show=False)
    e.import_file(str(p))
    e.unfold("U", bodies=[e.bodies[0]["name"]])
    assert not e.errors, e.errors
    sz = sorted(size(e.bodies[0]))
    assert sz[0] == pytest.approx(T, abs=1e-3)
    # No rule of its own: measured thickness, the design's k.
    assert sz[2] == pytest.approx(130 + allowance(k=0.44), abs=0.02)


def test_a_solid_that_isnt_sheet_says_so():
    d = cc.Design("s", show=False)
    d.sphere("S", 20)
    d.unfold("U", bodies=["Body1"])
    assert "U" in d.errors


def test_undo_and_save(tmp_path):
    d = plate()
    d.flange("F", edges=top_edge(d), height=30)
    d.unfold("U")
    f = tmp_path / "s.ccd"
    d.save(f)
    again = cc.open(f)
    assert again.sheet_info("Body1")["flat"]
    d.undo()
    assert not d.sheet_info("Body1")["flat"]

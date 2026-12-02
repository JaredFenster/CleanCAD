"""Edge flange walls: drawn from a profile (findings 31), where their faces land (bend position, align_to, to, the height
datums: findings 32), and what the summary / sheet_info say about it."""
import math

import cleancad as cc
import pytest

T, R, K = 2.0, 3.0, 0.44
SECTOR = math.pi / 4 * ((R + T) ** 2 - R ** 2)    # a 90 degree bend's section
BA = math.pi / 2 * (R + K * T)                     # its flat length


def plate(w=100, h=50):
    d = cc.Design("walls", show=False)
    d.sheet_rule("Rule", thickness=T, bend_radius=R, k_factor=K)
    s = d.sketch("sk", "XY")
    s.rect((0, 0), (w, h))
    d.flange("Base", s)
    assert not d.errors, d.errors
    return d


def right_edge(d):
    return d.edges("Body1").parallel("Y").max("Z").max("X").first


def bbox(d, body="Body1"):
    return next(b for b in d.bodies if b["name"] == body)["bbox"]


def body(d, name="Body1"):
    return next(b for b in d.bodies if b["name"] == name)


# ---- where the faces land

@pytest.mark.parametrize("position, inner_x", [("adjacent", 100 + R), ("inside", 100 - T), ("outside", 100)])
def test_bend_position_puts_the_wall_where_asked(position, inner_x):
    d = plate()
    f = d.flange("F", edges=right_edge(d), height=30, position=position)
    assert f.status == "ok", f
    b = body(d)
    assert b["solids"] == 1
    assert b["bbox"][1][0] == pytest.approx(inner_x + T, abs=1e-3)
    # The sheet's cut back by as much as the bend starts before the edge; the wall's the same either way.
    back = {"adjacent": 0, "inside": R + T, "outside": R}[position]
    assert b["volume"] == pytest.approx((100 - back) * 50 * T + SECTOR * 50 + 30 * T * 50, rel=1e-6)
    wall = f.details["walls"][0]
    assert wall["past_edge"]["inner"] == pytest.approx(inner_x - 100, abs=1e-9)
    assert wall["past_edge"]["outer"] == pytest.approx(inner_x - 100 + T, abs=1e-9)
    assert wall["inner"]["normal"] == pytest.approx([-1, 0, 0], abs=1e-9)
    assert wall["outer"]["normal"] == pytest.approx([1, 0, 0], abs=1e-9)
    info = d.sheet_info("Body1")
    assert [w["feature"] for w in info["walls"]] == ["F"]
    # And it unfolds to the same flat length less what was cut back.
    d.flat_pattern("Flat")
    flat = body(d, "Body2")
    assert flat["bbox"][1][0] - flat["bbox"][0][0] == pytest.approx(100 - back + BA + 30, abs=0.01)


@pytest.mark.parametrize("datum, top", [("tangent", T + R + 30), ("inside", T + 30), ("outside", 30)])
def test_height_datums_measure_from_the_virtual_sharps(datum, top):
    # Fusion's Height Datum: Tangent to side faces, Inner faces, Outer faces (SolidWorks' Tangent Bend, Inner / Outer
    # Virtual Sharp); at 90 degrees the sharps are the faces' planes.
    d = plate()
    f = d.flange("F", edges=right_edge(d), height=30, datum=datum)
    assert f.status == "ok", f
    assert bbox(d)[1][2] == pytest.approx(top, abs=1e-3)
    w = f.details["walls"][0]
    assert w["top_above_sheet"]["inside"] == pytest.approx(top - T, abs=1e-6)
    assert w["top_above_sheet"]["outside"] == pytest.approx(top, abs=1e-6)


def test_height_datum_at_an_angle_runs_along_the_wall():
    d = plate()
    a = math.radians(60)
    d.flange("F", edges=right_edge(d), height=30, datum="outside", angle="60 deg")
    assert not d.errors, d.errors
    # From the outer virtual sharp (on the plate's underside, (R + T) tan(30) past the bend's start) 30 along the wall:
    # the wall's outer top corner.
    sharp_x = 100 + (R + T) * math.tan(a / 2)
    outer_top = (sharp_x + 30 * math.cos(a), 30 * math.sin(a))
    inner_top = (outer_top[0] - T * math.sin(a), outer_top[1] + T * math.cos(a))
    hi = bbox(d)[1]
    assert hi[0] == pytest.approx(outer_top[0], abs=1e-3)
    assert hi[2] == pytest.approx(inner_top[1], abs=1e-3)


@pytest.mark.parametrize("align, x", [("outside", 120), ("inside", 120 + T)])
def test_align_to_lands_a_face_on_a_plane(align, x):
    d = plate()
    d.plane("Stop", base="YZ", offset=120)
    f = d.flange("F", edges=right_edge(d), height=20, align_to="Stop", align=align)
    assert f.status == "ok", f
    assert bbox(d)[1][0] == pytest.approx(x, abs=1e-3)
    w = f.details["walls"][0]
    assert w[{"outside": "outer", "inside": "inner"}[align]]["point"][0] == pytest.approx(120, abs=1e-6)
    # Carried on flat to the bend.
    extra = 120 - (100 + R + T) + (T if align == "inside" else 0)
    assert body(d)["volume"] == pytest.approx((100 + extra) * 50 * T + SECTOR * 50 + 20 * T * 50, rel=1e-6)


def test_align_to_a_face_cuts_the_sheet_back():
    # The foot that came out 3 mm low (findings 32): its underside on the plate it sits on.
    d = plate()
    s = d.sketch("blk", "XY")
    s.rect((90, 60), (110, 80))
    d.extrude("Block", s, 10, op="new")
    face = d.faces("Body2").normal("-X").first        # x = 90
    f = d.flange("F", edges=right_edge(d), height=20, align_to=face, align="outside")
    assert f.status == "ok", f
    assert bbox(d)[1][0] == pytest.approx(90, abs=1e-3)
    assert f.details["walls"][0]["bend_start"] == pytest.approx(-10 - R - T, abs=1e-9)


def test_align_to_refuses_a_plane_across_the_wall():
    d = plate()
    f = d.flange("F", edges=right_edge(d), height=20, align_to="XZ")
    assert f.status == "error" and "parallel" in " ".join(f.messages)
    with pytest.raises(ValueError):
        d.flange("G", edges=right_edge(d), height=20, align_to="YZ", position="inside")


def test_to_a_plane_sets_the_height():
    d = plate()
    d.plane("Roof", base="XY", offset=42)
    f = d.flange("F", edges=right_edge(d), to="Roof")
    assert f.status == "ok", f
    assert bbox(d)[1][2] == pytest.approx(42, abs=1e-3)
    d.edit("Roof", offset=33)
    assert bbox(d)[1][2] == pytest.approx(33, abs=1e-3)
    d.edit("Roof", offset=3)
    assert "F" in d.errors


# ---- walls from a profile

def tapered_leg(d, x0=100, name="taper"):
    s = d.sketch(name, "XY")
    s.polyline((x0, 10), (130, 20), (130, 30), (x0, 40), closed=True)
    return s


def test_a_tapered_leg_from_a_flat_profile():
    d = plate()
    leg = tapered_leg(d)
    f = d.flange("F", edges=right_edge(d), profile=leg)
    assert f.status == "ok", f
    b = body(d)
    assert b["solids"] == 1
    trapezoid = (30 + 10) / 2 * 30
    assert b["volume"] == pytest.approx(100 * 50 * T + SECTOR * 30 + trapezoid * T, rel=1e-6)
    lo, hi = b["bbox"]
    assert hi[2] == pytest.approx(T + R + 30, abs=1e-3)       # its distance out from the edge is its height (tangent)
    assert hi[0] == pytest.approx(100 + R + T, abs=1e-3)
    w = f.details["walls"][0]
    assert w["spans"] == [pytest.approx([10, 40], abs=1e-6)]
    # It unfolds to what was drawn, past the bend's flat length.
    d.flat_pattern("Flat")
    flat = body(d, "Body2")
    assert flat["volume"] == pytest.approx((100 * 50 + BA * 30 + trapezoid) * T, rel=1e-5)
    assert flat["bbox"][1][0] - flat["bbox"][0][0] == pytest.approx(100 + BA + 30, abs=0.01)
    info = d.sheet_info("Body2")
    assert len(info["bends"]) == 1


def test_a_profile_drawn_into_the_plate_is_clipped_at_the_bend():
    d = plate()
    s = d.sketch("leg", "XY")
    s.rect((80, 15), (125, 35))                     # 20 of it over the plate
    d.flange("F", edges=right_edge(d), profile=s, datum="outside")
    assert not d.errors, d.errors
    # From the outer sharp: 25 out from the edge is 25 above the plate's underside; below the bend's end left out.
    assert bbox(d)[1][2] == pytest.approx(25, abs=1e-3)
    assert body(d)["volume"] == pytest.approx(100 * 50 * T + SECTOR * 20 + (25 - R - T) * 20 * T, rel=1e-6)


def test_lobes_and_holes_in_a_wall():
    d = plate()
    s = d.sketch("leg", "XY")
    s.rect((100, 15), (120, 35))
    s.circle((120, 25), r=8)                         # a lobe at its end
    s.circle((124, 25), r=2)                         # and a hole in it
    f = d.flange("F", edges=right_edge(d), profile=s)
    assert f.status == "ok", f
    b = body(d)
    assert b["solids"] == 1
    region = 20 * 20 + math.pi * 8 ** 2 / 2 - math.pi * 2 ** 2
    assert b["volume"] == pytest.approx(100 * 50 * T + SECTOR * 20 + region * T, rel=1e-5)
    assert b["bbox"][1][2] == pytest.approx(T + R + 28, abs=1e-3)
    hole = d.faces("Body1").type("cylinder").radius(2)
    assert len(hole) == 1
    d.flat_pattern("Flat")
    assert body(d, "Body2")["volume"] == pytest.approx((100 * 50 + BA * 20 + region) * T, rel=1e-5)
    assert len(d.faces("Body2").type("cylinder").radius(2)) == 1


def test_two_legs_from_one_sketch_are_two_bends():
    d = plate()
    s = d.sketch("legs", "XY")
    s.rect((100, 5), (120, 15))
    s.rect((100, 35), (115, 45))
    f = d.flange("F", edges=right_edge(d), profile=s)
    assert f.status == "ok", f
    assert f.details["walls"][0]["spans"] == [pytest.approx([5, 15]), pytest.approx([35, 45])]
    d.unfold("U")
    assert len(d.sheet_info("Body1")["bends"]) == 2
    d.refold("RF")
    assert not d.errors, d.errors


def test_a_profile_on_the_walls_plane():
    d = plate()
    s = d.sketch("side", d.faces("Body1").normal("+X").first)      # the edge's end face, parallel to the wall
    pts = [(100, 10, 0), (100, 40, 0), (100, 40, 25), (100, 25, 40), (100, 10, 25)]
    s.polyline(*[s.to_sketch(p) for p in pts], closed=True)
    f = d.flange("F", edges=right_edge(d), profile=s)
    assert f.status == "ok", f
    lo, hi = bbox(d)
    assert hi[2] == pytest.approx(40, abs=1e-3)                    # as drawn: projected onto the wall
    assert hi[0] == pytest.approx(100 + R + T, abs=1e-3)
    # Its outline above where the bend ends (z = T + R): a pentagon cut off at z 5.
    h0 = T + R
    area = 30 * (25 - h0) + 0.5 * 30 * 15
    assert body(d)["volume"] == pytest.approx(100 * 50 * T + SECTOR * 30 + area * T, rel=1e-6)


def test_editing_the_profile_reshapes_the_wall():
    d = plate()
    s = d.sketch("leg", "XY")
    lines = s.rect((100, 15), (120, 35))
    other = tapered_leg(d)                            # (drawn before the flange: what it may use)
    d.flange("F", edges=right_edge(d), profile=s)
    assert bbox(d)[1][2] == pytest.approx(T + R + 20, abs=1e-3)
    s.move(lines[1].p0, (140, 15))                    # the far side out
    assert not d.errors, d.errors
    far = max(p[0] for k, p in s.points.items() if k != "O")
    assert far > 125
    assert bbox(d)[1][2] == pytest.approx(T + R + far - 100, abs=1e-3)
    d.edit("F", profile=other)
    assert not d.errors, d.errors
    assert bbox(d)[1][2] == pytest.approx(T + R + 30, abs=1e-3)


def test_profile_refusals():
    d = plate()
    s = d.sketch("far", "XY")
    s.rect((110, 15), (130, 35))                       # doesn't reach the edge
    t = d.sketch("wide", "XY")
    t.rect((100, -10), (120, 30))                      # past the edge's end
    u = d.sketch("front", "XZ")
    u.rect((100, 0), (120, 20))
    f = d.flange("F", edges=right_edge(d), profile=s)
    assert f.status == "error" and "reach" in " ".join(f.messages)
    d.edit("F", profile=t)
    assert "past the edge" in " ".join(d.errors["F"])
    d.edit("F", profile=u)
    assert "parallel" in " ".join(d.errors["F"])
    with pytest.raises(ValueError):
        d.flange("G", edges=right_edge(d))


def test_profile_wall_with_position_and_save(tmp_path):
    d = plate()
    leg = tapered_leg(d)
    d.flange("F", edges=right_edge(d), profile=leg, position="inside")
    assert not d.errors, d.errors
    assert bbox(d)[1][0] == pytest.approx(100, abs=1e-3)
    v = body(d)["volume"]
    p = tmp_path / "walls.ccd"
    d.save(str(p))
    e = cc.open(str(p))
    assert body(e)["volume"] == pytest.approx(v)
    assert e.sheet_info("Body1")["walls"][0]["bend_start"] == pytest.approx(-(R + T))


def test_bend_relief_where_a_wall_stops_short():
    d = plate()
    f = d.flange("F", edges=right_edge(d), height=20, extent="symmetric", width=20, relief="rectangular")
    assert f.status == "ok", f
    relief_only = {k: None for k in cc.SHEET_CHECK_RULES if not k.startswith("relief")}
    # T wide, R + T past where the bend starts (the edge), either side of the 20 mm wall.
    assert body(d)["volume"] == pytest.approx(100 * 50 * T - 2 * T * (R + T) * T + SECTOR * 20 + 20 * T * 20, rel=1e-6)
    assert d.sheet_check(rules=relief_only) == []
    d.edit("F", relief_width=3, relief_depth=6)
    assert body(d)["volume"] == pytest.approx(100 * 50 * T - 2 * 3 * 6 * T + SECTOR * 20 + 20 * T * 20, rel=1e-6)
    d.edit("F", relief="none")
    assert [f["rule"] for f in d.sheet_check(rules=relief_only)] == ["relief_width"] * 2
    # A full edge needs none: nothing's cut.
    e = plate()
    e.flange("F", edges=right_edge(e), height=20, relief="rectangular")
    assert body(e)["volume"] == pytest.approx(100 * 50 * T + SECTOR * 50 + 20 * T * 50, rel=1e-6)

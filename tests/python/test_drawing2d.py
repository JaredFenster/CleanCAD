"""DXF and SVG to and from sketches: what's drawn comes back as real curves, joined, the right size."""
import math

import cleancad as cc
import pytest


def fresh():
    d = cc.Design("x", show=False)
    return d, d.sketch("s", "XY")


def drawn_points(s):
    """A sketch's points but the origin, which every sketch has."""
    out = []
    for k, q in s.points.items():
        if k != "O":
            out.append((q["x"], q["y"]) if isinstance(q, dict) else (q[0], q[1]))
    return out


def kinds(s):
    return sorted(c["type"] for c in s.curves.values()) if isinstance(s.curves, dict) else sorted(c["type"] for c in s.curves)


DXF_BOX = """0
SECTION
2
HEADER
9
$INSUNITS
70
4
0
ENDSEC
0
SECTION
2
ENTITIES
0
LINE
8
0
10
0
20
0
11
40
21
0
0
LINE
8
0
10
40
20
0
11
40
21
30
0
LINE
8
0
10
40
20
30
11
0
21
30
0
LINE
8
0
10
0
20
30
11
0
21
0
0
CIRCLE
8
0
10
20
20
15
40
5
0
ENDSEC
0
EOF
"""


def test_dxf_makes_a_profile_that_extrudes(tmp_path):
    p = tmp_path / "box.dxf"
    p.write_text(DXF_BOX)
    d, s = fresh()
    s.import_file(p)
    assert kinds(s) == ["circle", "line", "line", "line", "line"]
    assert len(s.profiles()) == 2
    d.extrude("e", s, "10 mm", profiles="auto")
    assert not d.errors
    assert d.bodies[0]["volume"] == pytest.approx((1200 - math.pi * 25) * 10, rel=1e-6)


def test_dxf_units_say_the_size(tmp_path):
    p = tmp_path / "inch.dxf"
    p.write_text(DXF_BOX.replace("70\n4\n", "70\n1\n"))  # inches
    d, s = fresh()
    s.import_file(p)
    pts = [v for v in s.points.values()]
    xs = [q["x"] if isinstance(q, dict) else q[0] for q in pts]
    assert max(xs) == pytest.approx(40 * 25.4)


def dxf(*entities):
    body = "".join(entities)
    return "0\nSECTION\n2\nENTITIES\n" + body + "0\nENDSEC\n0\nEOF\n"


def test_lwpolyline_with_a_bulge_is_a_slot(tmp_path):
    # Two lines and two half circles: a closed slot 20 long, 10 wide.
    e = ("0\nLWPOLYLINE\n8\n0\n90\n4\n70\n1\n"
         "10\n0\n20\n0\n42\n0\n"
         "10\n20\n20\n0\n42\n1\n"
         "10\n20\n20\n10\n42\n0\n"
         "10\n0\n20\n10\n42\n1\n")
    p = tmp_path / "slot.dxf"
    p.write_text(dxf(e))
    d, s = fresh()
    s.import_file(p)
    assert kinds(s) == ["arc", "arc", "line", "line"]
    assert len(s.profiles()) == 1
    assert s.profiles()[0]["area"] == pytest.approx(200 + math.pi * 25, rel=1e-6)


def test_arc_runs_as_the_file_says(tmp_path):
    e = "0\nARC\n8\n0\n10\n0\n20\n0\n30\n0\n40\n10\n50\n0\n51\n90\n"
    p = tmp_path / "arc.dxf"
    p.write_text(dxf(e))
    d, s = fresh()
    s.import_file(p)
    ends = sorted(tuple(round(c, 6) for c in (q["x"], q["y"]) if True) if isinstance(q, dict) else tuple(round(c, 6) for c in q)
                  for q in s.points.values())
    assert (0.0, 10.0) in ends and (10.0, 0.0) in ends


def test_block_insert_is_placed(tmp_path):
    text = ("0\nSECTION\n2\nBLOCKS\n0\nBLOCK\n8\n0\n2\nB1\n70\n0\n10\n0\n20\n0\n"
            "0\nLINE\n8\n0\n10\n0\n20\n0\n11\n10\n21\n0\n0\nENDBLK\n0\nENDSEC\n"
            "0\nSECTION\n2\nENTITIES\n0\nINSERT\n8\n0\n2\nB1\n10\n100\n20\n50\n41\n2\n42\n2\n50\n90\n0\nENDSEC\n0\nEOF\n")
    p = tmp_path / "b.dxf"
    p.write_text(text)
    d, s = fresh()
    s.import_file(p)
    pts = sorted((round(x, 6), round(y, 6)) for x, y in drawn_points(s))
    assert pts == [(100.0, 50.0), (100.0, 70.0)]


def test_dxf_spline_is_a_curve_through_its_shape(tmp_path):
    # A clamped cubic: 4 control points.
    e = ("0\nSPLINE\n8\n0\n70\n8\n71\n3\n72\n8\n73\n4\n"
         "40\n0\n40\n0\n40\n0\n40\n0\n40\n1\n40\n1\n40\n1\n40\n1\n"
         "10\n0\n20\n0\n10\n10\n20\n20\n10\n20\n20\n20\n10\n30\n20\n0\n")
    p = tmp_path / "s.dxf"
    p.write_text(dxf(e))
    d, s = fresh()
    s.import_file(p)
    assert kinds(s) == ["fit_spline"]


def svg(body, attrs='width="100mm" height="100mm" viewBox="0 0 100 100"'):
    return '<?xml version="1.0"?>\n<svg xmlns="http://www.w3.org/2000/svg" %s>\n%s\n</svg>\n' % (attrs, body)


def test_svg_rect_size_and_up_is_up(tmp_path):
    p = tmp_path / "r.svg"
    p.write_text(svg('<rect x="10" y="10" width="40" height="20"/>'))
    d, s = fresh()
    s.import_file(p)
    assert kinds(s) == ["line"] * 4
    assert s.profiles()[0]["area"] == pytest.approx(800, rel=1e-6)
    # 10 from the top of a 100 tall page: y = 90 at its top edge.
    ys = sorted({round(y, 6) for _, y in drawn_points(s)})
    assert ys == [70.0, 90.0]


def test_svg_without_units_is_96_to_the_inch(tmp_path):
    p = tmp_path / "px.svg"
    p.write_text(svg('<rect x="0" y="0" width="96" height="96"/>', attrs='width="96" height="96"'))
    d, s = fresh()
    s.import_file(p)
    assert s.profiles()[0]["area"] == pytest.approx(25.4 ** 2, rel=1e-6)


def test_svg_path_commands(tmp_path):
    p = tmp_path / "p.svg"
    # A closed shape from each command: line, relative, curve, smooth, quadratic, arc.
    p.write_text(svg('<path d="M10 10 L30 10 h20 v20 c0 10 -10 10 -20 10 s-20 0 -20 -10 Q5 25 10 20 A10 10 0 0 1 10 10 Z"/>'))
    d, s = fresh()
    s.import_file(p)
    k = kinds(s)
    assert "arc" in k and "spline" in k and "line" in k
    assert len(s.profiles()) == 1


def test_svg_circle_and_ellipse_stay_what_they_are(tmp_path):
    p = tmp_path / "c.svg"
    p.write_text(svg('<circle cx="50" cy="50" r="10"/><ellipse cx="20" cy="20" rx="10" ry="5"/>'))
    d, s = fresh()
    s.import_file(p)
    assert kinds(s) == ["circle", "ellipse"]
    areas = sorted(x["area"] for x in s.profiles())
    assert areas[0] == pytest.approx(math.pi * 50, rel=1e-3)
    assert areas[1] == pytest.approx(math.pi * 100, rel=1e-6)


def test_svg_groups_and_transforms(tmp_path):
    p = tmp_path / "g.svg"
    p.write_text(svg('<g transform="translate(10 10)"><g transform="scale(2)"><circle cx="5" cy="5" r="5"/></g></g>'))
    d, s = fresh()
    s.import_file(p)
    assert s.profiles()[0]["area"] == pytest.approx(math.pi * 100, rel=1e-6)


def test_svg_defs_and_hidden_are_left_out(tmp_path):
    p = tmp_path / "h.svg"
    p.write_text(svg('<defs><circle cx="1" cy="1" r="1"/></defs><rect x="0" y="0" width="5" height="5" display="none"/><circle cx="50" cy="50" r="2"/>'))
    d, s = fresh()
    s.import_file(p)
    assert kinds(s) == ["circle"]


def test_import_at_and_scale(tmp_path):
    p = tmp_path / "box.dxf"
    p.write_text(DXF_BOX)
    d, s = fresh()
    s.import_file(p, scale=0.5, at=(100, 0))
    area = sum(x["area"] for x in s.profiles() if x["depth"] == 0)
    assert area == pytest.approx(300 - math.pi * 25 / 4, rel=1e-6)
    xs = [x for x, _ in drawn_points(s)]
    assert min(xs) == pytest.approx(100) and max(xs) == pytest.approx(120)


@pytest.mark.parametrize("ext", ["dxf", "svg"])
def test_a_sketch_round_trips(tmp_path, ext):
    d, s = fresh()
    s.rect((0, 0), (40, 30))
    s.circle((20, 15), r=5)
    s.arc((60, 0), (70, 0), (60, 10))
    s.spline((0, 50), (10, 70), (20, 50), (30, 70))
    path = tmp_path / ("out." + ext)
    s.export_file(path)
    d2, s2 = fresh()
    s2.import_file(path)
    k = kinds(s2)
    assert k.count("line") >= 4 and "circle" in k and "arc" in k
    p1 = sorted(round(x["area"], 3) for x in s.profiles())
    p2 = sorted(round(x["area"], 3) for x in s2.profiles())
    assert p1 == pytest.approx(p2, rel=1e-6)


def test_one_undo_step(tmp_path):
    p = tmp_path / "box.dxf"
    p.write_text(DXF_BOX)
    d, s = fresh()
    s.import_file(p)
    assert len(s.curves) == 5
    d.undo()
    assert len(s.curves) == 0


@pytest.mark.parametrize("name,text", [("a.dxf", "not a dxf at all\nreally\n"), ("b.svg", "not an svg"), ("c.svg", "<svg></svg>"),
                                       ("d.svg", svg('<path d="M0 0 X 5"/>')), ("e.dxf", dxf("")), ("f.txt", "x")])
def test_bad_drawings_say_so(tmp_path, name, text):
    p = tmp_path / name
    p.write_text(text)
    d, s = fresh()
    with pytest.raises(Exception) as e:
        s.import_file(p)
    assert str(e.value)
    assert len(s.curves) == 0


# ---- An entity's own coordinate system (OCS) and layers -----------------------------------------------------------
# Fusion's flat-pattern DXFs write most CIRCLE / ARC entities with extrusion direction (0, 0, -1): by DXF's
# arbitrary-axis algorithm their x is mirrored (and an arc runs the other way). Read as world coordinates, every such
# hole landed mirrored, off the outline.

DOWN = "210\n0\n220\n0\n230\n-1\n"


def pt(s, pid):
    q = s.points[pid]
    return (q["x"], q["y"]) if isinstance(q, dict) else (q[0], q[1])


def test_a_circle_drawn_upside_down_lands_mirrored(tmp_path):
    p = tmp_path / "c.dxf"
    p.write_text(dxf("0\nCIRCLE\n8\n0\n10\n10\n20\n5\n30\n0\n40\n1.5\n" + DOWN))
    d, s = fresh()
    s.import_file(p)
    (c,) = s.curves
    assert pt(s, c["center"]) == pytest.approx((-10, 5))
    assert c["radius"] == pytest.approx(1.5)


def test_an_arc_drawn_upside_down_runs_the_other_way(tmp_path):
    # In its OCS a quarter from 0 to 90 deg about the origin: seen from +Z the quarter from 90 to 180 deg. The two
    # lines (world coordinates) close it only if it lands there.
    p = tmp_path / "a.dxf"
    p.write_text(dxf("0\nARC\n8\n0\n10\n0\n20\n0\n30\n0\n40\n10\n50\n0\n51\n90\n" + DOWN,
                     "0\nLINE\n8\n0\n10\n0\n20\n0\n11\n-10\n21\n0\n",
                     "0\nLINE\n8\n0\n10\n0\n20\n0\n11\n0\n21\n10\n"))
    d, s = fresh()
    s.import_file(p)
    (prof,) = s.profiles()
    assert prof["area"] == pytest.approx(math.pi * 25, rel=1e-6)
    assert prof["at"][0] < 0 < prof["at"][1]


def test_an_lwpolyline_drawn_upside_down_keeps_its_bulges(tmp_path):
    # The slot above, in an OCS looking down: x mirrored, its half circles still bulging outwards.
    e = ("0\nLWPOLYLINE\n8\n0\n90\n4\n70\n1\n"
         "10\n0\n20\n0\n42\n0\n"
         "10\n20\n20\n0\n42\n1\n"
         "10\n20\n20\n10\n42\n0\n"
         "10\n0\n20\n10\n42\n1\n" + DOWN)
    p = tmp_path / "slot.dxf"
    p.write_text(dxf(e))
    d, s = fresh()
    s.import_file(p)
    assert kinds(s) == ["arc", "arc", "line", "line"]
    (prof,) = s.profiles()
    assert prof["area"] == pytest.approx(200 + math.pi * 25, rel=1e-6)
    xs = [x for x, _ in drawn_points(s)]
    assert max(xs) == pytest.approx(0, abs=1e-6) and min(xs) == pytest.approx(-20, abs=1e-6)


def test_a_tilted_ocs_projects_and_an_edge_on_one_is_left_out(tmp_path):
    # A circle in a plane tilted 60 deg about X: seen from +Z an ellipse half as tall. One whose plane stands edge on
    # (normal along X) has nothing to show in plan.
    c, s60 = 0.5, math.sqrt(3) / 2
    tilted = "0\nCIRCLE\n8\n0\n10\n0\n20\n0\n30\n0\n40\n10\n210\n0\n220\n%r\n230\n%r\n" % (-s60, c)
    edge_on = "0\nCIRCLE\n8\n0\n10\n50\n20\n0\n30\n0\n40\n10\n210\n1\n220\n0\n230\n0\n"
    p = tmp_path / "t.dxf"
    p.write_text(dxf(tilted, edge_on))
    d, s = fresh()
    s.import_file(p)
    (prof,) = s.profiles()
    assert prof["area"] == pytest.approx(math.pi * 100 * c, rel=2e-3)


def fusion_flat():
    """A flat pattern as Fusion writes one: the outline an LWPOLYLINE on OUTER_PROFILES, holes CIRCLEs on
    INTERIOR_PROFILES drawn looking down (x mirrored), a BEND line between two BEND_EXTENT lines."""
    out = ["0\nLWPOLYLINE\n8\nOUTER_PROFILES\n90\n4\n70\n1\n10\n0\n20\n0\n10\n100\n20\n0\n10\n100\n20\n50\n10\n0\n20\n50\n"]
    for x, y in [(20, 25), (40, 10), (40, 40), (80, 25)]:
        out.append("0\nCIRCLE\n8\nINTERIOR_PROFILES\n10\n%r\n20\n%r\n30\n0\n40\n3\n%s" % (float(-x), float(y), DOWN))
    out.append("0\nLINE\n8\nBEND\n10\n60\n20\n0\n11\n60\n21\n50\n")
    out.append("0\nLINE\n8\nBEND_EXTENT\n10\n58.5\n20\n0\n11\n58.5\n21\n50\n")
    out.append("0\nLINE\n8\nBEND_EXTENT\n10\n61.5\n20\n0\n11\n61.5\n21\n50\n")
    return dxf(*out)


def test_a_fusion_flat_pattern_is_one_plate_with_its_holes(tmp_path):
    p = tmp_path / "flat.dxf"
    p.write_text(fusion_flat())
    d, s = fresh()
    s.import_file(p, construction_layers=["bend", "Bend_Extent"])
    on = {}
    for c in s.curves:
        on.setdefault(c.get("layer"), []).append(c)
    assert sorted(on) == ["BEND", "BEND_EXTENT", "INTERIOR_PROFILES", "OUTER_PROFILES"]
    assert all(c["construction"] for c in on["BEND"] + on["BEND_EXTENT"])
    assert not any(c["construction"] for c in on["INTERIOR_PROFILES"] + on["OUTER_PROFILES"])
    # Every hole inside the outline, where the drawing has it seen from above.
    centres = sorted(tuple(round(v, 6) for v in pt(s, c["center"])) for c in on["INTERIOR_PROFILES"])
    assert centres == [(20, 25), (40, 10), (40, 40), (80, 25)]
    assert s.curves_on_layer("bend") == [c["id"] for c in on["BEND"]]
    d.sheet_rule("R", thickness=2, bend_radius=1)
    d.flange("Plate", s)
    assert not d.errors, d.errors
    (b,) = d.bodies
    assert b["volume"] == pytest.approx((5000 - 4 * math.pi * 9) * 2, rel=1e-6)


def test_import_by_layer(tmp_path):
    p = tmp_path / "flat.dxf"
    p.write_text(fusion_flat())
    assert cc.drawing_layers(p) == {"OUTER_PROFILES": 4, "INTERIOR_PROFILES": 4, "BEND": 1, "BEND_EXTENT": 2}
    d, s = fresh()
    s.import_file(p, layers=["outer_profiles", "BEND"])
    assert sorted(c["type"] for c in s.curves) == ["line"] * 5
    assert len(s.curves_on_layer("BEND")) == 1
    d2, s2 = fresh()
    s2.import_file(p, skip_layers="BEND_EXTENT")
    assert len(s2.curves) == 9
    d3, s3 = fresh()
    with pytest.raises(Exception) as e:
        s3.import_file(p, layers=["NOPE"])
    assert "OUTER_PROFILES" in str(e.value)
    assert len(s3.curves) == 0


def test_a_blocks_layer_0_entities_take_the_inserts_layer(tmp_path):
    text = ("0\nSECTION\n2\nBLOCKS\n0\nBLOCK\n8\n0\n2\nB1\n70\n0\n10\n0\n20\n0\n"
            "0\nLINE\n8\n0\n10\n0\n20\n0\n11\n10\n21\n0\n0\nLINE\n8\nOWN\n10\n0\n20\n0\n11\n0\n21\n10\n0\nENDBLK\n0\nENDSEC\n"
            "0\nSECTION\n2\nENTITIES\n0\nINSERT\n8\nPLACED\n2\nB1\n10\n100\n20\n50\n0\nENDSEC\n0\nEOF\n")
    p = tmp_path / "b.dxf"
    p.write_text(text)
    d, s = fresh()
    s.import_file(p)
    assert sorted(c["layer"] for c in s.curves) == ["OWN", "PLACED"]

"""Holes on sheet parts (findings 33): countersinks and counterbores made with d.hole survive unfold, refold and the flat
pattern, and the flat pattern's DXF draws what's cut through (INTERIOR_PROFILES) apart from the one-sided rims
(FEATURE_PROFILES on the side seen, FEATURE_PROFILES_DOWN on the far one), with Fusion's BEND / BEND_EXTENT lines."""
import math
import re

import cleancad as cc
import pytest

T, R, K = 2.0, 3.0, 0.44
SECTOR = math.pi / 4 * ((R + T) ** 2 - R ** 2)
BA = math.pi / 2 * (R + K * T)


def part():
    d = cc.Design("holes", show=False)
    d.sheet_rule("Rule", thickness=T, bend_radius=R, k_factor=K)
    s = d.sketch("sk", "XY")
    s.rect((0, 0), (100, 50))
    d.flange("Base", s)
    d.flange("F", edges=d.edges("Body1").parallel("Y").max("Z").max("X").first, height=30)
    top = d.faces("Body1").normal("+Z").min("Z").first      # (not the wall's top end)
    d.hole("Csk", face=top, at=[(50, 25, T)], type="countersink", diameter=3.4, csink_diameter=6.5, csink_angle=90, extent="all")
    bottom = d.faces("Body1").normal("-Z").min("Z").first
    d.hole("Cb", face=bottom, at=[(20, 25, 0)], type="counterbore", diameter=3.4, cbore_diameter=6.4, cbore_depth=1, extent="all")
    wall = d.faces("Body1").normal("+X").max("X").first
    d.hole("W", face=wall, at=[(100 + R + T, 25, 20)], diameter=4, extent="all")
    assert not d.errors, d.errors
    return d


def body(d, name):
    return next(b for b in d.bodies if b["name"] == name)


def kinds(d, name):
    return sorted(f["type"] for f in d.topology(name)["faces"])


def test_a_countersink_and_a_counterbore_on_a_sheet():
    d = part()
    types = kinds(d, "Body1")
    assert types.count("cone") == 1
    assert len(d.faces("Body1").type("cylinder").radius(3.2)) == 1       # the counterbore
    assert d.sheet_info("Body1")["thickness"] == pytest.approx(T)


def test_the_flat_pattern_keeps_them():
    d = part()
    folded = body(d, "Body1")["volume"]
    d.flat_pattern("Flat")
    assert not d.errors, d.errors
    flat = body(d, "Body2")
    # Only the bend changes: its sector becomes the allowance's strip.
    assert flat["volume"] == pytest.approx(folded - (SECTOR - BA * T) * 50, rel=1e-7)
    assert kinds(d, "Body2").count("cone") == 1
    assert len(d.faces("Body2").type("cylinder").radius(3.2)) == 1
    assert len(d.faces("Body2").type("cylinder").radius(2)) == 1        # the wall's hole, now flat
    cone = d.faces("Body2").type("cone").first
    assert cone.c[0] == pytest.approx(50, abs=1e-6) and cone.c[1] == pytest.approx(25, abs=1e-6)


def test_unfold_and_refold_keep_them():
    d = part()
    folded = body(d, "Body1")["volume"]
    d.unfold("U")
    assert not d.errors, d.errors
    assert body(d, "Body1")["volume"] == pytest.approx(folded - (SECTOR - BA * T) * 50, rel=1e-7)
    assert kinds(d, "Body1").count("cone") == 1
    # A countersink cut while it's flat goes back with the refold.
    top = d.faces("Body1").normal("+Z").min("Z").first
    d.hole("Csk2", face=top, at=[(80, 10, T)], type="countersink", diameter=3.4, csink_diameter=6.5, csink_angle=90, extent="all")
    assert not d.errors, d.errors
    d.refold("RF")
    assert not d.errors, d.errors
    assert kinds(d, "Body1").count("cone") == 2
    cones = d.faces("Body1").type("cone")
    assert sorted(round(c.c[0]) for c in cones) == [50, 80]


def layers_of(path):
    text = open(path).read()
    out = {}
    for m in re.finditer(r"0\n(CIRCLE|LINE|ARC)\n8\n(\w+)\n", text):
        out.setdefault(m.group(2), []).append(m.group(1))
    circles = [(m.group(1), float(m.group(2)), float(m.group(3)), float(m.group(4)))
               for m in re.finditer(r"0\nCIRCLE\n8\n(\w+)\n10\n([-\d.e]+)\n20\n([-\d.e]+)\n30\n0\n40\n([-\d.e]+)", text)]
    return out, circles, text


def test_the_dxf_draws_the_through_cut_and_the_rims_apart(tmp_path):
    d = part()
    d.flat_pattern("Flat")
    p = tmp_path / "flat.dxf"
    d.export_flat(str(p), "Body2")
    layers, circles, text = layers_of(p)
    assert set(layers) == {"OUTER_PROFILES", "INTERIOR_PROFILES", "BEND", "BEND_EXTENT", "FEATURE_PROFILES", "FEATURE_PROFILES_DOWN"}
    through = sorted(round(c[3], 3) for c in circles if c[0] == "INTERIOR_PROFILES")
    assert through == [1.7, 1.7, 2.0]                                    # the drill sizes, not the rims
    # Seen from above (a plan view of the flat lying on the ground): the countersink opens on the top, the side seen.
    up = [c for c in circles if c[0] == "FEATURE_PROFILES"]
    down = [c for c in circles if c[0] == "FEATURE_PROFILES_DOWN"]
    assert [round(c[3], 3) for c in up] == [3.25] and (up[0][1], up[0][2]) == pytest.approx((50, 25), abs=1e-6)
    assert [round(c[3], 3) for c in down] == [3.2] and (down[0][1], down[0][2]) == pytest.approx((20, 25), abs=1e-6)
    # The bend's centre line between the lines where it starts and ends, the allowance apart.
    xs = sorted(float(x) for x in re.findall(r"0\nLINE\n8\nBEND_EXTENT\n10\n([-\d.e]+)\n", text))
    assert xs == pytest.approx([100, 100 + BA], abs=1e-6)
    bend = float(re.search(r"0\nLINE\n8\nBEND\n10\n([-\d.e]+)\n", text).group(1))
    assert bend == pytest.approx(100 + BA / 2, abs=1e-6)
    assert cc.drawing_layers(str(p))["INTERIOR_PROFILES"] == 3


def test_the_dxf_comes_back_as_the_flat_part(tmp_path):
    d = part()
    d.flat_pattern("Flat")
    p = tmp_path / "flat.dxf"
    d.export_flat(str(p), "Body2")
    e = cc.Design("back", show=False)
    e.sheet_rule("Rule", thickness=T, bend_radius=R, k_factor=K)
    s = e.sketch("dxf", "XY")
    s.import_file(str(p), layers=["OUTER_PROFILES", "INTERIOR_PROFILES"])
    e.flange("Plate", s)
    assert not e.errors, e.errors
    through = (100 + BA + 30) * 50 - 2 * math.pi * 1.7 ** 2 - math.pi * 2 ** 2
    assert e.bodies[0]["volume"] == pytest.approx(through * T, rel=1e-6)


def test_arcs_go_out_as_arcs(tmp_path):
    d = cc.Design("arcs", show=False)
    d.sheet_rule("Rule", thickness=T, bend_radius=R, k_factor=K)
    s = d.sketch("sk", "XY")
    lines = s.rect((0, 0), (60, 40))
    s.fillet(lines[0].p1, "5 mm")
    s.slot((20, 20), (40, 20), width="6 mm")
    d.flange("Base", s)
    d.flat_pattern("Flat")
    p = tmp_path / "arcs.dxf"
    d.export_flat(str(p), "Body2")
    layers, _, _ = layers_of(p)
    assert layers["OUTER_PROFILES"].count("ARC") == 1
    assert layers["INTERIOR_PROFILES"].count("ARC") == 2
    e = cc.Design("back", show=False)
    e.sheet_rule("Rule", thickness=T, bend_radius=R, k_factor=K)
    t = e.sketch("dxf", "XY")
    t.import_file(str(p))
    e.flange("Plate", t)
    assert e.bodies[0]["volume"] == pytest.approx(body(d, "Body2")["volume"], rel=1e-6)


@pytest.mark.parametrize("plane, flip", [("XZ", False), ("XZ", True), ("YZ", True), ("XY", True)])
def test_a_flat_pattern_of_plates_any_way_round(plane, flip):
    # Each flat stretch laid flat as the part's material through it: the outline of a face found as the wire round the others
    # (OCCT's OuterWire handed back a hole on some faces, and the Rear Bulkhead's flat pattern came out a quarter of the part).
    d = cc.Design("plates", show=False)
    d.sheet_rule("Rule", thickness=T, bend_radius=R, k_factor=K)
    s = d.sketch("sk", plane)
    s.rect((0, 0), (80, 40))
    s.circle((20, 20), d=12)
    s.slot((45, 10), (45, 30), width="6 mm")
    s.circle((70, 30), d=3.2)
    d.flange("Base", s, flip=flip)
    big = max((f for f in d.faces("Body1").type("plane")), key=lambda f: f.get("size", 0))
    edge = next(e for e in d.edges(big["body"]).of(big) if abs(e.get("size", 0) - 40) < 1e-6)
    d.flange("F", edges=edge, height=15)
    assert not d.errors, d.errors
    folded = body(d, "Body1")["volume"]
    d.flat_pattern("Flat")
    assert not d.errors, d.errors
    assert body(d, "Body2")["volume"] == pytest.approx(folded - (SECTOR - BA * T) * 40, rel=1e-6)

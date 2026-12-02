"""Features that take a face's outer wire (cc::kernel::outerWire: the wire round the others, not OCCT's BRepTools::OuterWire,
which keeps a face's first wire unless a later one's parameter box holds it, and so can hand back a hole): untrim, sketch
profiles with holes, the end cap, a loft through holed sections; on faces every way round."""
import math
import os

import cleancad as cc
import pytest

HERE = os.path.dirname(__file__)


def test_untrim_of_a_face_whose_first_wire_is_its_window():
    # tests/parts/window_face.brep (tests/test_outer_wire.cpp writes it): a quarter of a tube's wall, r 10, 20 tall, a window
    # 0.4 rad x 4 in it whose parameters are a turn on, the window the face's first wire. OCCT's OuterWire says the window.
    d = cc.Design("w", show=False)
    d.import_file(os.path.join(HERE, "..", "parts", "window_face.brep"))
    assert not d.errors, d.errors
    b = d.bodies[0]
    quarter = math.pi / 2 * 10 * 20
    assert b["area"] == pytest.approx(quarter - 10 * 0.4 * 4, rel=1e-4)
    d.untrim("U", [d.faces(b["id"]).first], mode="holes")
    assert not d.errors, d.errors
    # Its window filled: the quarter whole (from OCCT's outer wire it had been the window's patch, 16 mm²).
    assert d.bodies[0]["area"] == pytest.approx(quarter, rel=1e-4)


@pytest.mark.parametrize("plane, flip", [("XY", False), ("XY", True), ("XZ", False), ("XZ", True), ("YZ", False), ("YZ", True)])
def test_a_ring_profile_with_a_line_dangling_in_it(plane, flip):
    # A region with a curve inside it (cleanFace: its outer wire kept, the dangling edge left out) and a hole (depth).
    d = cc.Design("r", show=False)
    s = d.sketch("s", plane)
    s.rect((-20, -10), (20, 10))
    s.circle((8, 0), d=6)
    s.line((-15, -5), (-10, 5))
    d.extrude("E", s, 3, flip=flip)
    assert not d.errors, d.errors
    assert d.bodies[0]["volume"] == pytest.approx((40 * 20 - math.pi * 9) * 3, rel=1e-6)


@pytest.mark.parametrize("plane, flip", [("XY", False), ("XZ", True), ("YZ", True)])
def test_untrim_of_a_holed_face_any_way_round(plane, flip):
    d = cc.Design("s", show=False)
    s = d.sketch("sk", plane)
    s.rect((-20, -20), (20, 20))
    s.circle((0, 0), d="10 mm")
    d.extrude("E", s, 1, flip=flip)
    biggest = max(d.faces("Body1").type("plane"), key=lambda f: d.measure(f)["area"])
    d.surface_offset("O", [biggest], 5)
    assert not d.errors, d.errors
    a = d.bodies[1]["area"]
    d.untrim("U", [d.faces(d.bodies[1]["name"]).first])
    assert not d.errors, d.errors
    assert d.bodies[1]["area"] == pytest.approx(a + math.pi * 25, rel=1e-3)


@pytest.mark.parametrize("end", ["-X", "+X"])
def test_an_end_cap_closes_a_tube_either_end(end):
    d = cc.Design("f", show=False)
    s = d.sketch("s", "XY")
    l = s.line((0, 0), (200, 0))
    d.structural_member("M", [s.ref(l)], "square_tube", width=40, thickness=3)
    assert not d.errors, d.errors
    face = d.faces("Body1").normal(end).first
    d.end_cap("Cap", face, thickness=4)
    assert not d.errors, d.errors
    assert d.bodies[-1]["volume"] == pytest.approx(40 * 40 * 4, rel=1e-6)


def test_a_loft_through_holed_sections():
    d = cc.Design("l", show=False)
    a = d.sketch("a", "XY")
    a.rect((-20, -20), (20, 20))
    a.circle((0, 0), d=10)
    d.plane("P", base="XY", offset=30)
    b = d.sketch("b", "P")
    b.rect((-15, -15), (15, 15))
    b.circle((0, 0), d=10)
    d.loft("L", [a, b])
    assert not d.errors, d.errors
    # A frustum of a square 40 -> 30 over 30 (h/3 (A1 + A2 + sqrt(A1 A2))), less the bore of 10 through it.
    frustum = 30 / 3 * (1600 + 900 + math.sqrt(1600 * 900))
    assert d.bodies[0]["volume"] == pytest.approx(frustum - math.pi * 25 * 30, rel=1e-4)

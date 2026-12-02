"""Bodies' bounding boxes are as tight as their geometry (cc/kernel/Bounds.h): not grown by a B-spline face's poles or
by tolerances, and a curved face's bulge past its edges is found on the face itself."""
import math

import pytest

import cleancad as cc
from test_knife_edge import capstan


def box_of(d, body=None):
    b = d.bodies[0] if body is None else [x for x in d.bodies if x["id"] == body][0]
    return b["bbox"]


def assert_box(got, lo, hi, tol=1e-4):
    assert got[0] == pytest.approx(lo, abs=tol) and got[1] == pytest.approx(hi, abs=tol), got


def test_capstan_after_its_coil_cut_and_fillet():
    d, b, knife = capstan()
    assert_box(box_of(d, b), [-3, -3, 0], [3, 3, 6.5])
    assert_box(d.measure(b)["bbox"], [-3, -3, 0], [3, 3, 6.5])
    d.fillet("Fillet1", knife, "0.10 mm")
    b = d.bodies[0]["id"]
    assert_box(box_of(d, b), [-3, -3, 0], [3, 3, 6.5])
    assert_box(d.measure(b)["bbox"], [-3, -3, 0], [3, 3, 6.5])


def test_filleted_box_is_exact():
    d = cc.Design("box", show=False)
    s = d.sketch("sk", "XY")
    s.rect((0, 0), (20, 10))
    d.extrude("E", s, 10)
    d.fillet("F", d.edges(), "2 mm")
    assert d.errors == {}
    assert_box(box_of(d), [0, 0, 0], [20, 10, 10], 1e-7)
    assert_box(d.measure(d.bodies[0]["id"])["bbox"], [0, 0, 0], [20, 10, 10], 1e-7)


def test_a_face_bulging_past_its_edges():
    """A sphere's and a torus's extremes are inside their faces, not on any edge: found there."""
    d = cc.Design("ball", show=False)
    s = d.sketch("sk", "XZ")
    s.arc((0, 0), (0, -5), (0, 5))
    s.line((0, -5), (0, 5))
    d.revolve("R", s, "Z")
    assert_box(box_of(d), [-5, -5, -5], [5, 5, 5], 1e-7)
    t = cc.Design("ring", show=False)
    t.torus("T", diameter="20 mm", section="4 mm")
    assert_box(box_of(t), [-12, -12, -2], [12, 12, 2], 1e-7)
    # A quarter of it: the bulge on the outside is between its edges.
    t.split_body("S", [t.bodies[0]["id"]], "XZ")
    upper = [b for b in t.bodies if b["bbox"][1][1] > 1][0]
    assert_box(upper["bbox"], [-12, 0, -2], [12, 12, 2], 1e-7)


def test_a_spline_bulge():
    """An extrude of a spline profile: its side is a surface of extrusion (its bulge on its top and bottom edges), its
    caps planes; a loft between circles of different sizes bulges nowhere past its rims."""
    d = cc.Design("spl", show=False)
    s = d.sketch("sk", "XY")
    s.spline((0, 0), (10, 8), (20, 6), (30, 0))
    s.line((30, 0), (0, 0))
    d.extrude("E", s, 4)
    assert d.errors == {}
    lo, hi = box_of(d)
    assert lo[2] == pytest.approx(0, abs=1e-7) and hi[2] == pytest.approx(4, abs=1e-7)
    assert lo[0] == pytest.approx(0, abs=1e-7) and hi[0] == pytest.approx(30, abs=1e-7)
    assert lo[1] == pytest.approx(0, abs=1e-7)
    # The spline's top: the cubic's own maximum (B(t) of poles 0, 8, 6, 0 at t = 0.5...: 3 t (1-t)^2 8 + 3 t^2 (1-t) 6).
    top = max(3 * t * (1 - t) ** 2 * 8 + 3 * t * t * (1 - t) * 6 for t in (i / 100000 for i in range(100001)))
    assert hi[1] == pytest.approx(top, abs=1e-6)


def test_timing_on_the_capstan_is_quick():
    import time
    d, b, knife = capstan()
    d.fillet("Fillet1", knife, "0.10 mm")
    t = time.time()
    d.bodies
    first = time.time() - t
    t = time.time()
    d.bodies
    again = time.time() - t
    print("bodies: %.3f s, again %.3f s" % (first, again))
    assert first < 5

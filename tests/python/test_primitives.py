"""Box, Cylinder, Sphere, Torus, Coil, Pipe, Emboss, Align, Silhouette Split and Base Feature, by what they build."""
import math

import cleancad as cc
import pytest


def design():
    return cc.Design("p", show=False)


def bbox(b):
    return b["bbox"][0], b["bbox"][1]


def test_box_is_centred_on_its_plane():
    d = design()
    d.box("B", 40, 30, 10)
    assert not d.errors
    b = d.bodies[0]
    assert b["volume"] == pytest.approx(12000)
    lo, hi = bbox(b)
    assert lo == pytest.approx([-20, -15, 0], abs=1e-5) and hi == pytest.approx([20, 15, 10], abs=1e-5)


def test_cylinder_and_expressions_follow_a_parameter():
    d = design()
    d.param("w", "20 mm")
    d.cylinder("C", "w", "w * 2")
    assert d.bodies[0]["volume"] == pytest.approx(math.pi * 100 * 40, rel=1e-6)
    d.set(w="10 mm")
    assert d.bodies[0]["volume"] == pytest.approx(math.pi * 25 * 20, rel=1e-6)


def test_sphere():
    d = design()
    d.sphere("S", 20, center=(5, 5))
    b = d.bodies[0]
    assert b["volume"] == pytest.approx(4 / 3 * math.pi * 1000, rel=1e-5)
    lo, hi = bbox(b)
    assert lo[0] == pytest.approx(-5) and hi[2] == pytest.approx(10)


def test_torus():
    d = design()
    d.torus("T", 40, 10)
    assert d.bodies[0]["volume"] == pytest.approx(2 * math.pi ** 2 * 20 * 25, rel=1e-5)
    d.torus("T2", 10, 10)
    assert "section" in str(d.errors)


def test_on_another_plane():
    d = design()
    d.plane("P", base="XY", offset="50 mm")
    d.box("B", 10, 10, 10, plane="P")
    lo, _ = bbox(d.bodies[0])
    assert lo[2] == pytest.approx(50)
    s = d.cylinder("C", 5, 20, plane="XZ")
    assert not d.errors


def test_joins_and_cuts_like_an_extrude():
    d = design()
    d.box("B", 40, 40, 10)
    v = d.bodies[0]["volume"]
    d.cylinder("Hole", 10, 10, op="cut")
    assert d.bodies[0]["volume"] == pytest.approx(v - math.pi * 25 * 10, rel=1e-5)
    assert len(d.bodies) == 1
    d.box("Top", 10, 10, 30, op="join")
    assert len(d.bodies) == 1


def test_coil_volume_is_its_length_times_section():
    d = design()
    d.coil("Spring", 30, 6, 4, 2)
    assert not d.errors, d.errors
    b = d.bodies[0]
    length = 4 * math.hypot(math.pi * 30, 6)
    assert b["volume"] == pytest.approx(length * math.pi, rel=0.02)
    lo, hi = bbox(b)
    assert 26 - 0.5 < hi[2] - lo[2] < 26 + 2.5  # (a swept surface's box runs a little loose)
    d.coil("Bad", 30, 1, 4, 2)
    assert "pitch" in str(d.errors)


def test_left_handed_coil_differs_only_in_hand():
    a = design()
    a.coil("A", 30, 6, 2, 2)
    b = design()
    b.coil("B", 30, 6, 2, 2, left_handed=True)
    assert a.bodies[0]["volume"] == pytest.approx(b.bodies[0]["volume"], rel=1e-3)
    assert not a.errors and not b.errors


def path_sketch(d):
    s = d.sketch("path", "XZ")
    a = s.line((0, 0), (0, 30))
    b = s.line(a.p1, (30, 30))
    return s, a, b


def test_pipe_solid_and_hollow():
    d = design()
    s, a, b = path_sketch(d)
    d.pipe("P", [s.ref(a), s.ref(b)], 10)
    assert not d.errors, d.errors
    solid = d.bodies[0]["volume"]
    # Two 30 mm legs; the round corner adds about as much as the overlap takes.
    assert solid == pytest.approx(math.pi * 25 * 60, rel=0.06)
    d2 = design()
    s2, a2, b2 = path_sketch(d2)
    d2.pipe("H", [s2.ref(a2), s2.ref(b2)], 10, wall=2)
    assert not d2.errors, d2.errors
    assert d2.bodies[0]["volume"] == pytest.approx(solid * (1 - 36 / 100), rel=0.03)
    d2.pipe("Bad", [s2.ref(a2)], 10, wall=6)
    assert "wall" in str(d2.errors)


def test_emboss_on_a_flat_face_and_deboss():
    d = design()
    d.box("B", 40, 40, 10)
    s = d.sketch("t", "XY")
    s.rect((-5, -5), (5, 5))
    top = d.faces().normal("+Z").max("Z").first
    v = d.bodies[0]["volume"]
    d.emboss("E", s, top, "2 mm")
    assert not d.errors, d.errors
    assert d.bodies[0]["volume"] == pytest.approx(v + 200, rel=1e-5)
    d.undo()
    d.emboss("D", s, d.faces().normal("+Z").max("Z").first, "2 mm", mode="deboss")
    assert not d.errors, d.errors
    assert d.bodies[0]["volume"] == pytest.approx(v - 200, rel=1e-5)


def test_emboss_wraps_a_curved_face():
    d = design()
    d.cylinder("C", 40, 40)
    s = d.sketch("t", "XZ")
    s.rect((-5, 15), (5, 25))
    round_face = d.faces().type("cylinder").first
    v = d.bodies[0]["volume"]
    d.emboss("E", s, round_face, "1 mm")
    assert not d.errors, d.errors
    added = d.bodies[0]["volume"] - v
    # About 10 x 10 x 1, a little more where the wall curves away.
    assert 90 < added < 125


def test_emboss_missing_the_face_says_so():
    d = design()
    d.box("B", 10, 10, 10)
    s = d.sketch("t", "XY")
    s.rect((100, 100), (110, 110))
    d.emboss("E", s, d.faces().normal("+Z").max("Z").first, "1 mm")
    assert d.errors and "reach" in str(d.errors)


def test_align_faces_meet():
    d = design()
    d.box("A", 10, 10, 10)
    d.box("B", 10, 10, 10, center=(50, 0))
    b = d.bodies[1]["id"]
    bottom = d.faces(d.bodies[1]["name"]).normal("-Z").first
    top = d.faces(d.bodies[0]["name"]).normal("+Z").first
    d.align("Al", [b], bottom, top)
    assert not d.errors, d.errors
    lo, hi = bbox(d.bodies[1])
    assert lo[2] == pytest.approx(10)
    assert lo[0] == pytest.approx(-5)


def test_align_flip_and_copy():
    d = design()
    d.box("A", 10, 10, 10)
    d.box("B", 10, 10, 20, center=(50, 0))
    top_b = d.faces(d.bodies[1]["name"]).normal("+Z").first
    top_a = d.faces(d.bodies[0]["name"]).normal("+Z").first
    d.align("Al", [d.bodies[1]["id"]], top_b, top_a, flip=True, copy=True)
    assert not d.errors, d.errors
    assert len(d.bodies) == 3
    lo, hi = bbox(d.bodies[2])
    assert hi[2] == pytest.approx(10)  # top on top: same way up
    assert bbox(d.bodies[1])[0][0] == pytest.approx(45)  # the original stayed


def test_align_axes_and_points():
    d = design()
    d.cylinder("A", 10, 10)
    d.cylinder("B", 10, 10, center=(30, 20))
    a = d.faces(d.bodies[0]["name"]).type("cylinder").first
    b = d.faces(d.bodies[1]["name"]).type("cylinder").first
    d.align("Al", [d.bodies[1]["id"]], b, a)
    assert not d.errors, d.errors
    lo, hi = bbox(d.bodies[1])
    assert (lo[0] + hi[0]) / 2 == pytest.approx(0, abs=1e-6)
    d2 = design()
    d2.box("A", 10, 10, 10)
    d2.box("B", 10, 10, 10, center=(30, 0))
    d2.align("Al", [d2.bodies[1]["id"]], (30, 0, 0), (0, 0, 20))
    assert not d2.errors, d2.errors
    assert bbox(d2.bodies[1])[0][2] == pytest.approx(20)


def test_align_kinds_must_match():
    d = design()
    d.box("A", 10, 10, 10)
    d.box("B", 10, 10, 10, center=(30, 0))
    d.align("Al", [d.bodies[1]["id"]], d.faces(d.bodies[1]["name"]).normal("+Z").first, (0, 0, 0))
    assert d.errors


def test_silhouette_split_a_sphere_in_two():
    d = design()
    d.sphere("S", 20)
    v = d.bodies[0]["volume"]
    d.silhouette_split("SS", direction="Z")
    assert not d.errors, d.errors
    assert len(d.bodies) == 2
    assert sum(b["volume"] for b in d.bodies) == pytest.approx(v, rel=1e-3)
    assert d.bodies[0]["volume"] == pytest.approx(v / 2, rel=0.05)


def test_silhouette_split_a_cylinder_lengthways():
    d = design()
    d.cylinder("C", 20, 40)
    v = d.bodies[0]["volume"]
    d.silhouette_split("SS", direction="X")
    assert not d.errors, d.errors
    assert len(d.bodies) == 2
    assert sum(b["volume"] for b in d.bodies) == pytest.approx(v, rel=1e-3)


def test_base_feature_freezes_bodies():
    d = design()
    d.box("B", 40, 40, 10)
    d.fillet("F", d.edges().parallel("Z").max("X"), "2 mm")
    v, faces = d.bodies[0]["volume"], d.bodies[0]["faces"]
    d.base_feature("Frozen", [d.bodies[0]["id"]])
    assert not d.errors, d.errors
    assert len(d.bodies) == 1
    assert d.bodies[0]["volume"] == pytest.approx(v)
    assert d.bodies[0]["faces"] == faces
    assert d.timeline()[-2][1] == "base_feature"
    # An upstream edit no longer reaches it.
    d.undo()
    assert d.timeline()[-1][1] == "fillet"


def test_undo_removes_a_primitive():
    d = design()
    d.box("B", 10, 10, 10)
    d.undo()
    assert d.bodies == []
    d.redo()
    assert len(d.bodies) == 1


def test_bad_sizes_refuse():
    d = design()
    for bad in [lambda: d.box("B", 0, 10, 10), lambda: d.cylinder("C", -5, 10), lambda: d.sphere("S", 0)]:
        try:
            bad()
        except Exception:
            pass
    assert d.errors or d.bodies == []
    assert d.bodies == []

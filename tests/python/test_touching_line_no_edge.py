# A line that ends on a profile's outline from outside (touching it, not crossing) split that curve, and the extrude made
# two faces of one wall, an edge down it where the line touched. The outline's pieces of one curve are joined again
# (Sketch.cpp joinSplitPieces).
import pytest

import cleancad as cc


def walls(d, b):
    return [f for f in d.faces(b) if abs(f["dir"][2]) < 1e-9]


def test_a_line_touching_a_rectangle_from_outside_leaves_one_wall():
    d = cc.Design("touch1")
    s = d.sketch("s", "XY")
    s.rect((0, 0), (40, 20))
    top = [c for c in s.curves if c["type"] == "line" and abs(s.points[c["p0"]][1] - 20) < 1e-9
           and abs(s.points[c["p1"]][1] - 20) < 1e-9][0]
    l = s.line((15, 35), (15, 20))
    s.coincident(l.p1, top["id"])
    d.extrude("E", s, 10, profiles=[(20, 10)])
    b = d.bodies[0]
    assert b["faces"] == 6, [f["type"] for f in d.faces(b["id"])]
    assert len(walls(d, b["id"])) == 4


def test_a_line_touching_an_arc_from_outside_leaves_one_round_face():
    
    d = cc.Design("touch2")
    s = d.sketch("s", "XY")
    s.line((0, 0), (60, 0))
    s.arc((0, 0), (60, 0), (0, 60))
    s.line((0, 60), (0, 0))
    import math
    a = math.radians(50)
    l = s.line((60 * math.cos(a), 80), (60 * math.cos(a), 60 * math.sin(a)))
    arc = [c for c in s.curves if c["type"] == "arc"][0]
    s.coincident(l.p1, arc["id"])
    d.extrude("E", s, 10, profiles=[(10, 10)])
    b = d.bodies[0]
    cyl = [f for f in d.faces(b["id"]) if f["type"] == "cylinder"]
    assert len(cyl) == 1, cyl
    assert b["faces"] == 5


def test_the_named_wall_survives_an_edit():
    # The joined wall is still the top line's face: a fillet on its edge follows an upstream change.
    d = cc.Design("touch4")
    d.param("w", "40 mm")
    s = d.sketch("s", "XY")
    s.rect((0, 0), ("w", 20))
    top = [c for c in s.curves if c["type"] == "line" and abs(s.points[c["p0"]][1] - 20) < 1e-9
           and abs(s.points[c["p1"]][1] - 20) < 1e-9][0]
    l = s.line((15, 35), (15, 20))
    s.coincident(l.p1, top["id"])
    d.extrude("E", s, 10, profiles=[(20, 10)])
    face = d.faces().normal("+Y").first
    d.fillet("F", d.edges().of(face).max("Z"), "2 mm")
    assert not d.errors, d.errors
    d.set(w="50 mm")
    assert not d.errors, d.errors

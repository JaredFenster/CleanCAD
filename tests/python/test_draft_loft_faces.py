"""Draft refuses a body that passes through itself; loft takes a body's face as a section."""
import math

import cleancad as cc


def pocket():
    # A 40 x 40 x 20 block with a 30 x 30 pocket 15 deep: walls 5 thick, 15 tall.
    d = cc.Design("pocket")
    s = d.sketch("b", "XY")
    s.rect_center((0, 0), "40 mm", "40 mm")
    d.extrude("blk", s, "20 mm")
    top = d.sketch("t", d.faces().normal("+Z").max("Z").first)
    top.rect_center((0, 0), "30 mm", "30 mm")
    d.extrude("pk", top, "-15 mm", op="cut")
    return d


def walls(d):
    floor = d.faces().normal("+Z").where(lambda f: abs(f["c"][2] - 5) < 1e-6).first
    inner = d.faces().where(lambda f: f["type"] == "plane" and abs(f["dir"][2]) < 1e-6 and
                            max(abs(f["c"][0]), abs(f["c"][1])) < 15 + 1e-6)
    return floor, inner


def test_draft_small_angle_ok():
    d = pocket()
    floor, inner = walls(d)
    assert len(inner) == 4
    d.draft("DR", inner, floor, "5 deg")
    assert "DR" not in d.errors


def test_draft_through_the_wall_errors():
    # Past atan(5 / 15) = 18.4 deg one way, the inner walls come out through the outer ones.
    bad = []
    for a in ("30 deg", "-30 deg"):
        d = pocket()
        floor, inner = walls(d)
        d.draft("DR", inner, floor, a)
        if "DR" in d.errors:
            bad.append(a)
            assert any("through itself" in m for m in d.errors["DR"])
    assert len(bad) == 1


def test_loft_from_a_face():
    # A 20 x 20 block's top face lofted to a 10 x 10 square 10 above: a frustum, joined.
    d = cc.Design("lf")
    s = d.sketch("b", "XY")
    s.rect_center((0, 0), "20 mm", "20 mm")
    d.extrude("blk", s, "10 mm")
    d.plane("P", base="XY", offset="20 mm")
    s2 = d.sketch("t", "P")
    s2.rect_center((0, 0), "10 mm", "10 mm")
    top = d.faces().normal("+Z").max("Z").first
    d.loft("L", [top, s2], op="join")
    assert "L" not in d.errors, d.errors
    frustum = 10 / 3 * (400 + 100 + math.sqrt(400 * 100))
    assert len(d.bodies) == 1
    assert abs(d.bodies[0]["volume"] - (4000 + frustum)) < 1

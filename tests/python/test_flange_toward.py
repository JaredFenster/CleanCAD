"""Sheet metal with a direction: toward= says where a flange (plate or wall) or a bend goes, worked out before the op, so a
script doesn't try a flip, read the box, undo and try again (each a rebuild of the part)."""

import pytest

import cleancad as cc


def plate(name):
    d = cc.Design(name, show=False)
    d.sheet_rule("Rule", thickness="2 mm", bend_radius="1 mm", k_factor=0.44)
    s = d.sketch("base", "XY")
    s.rect((0, 0), (40, 30))
    return d, s


def bbox(d, body=None):
    b = d.bodies[0] if body is None else next(x for x in d.bodies if x["id"] == body)
    return b["bbox"]


def test_a_plate_goes_toward_the_side_asked():
    d, s = plate("toward plate up")
    d.flange("Base", s, toward="+Z")
    lo, hi = bbox(d)
    assert lo[2] == pytest.approx(0, abs=1e-6) and hi[2] == pytest.approx(2, abs=1e-6)
    d2, s2 = plate("toward plate down")
    d2.flange("Base", s2, toward="-Z")
    lo, hi = bbox(d2)
    assert lo[2] == pytest.approx(-2, abs=1e-6) and hi[2] == pytest.approx(0, abs=1e-6)
    # A place: the side it's on.
    d3, s3 = plate("toward plate point")
    d3.flange("Base", s3, toward={"point": (10, 10, -50)})
    assert bbox(d3)[0][2] == pytest.approx(-2, abs=1e-6)


def test_a_wall_stands_up_toward_the_side_asked():
    for want, sign in (("+Z", 1), ("-Z", -1)):
        d, s = plate("toward wall " + want)
        d.flange("Base", s)                               # (the plate: z 0..2)
        edge = d.edges().parallel("X").min("Y").max("Z").first   # its near edge, on top
        d.flange("Wall", edges=[edge], height="20 mm", toward=want)
        assert not d.errors, d.errors
        box = bbox(d)
        if sign > 0:
            assert box[1][2] > 15, box                       # up past the plate's top
        else:
            assert box[0][2] < -15, box                      # down under its bottom
    # The same with the bottom edge: the sheet face found from the edge, whichever edge of the end is picked.
    d, s = plate("toward wall bottom edge")
    d.flange("Base", s)
    edge = d.edges().parallel("X").min("Y").min("Z").first
    d.flange("Wall", edges=[edge], height="20 mm", toward="+Z")
    assert bbox(d)[1][2] > 15 and not d.errors


def test_toward_with_flip_or_square_is_refused():
    d, s = plate("toward refused")
    with pytest.raises(ValueError, match="flip= or toward="):
        d.flange("Base", s, flip=True, toward="+Z")
    with pytest.raises(ValueError, match="square"):
        d.flange("Base", s, toward="+X")
    assert not any(r[0] == "Base" for r in d.timeline())


def test_a_bend_goes_toward_the_side_asked():
    for want, sign in (("+Z", 1), ("-Z", -1)):
        d, s = plate("toward bend " + want)
        d.flange("Base", s)
        top = d.faces().normal("+Z").max("Z").first
        k = d.sketch("bendline", top)
        line = k.line(k.to_sketch((20, -5, 2)), k.to_sketch((20, 40, 2)))
        d.sheet_bend("Bend", top, [k.ref(line)], angle="90 deg", toward=want)
        assert not d.errors, d.errors
        box = bbox(d)
        if sign > 0:
            assert box[1][2] > 10, box
        else:
            assert box[0][2] < -10, box

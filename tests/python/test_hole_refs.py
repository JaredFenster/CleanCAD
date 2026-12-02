"""A hole held at distances from reference edges (SolidCraft's), and Intersect with only some faces."""

import pytest

import cleancad as cc


def block():
    d = cc.Design("holerefs", show=False)
    s = d.sketch("s", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("blk", s, "20 mm")
    return d


def top_edges(d):
    along_x = [e for e in d.edges().parallel("X").max("Z") if abs(e["c"][1]) < 1e-6][0]   # y = 0, z = 20
    along_y = [e for e in d.edges().parallel("Y").max("Z") if abs(e["c"][0]) < 1e-6][0]   # x = 0
    return along_x, along_y


def wall(d, name="H"):
    walls = [f for f in d.faces().type("cylinder")]
    assert walls, "no hole wall"
    return d.measure(walls[0])["centroid"]


def test_hole_at_two_reference_distances():
    d = block()
    ex, ey = top_edges(d)
    top = d.faces().normal("+Z").max("Z").first
    d.hole("H", face=top, at=[(10, 10, 20)], diameter="4 mm", depth="5 mm", references=[(ex, "8 mm"), (ey, "12 mm")])
    assert d.errors == {}
    c = wall(d)
    assert c[0] == pytest.approx(12, abs=1e-6) and c[1] == pytest.approx(8, abs=1e-6)
    # Stored as persistent references, the distances dimensions (parameters) that drive it.
    data = [f for f in d._definition()["features"] if f["type"] == "hole"][0]["data"]
    assert len(data["references"]) == 2 and "edge" in data["references"][0]["edge"]
    p = data["references"][0]["distance"]
    assert p in d.params
    d.set(**{p: "15 mm"})
    assert d.errors == {}
    assert wall(d)[1] == pytest.approx(15, abs=1e-6)


def test_hole_one_reference_keeps_the_other_coordinate_and_survives_upstream_edits():
    d = block()
    ex, _ = top_edges(d)
    top = d.faces().normal("+Z").max("Z").first
    d.hole("H", face=top, at=[(25, 10, 20)], diameter="4 mm", depth="5 mm", references=[(ex, 6)])
    c = wall(d)
    assert c[0] == pytest.approx(25, abs=1e-6) and c[1] == pytest.approx(6, abs=1e-6)
    # The block made longer: the edge is found again, the hole still 6 from it.
    d.edit("blk", distance="25 mm")
    assert d.errors == {}
    c = wall(d)
    assert c[1] == pytest.approx(6, abs=1e-6)


def test_hole_references_refusals():
    d = block()
    ex, ey = top_edges(d)
    top = d.faces().normal("+Z").max("Z").first
    with pytest.raises(Exception, match="one hole"):
        d.hole("H", face=top, at=[(10, 10, 20), (20, 20, 20)], diameter=4, depth=5, references=[(ex, 8)])
    # Off the face: it doesn't build, saying so.
    try:
        d.hole("H2", face=top, at=[(10, 10, 20)], diameter=4, depth=5, references=[(ex, 50)])
    except Exception as e:
        assert "off its face" in str(e)
    else:
        assert "off its face" in str(d.errors)


def test_intersect_only_some_faces():
    d = cc.Design("isect_faces", show=False)
    s = d.sketch("s", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("blk", s, "20 mm")
    body = d.bodies[0]["id"]
    side = d.sketch("side", "XZ")
    # The whole body: its section is the block's 40 x 20 outline (4 lines).
    side.intersect(body)
    assert len([c for c in side.curves if c["type"] == "line"]) == 4
    # Only its top face: one line, at z = 20.
    top = d.faces().normal("+Z").max("Z").first
    other = d.sketch("other", "XZ")
    other.intersect(body, faces=[top])
    assert d.errors == {}
    ls = [c for c in other.curves if c["type"] == "line"]
    assert len(ls) == 1
    assert other.points[ls[0]["p0"]][1] == pytest.approx(20, abs=1e-6) or other.points[ls[0]["p0"]][1] == pytest.approx(-20, abs=1e-6)

# A projected curve's own line type (X / M on it in the window, as any curve's): kept on its projection ("styles"), the curve
# itself still fixed to the body; it survives the body changing.
import pytest

import cleancad as cc


def setup():
    d = cc.Design("projstyle")
    s = d.sketch("b", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("blk", s, 10)
    p = d.sketch("p", "XY")
    j = p.project(d.bodies[0]["id"], outline=True)
    lines = [c for c in p.curves if c.get("projected") and c["type"] == "line"]
    return d, p, j, lines


def curve(p, cid):
    return next(c for c in p.curves if c["id"] == cid)


def test_a_projected_line_made_a_midline_and_back():
    d, p, j, lines = setup()
    assert len(lines) == 4 and not any(c["construction"] for c in lines)
    cid = lines[0]["id"]
    p.midline(cid)
    styles = next(x for x in p._data()["projections"] if x["id"] == cid.split(".")[0]).get("styles")
    assert styles == {cid.split(".", 1)[1]: {"centerline": True}}
    assert curve(p, cid)["construction"]
    assert [c for c in p.curves if c["id"] != cid and c.get("projected") and c["construction"]] == []
    # It still follows the body.
    d.edit("blk", distance=12)
    assert curve(p, cid)["construction"]
    p.midline(cid, on=False)
    assert not curve(p, cid)["construction"]


def test_a_projected_line_made_construction_and_one_of_a_construction_projection_made_normal():
    d, p, j, lines = setup()
    cid = lines[1]["id"]
    p.construction(cid)
    assert curve(p, cid)["construction"]
    p.construction(cid, False)
    assert not curve(p, cid)["construction"]
    # A projection taken as construction: one of its curves made a normal one.
    q = d.sketch("q", "XY")
    q.project(d.bodies[0]["id"], outline=True, construction=True)
    ql = [c for c in q.curves if c.get("projected") and c["type"] == "line"]
    assert all(c["construction"] for c in ql)
    q.construction(ql[0]["id"], False)
    assert not curve(q, ql[0]["id"])["construction"]
    assert all(curve(q, c["id"])["construction"] for c in ql[1:])


def test_a_projected_curve_moves_no_other_way():
    d, p, j, lines = setup()
    with pytest.raises(Exception):
        p._edit("x", patch={lines[0]["id"]: {"radius": 3}})

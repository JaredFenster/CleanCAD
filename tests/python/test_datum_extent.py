"""How big construction planes and axes are drawn: set (as their handles do), saved, undone,
and refused when it makes no sense."""

import pytest

import cleancad as cc


def test_plane_and_axis_extents():
    d = cc.Design("extents", show=False)
    d.plane("P1", base="XY", offset="5 mm")
    d.axis("A1", type="two_planes", a="XZ", b="YZ")
    d.datum_extent("P1", [-40, 40, -10, 30])
    d.datum_extent("A1", [0, 25])
    ext = d._definition()["datumExtents"]
    assert ext[d._feature("P1")["id"]] == [-40, 40, -10, 30]
    assert ext[d._feature("A1")["id"]] == [0, 25]
    d.undo()
    assert d._feature("A1")["id"] not in d._definition()["datumExtents"]
    with pytest.raises(cc.OpError, match="u0, u1, v0, v1"):
        d.datum_extent("P1", [0, 1])
    with pytest.raises(cc.OpError, match="low end"):
        d.datum_extent("A1", [5, 1])
    s = d.sketch("s", "XY")
    with pytest.raises(cc.OpError, match="isn't a construction plane"):
        d.datum_extent("s", [0, 1])

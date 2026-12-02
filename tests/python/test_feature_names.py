"""A sketch and another feature may share a name, as in Fusion; names stay unique within each kind. By name, wherever a
sketch is wanted (a feature's sketch, d.sketch_of) the sketch is taken; everywhere else (d.edit, d.rollback, d.delete,
...) the other feature."""
import pytest

import cleancad as cc


def plate():
    d = cc.Design("names", show=False)
    s = d.sketch("Base", "XY")
    s.rect((0, 0), (20, 10))
    d.extrude("Base", s, 5)
    return d, s


def test_a_sketch_and_an_extrude_share_a_name():
    d, s = plate()
    assert d.errors == {}
    names = [(n, t) for n, t, *_ in d.timeline()]
    assert names == [("Base", "sketch"), ("Base", "extrude")]
    assert d.volume() == pytest.approx(20 * 10 * 5)


def test_each_kind_stays_unique():
    d, s = plate()
    with pytest.raises(Exception, match="a sketch named 'Base' already exists"):
        d.sketch("Base", "XZ")
    with pytest.raises(Exception, match="a feature named 'Base' already exists"):
        d.extrude("Base", s, 2, op="join")
    # Renaming into the other kind's name is fine; into its own kind's, refused.
    k = d.sketch("Top", "XZ")
    with pytest.raises(Exception, match="a sketch named 'Base' already exists"):
        d._op("feature.rename", feature=k.id, name="Base")
    d.plane("P1", base="XY", offset="3 mm")
    with pytest.raises(Exception, match="a feature named 'Base' already exists"):
        d.rename("P1", "Base")
    d._op("feature.rename", feature=k.id, name="P1")   # a sketch named as a plane: fine
    assert [n for n, *_ in d.timeline()].count("P1") == 2


def test_by_name_a_sketch_where_one_is_wanted_else_the_feature():
    d, s = plate()
    # d.edit / d.suppress / d.rollback: the extrude.
    d.edit("Base", distance="8 mm")
    assert d.volume() == pytest.approx(20 * 10 * 8)
    d.suppress("Base")
    assert d.bodies == []
    d.suppress("Base", False)
    d.rollback("Base")
    assert len(d.bodies) == 1   # (rolled back to after the extrude, not the sketch)
    d.rollback(None)
    # d.sketch_of: the sketch.
    k = d.sketch_of("Base")
    assert k.id == s.id
    # A feature given the sketch by name takes the sketch.
    d.extrude("Again", "Base", 2, op="new", flip=True)
    assert d.errors == {}
    assert len(d.bodies) == 2
    # By id either is reached.
    d.rename(s.id, "Outline")
    assert [n for n, *_ in d.timeline()][:2] == ["Outline", "Base"]


def test_survives_save_and_open(tmp_path):
    d, s = plate()
    p = str(tmp_path / "names.ccd")
    d.save(p)
    e = cc.open(p)
    assert [(n, t) for n, t, *_ in e.timeline()] == [("Base", "sketch"), ("Base", "extrude")]
    assert e.volume() == pytest.approx(1000)
    e.edit("Base", distance="2 mm")
    assert e.volume() == pytest.approx(400)

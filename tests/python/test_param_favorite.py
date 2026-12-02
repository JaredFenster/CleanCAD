import cleancad as cc
import pytest


def fav(d):
    return [p["name"] for p in d._definition()["parameters"] if p.get("favorite")]


def test_favorite_is_undoable_and_saved(tmp_path):
    d = cc.Design("fav", show=False)
    d.param("w", "40 mm")
    d.param("h", "w / 2")
    d.favorite_param("h")
    assert fav(d) == ["h"]
    d.undo()
    assert fav(d) == []
    d.redo()
    assert fav(d) == ["h"]
    path = str(tmp_path / "fav.ccd")
    d.save(path)
    assert fav(cc.open(path)) == ["h"]
    d.favorite_param("h", False)
    assert fav(d) == []
    with pytest.raises(Exception, match="no parameter"):
        d.favorite_param("nope")


def test_a_features_rename_keeps_its_parameters_comment():
    d = cc.Design("c", show=False)
    s = d.sketch("sk", "XY")
    s.rect((0, 0), (10, 10))
    d.extrude("plate", s, "5 mm")
    owned = [p for p in d._definition()["parameters"] if p.get("owner")]
    assert owned and all(p["comment"] in ("plate", "sk") for p in owned)
    d.rename("plate", "slab")
    comments = {p["comment"] for p in d._definition()["parameters"] if p.get("owner")}
    assert "plate" not in comments and "slab" in comments

"""The browser's folders: made, nested, filled, renamed, deleted; refused where they'd go wrong;
saved with the design and undone like any other op."""

import pytest

import cleancad as cc


def two_sketches():
    d = cc.Design("folders", show=False)
    a = d.sketch("a", "XY")
    a.rect((0, 0), (20, 10))
    d.extrude("pad", a, "4 mm")
    b = d.sketch("b", "XZ")
    b.circle((0, 2), r=1)
    return d


def test_folders_nest_and_hold_items():
    d = two_sketches()
    holes = d.folder("sketches", "Holes")
    inner = d.folder("sketches", "Small", parent="Holes")
    d.move_to_folder(["a"], holes)
    d.move_to_folder("b", inner)
    body = d.bodies[0]
    mine = d.folder("bodies")
    d.move_to_folder(body["name"], mine)
    f = {x["name"]: x for x in d.folders}
    assert f["Holes"]["items"] == ["sketch:" + d._feature("a")["id"]]
    assert f["Small"]["parent"] == holes
    assert f["Small"]["items"] == ["sketch:" + d._feature("b")["id"]]
    assert f["Folder1"]["kind"] == "bodies"   # a default name
    assert f["Folder1"]["items"] == ["body:" + body["id"]]
    # Back to the top.
    d.move_to_folder("a")
    assert {x["name"]: x for x in d.folders}["Holes"]["items"] == []


def test_folder_moves_that_go_wrong_are_refused():
    d = two_sketches()
    d.folder("sketches", "Outer")
    d.folder("sketches", "Inner", parent="Outer")
    d.folder("bodies", "Parts")
    with pytest.raises(cc.OpError, match="inside itself"):
        d.move_to_folder("Outer", "Inner")
    with pytest.raises(cc.OpError, match="holds sketches"):
        d.move_to_folder(d.bodies[0]["name"], "Outer")
    with pytest.raises(cc.OpError, match="holds bodies"):
        d.move_to_folder("a", "Parts")
    with pytest.raises(cc.OpError, match="kind"):
        d.folder("planes")


def test_deleting_a_folder_keeps_what_it_held():
    d = two_sketches()
    outer = d.folder("sketches", "Outer")
    inner = d.folder("sketches", "Inner", parent=outer)
    d.move_to_folder("a", inner)
    d.move_to_folder("b", outer)
    d.delete_folder("Inner")
    f = {x["name"]: x for x in d.folders}
    assert "Inner" not in f
    assert sorted(f["Outer"]["items"]) == sorted(["sketch:" + d._feature(n)["id"] for n in ("a", "b")])
    d.delete_folder("Outer")
    assert d.folders == []
    assert [t[0] for t in d.timeline()] == ["a", "pad", "b"]   # nothing else went


def test_folders_save_rename_and_undo(tmp_path):
    d = two_sketches()
    d.folder("sketches", "Profiles")
    d.move_to_folder("a", "Profiles")
    d.rename_folder("Profiles", "Base profiles")
    path = tmp_path / "f.ccd"
    d.save(path)
    e = cc.open(path, show=False)
    assert [(x["name"], x["items"]) for x in e.folders] == [("Base profiles", ["sketch:" + d._feature("a")["id"]])]
    d.undo()   # the rename
    assert d.folders[0]["name"] == "Profiles"
    d.undo()   # the move
    d.undo()   # the folder
    assert d.folders == []

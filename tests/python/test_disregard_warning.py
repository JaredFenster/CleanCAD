"""Disregard Warning: a feature's warning set aside by its text (status ok, the text under "disregarded"), saved with the
design, undone like any op; a warning of another text shows again; errors can't be disregarded."""
import os
import tempfile

import pytest

import cleancad as cc


def _plate_with_missing_cut(name):
    d = cc.Design(name, show=False)
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), 40, 30)
    d.extrude("Plate", s, 5)
    far = d.sketch("far", "XY")
    far.circle((200, 0), d="6 mm")
    d.extrude("Miss", far, 5, op="cut", extent="all")   # touches nothing: a warning
    return d


def _row(d, name):
    return next(t for t in d.info()["timeline"] if t["name"] == name)


def test_disregard_sets_the_warning_aside():
    d = _plate_with_missing_cut("disregard")
    row = _row(d, "Miss")
    assert row["status"] == "warning" and any("doesn't touch" in m for m in row["messages"])
    assert "Miss" in d.errors
    d.disregard_warning("Miss")
    row = _row(d, "Miss")
    assert row["status"] == "ok" and row["messages"] == []
    assert any("doesn't touch" in m for m in row["disregarded"])
    assert "Miss" not in d.errors
    assert dict((t[0], t[2]) for t in d.timeline())["Miss"] == "ok"
    assert list(d.disregarded_warnings) == ["Miss"]
    # Undo: the warning back; redo: set aside again.
    d.undo()
    assert _row(d, "Miss")["status"] == "warning" and "disregarded" not in _row(d, "Miss")
    d.redo()
    assert _row(d, "Miss")["status"] == "ok"
    # Shown again on request.
    d.disregard_warning("Miss", False)
    assert _row(d, "Miss")["status"] == "warning"
    with pytest.raises(cc.OpError, match="no disregarded warning"):
        d.disregard_warning("Miss", False)


def test_disregarded_is_saved():
    d = _plate_with_missing_cut("disregard_saved")
    d.disregard_warning("Miss")
    path = os.path.join(tempfile.mkdtemp(), "disregard.ccd")
    d.save(path)
    e = cc.open(path)
    assert _row(e, "Miss")["status"] == "ok"
    assert e.disregarded_warnings == {"Miss": _row(d, "Miss")["disregarded"]}


def test_a_new_warning_shows_again():
    d = _plate_with_missing_cut("disregard_new")
    d.disregard_warning("Miss")
    d.edit("Miss", op="join")   # another warning now: nothing to join with
    row = _row(d, "Miss")
    assert row["status"] == "warning"
    assert any("nothing to join with" in m for m in row["messages"])
    assert not any("doesn't touch" in m for m in row["messages"])
    d.edit("Miss", op="cut")    # the one set aside again: still set aside
    assert _row(d, "Miss")["status"] == "ok"


def test_errors_and_quiet_features_refused():
    d = _plate_with_missing_cut("disregard_refused")
    with pytest.raises(cc.OpError, match="no warning to disregard"):
        d.disregard_warning("Plate")
    d.fillet("Big", [d.edges().parallel("Z").first], "40 mm")   # can't be built
    assert _row(d, "Big")["status"] == "error"
    with pytest.raises(cc.OpError, match="can't be disregarded"):
        d.disregard_warning("Big")
    assert _row(d, "Big")["status"] == "error"


def test_deleting_the_feature_drops_it():
    d = _plate_with_missing_cut("disregard_delete")
    d.disregard_warning("Miss")
    d.delete("Miss")
    assert d.disregarded_warnings == {}

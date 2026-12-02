"""Editing saved part history reconstructs only the prefix needed to bind references."""
import math

import pytest

import cleancad as cc


def saved_part(path, second_profile=False, cuts=12):
    d = cc.Design("Saved history", show=False)
    s = d.sketch("BaseSketch", "XY")
    with s.batch():
        s.rect_center((0, 0), 80, 60)
        if second_profile:
            s.circle((60, 0), d=8)
    d.extrude("Base", s, 10)
    with d.batch():
        for i in range(cuts):
            d.cylinder("Cut%d" % i, diameter=4, height=6, center=(-30 + 12 * (i % 6), -14 + 28 * (i // 6)), op="cut")
    assert not d.errors
    d.save(path)
    loaded = cc.open(path, show=False)
    assert loaded.info()["built"] == 0
    return loaded


def test_reselecting_early_profiles_does_not_rebuild_the_saved_suffix(tmp_path):
    d = saved_part(tmp_path / "part.ccd")
    before = d.build_stats()
    original = d.measure("Body1")
    definition = d._definition()
    d.edit("Base", profiles="all")
    after = d.build_stats()
    assert after["features_built"] - before["features_built"] <= 1  # only the needed sketch, or its saved geometry
    assert d.measure("Body1") == original
    assert d._definition()["rollback"] == definition["rollback"] == -1
    assert not d.errors


def test_changed_profiles_build_the_new_suffix_once_and_undo_restores_saved_geometry(tmp_path):
    d = saved_part(tmp_path / "two-profiles.ccd", second_profile=True)
    original = d.volume()
    before = d.build_stats()
    d.edit("Base", profiles=[(0, 0)])
    after = d.build_stats()
    assert after["features_built"] - before["features_built"] <= 14  # one historical sketch, then the new extrude and cuts
    assert len(d.bodies) == 1 and not d.errors
    expected = 80 * 60 * 10 - 12 * math.pi * 2**2 * 6
    assert d.measure("Body1")["volume"] == pytest.approx(expected, rel=1e-8)
    d.undo()
    assert len(d.bodies) == 2 and d.volume() == pytest.approx(original)
    d.redo()
    assert len(d.bodies) == 1 and d.volume() == pytest.approx(expected)
    d.save(tmp_path / "edited.ccd")
    again = cc.open(tmp_path / "edited.ccd", show=False)
    assert again.info()["built"] == 0 and again.volume() == pytest.approx(expected)


def test_reference_binding_still_uses_geometry_before_a_changed_feature(tmp_path):
    d = saved_part(tmp_path / "references.ccd")
    # The upper face is uncut (the cuts enter from below). Bind it to a sketch inserted immediately after the base.
    top = d.ref(d.faces("Body1").normal("+Z").max("Z").first)
    s = d.sketch("Attached", top, after="Base")
    s.circle((0, 0), d=2)
    assert not d.errors
    assert s.frame["origin"][2] == pytest.approx(10)
    d.edit("Base", distance=15)
    assert s.frame["origin"][2] == pytest.approx(15)
    assert not d.errors

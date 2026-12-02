"""Script picks keep the geometry they came from when inserted or edited earlier in the timeline."""
import math

import pytest

import cleancad as cc
from test_partial_history import saved_part


@pytest.mark.parametrize("form", ["element", "selection", "dict", "tuple"])
def test_face_pick_before_later_topology_changes_stays_on_the_top(tmp_path, form):
    d = saved_part(tmp_path / "face.ccd")
    top = d.faces("Body1").normal("+Z").max("Z").first
    expected = d.ref(top)
    pick = {"element": top, "selection": [top], "dict": dict(top),
            "tuple": (top["body"], top["kind"], top["topo"])}[form]
    s = d.sketch("Attached", pick, after="Base")
    assert d._feature(s.id)["data"]["plane"] == expected
    assert s.frame["origin"][2] == pytest.approx(10)
    assert s.frame["normal"][2] == pytest.approx(1)
    s.circle((0, 0), d=2)
    d.edit("Base", distance=15)
    assert s.frame["origin"][2] == pytest.approx(15)
    assert not d.errors


def test_editing_earlier_sketch_binds_the_face_from_the_script_result(tmp_path):
    d = saved_part(tmp_path / "edit.ccd")
    s = d.sketch("Attached", "XY", after="Base")
    s.circle((0, 0), d=2)
    top = d.faces("Body1").normal("+Z").max("Z").first
    expected = d.ref(top)
    d.edit(s.id, plane=top)
    assert d._feature(s.id)["data"]["plane"] == expected
    assert s.frame["origin"][2] == pytest.approx(10) and not d.errors
    d.undo()
    assert s.frame["origin"][2] == pytest.approx(0)
    d.redo()
    assert s.frame["origin"][2] == pytest.approx(10)


def test_edge_pick_for_early_fillet_matches_its_preview(tmp_path):
    d = saved_part(tmp_path / "edge.ccd")
    edge = d.edges("Body1").parallel("X").max("Z").min("Y").first
    expected = d.ref(edge)
    before = d._definition()
    preview = d.fillet("Round", [edge], 1, after="Base", preview=True)
    assert d._definition() == before
    result = d.fillet("Round", [edge], 1, after="Base")
    assert result.status == "ok" and not d.errors
    assert d._feature("Round")["data"]["edges"] == [expected]
    volume = d.measure("Body1")["volume"]
    assert volume == pytest.approx(80 * 60 * 10 - 12 * math.pi * 4 * 6 - 80 * (1 - math.pi / 4), rel=1e-7)
    assert sum(b["volume"] for b in preview["bodies"]) == pytest.approx(volume, rel=1e-7)

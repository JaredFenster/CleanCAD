"""Live route display, references and fleet-angle envelopes on private designs."""
import json
import math
from pathlib import Path

import cleancad as cc
from cleancad import tendon as td
import pytest


def mechanism():
    d = cc.Design("Live cable", show=False)
    a = d.component("Ground")
    d.box("Base", 3, 3, 1)
    d.activate()
    b = d.component("Arm")
    d.box("Arm", 12, 2, 1)
    d.activate()
    d.ground(a)
    d.as_built_joint("Hinge", "revolute", a, b, origin=d.origin(point=(0, 0, 0), z=(0, 0, 1)))
    t = td.create(d, "Cable", path=[td.anchor((20, 0, 0)), td.anchor((10, 0, 0), occurrence=b)])
    d.save_pose("Closed")
    return d, t


def test_pending_render_is_current_and_matches_committed():
    d, t = mechanism()
    closed = cc.view.render(d, view="top", size=(300, 240), edges=False)
    d.drive("Hinge", 70, commit=False)
    before = d._definition()
    pending = cc.view.render(d, view="top", size=(300, 240), edges=False)
    assert d._definition() == before
    assert pending != closed
    d.drive("Hinge", 70, commit=True)
    assert cc.view.render(d, view="top", size=(300, 240), edges=False) == pending
    assert cc.view.render_many(d, ["top"], size=(300, 240), edges=False) == [pending]


def test_live_length_reference_undo_save_and_unknown_turns(tmp_path):
    d, t = mechanism()
    td.length_reference(d, capstan_radius=5, scale=4)
    d.drive("Hinge", 60, commit=False)
    row = td.length_changes(d)[0]
    assert row["length_mm"] == pytest.approx(t.length())
    assert row["change_mm"] == pytest.approx(t.length() - 10)
    assert row["capstan_turns"] == pytest.approx((t.length() - 10) / (10 * math.pi))
    assert row["color"] == "#dc4232"
    td.length_reference(d)  # reference from a pending move does not settle it
    assert d.joint_value("Hinge") == pytest.approx(60)
    assert td.length_changes(d)[0]["change_mm"] == pytest.approx(0)
    assert td.length_changes(d)[0]["capstan_turns"] is None
    d.undo()
    assert td.length_changes(d)[0]["change_mm"] == pytest.approx(row["change_mm"])
    d.redo()
    d.drive("Hinge", 60)
    path = tmp_path / "reference.ccd"
    d.save(path)
    reopened = cc.open(path, show=False)
    assert td.length_changes(reopened)[0]["change_mm"] == pytest.approx(0)
    td.length_display(reopened, False)
    assert td.length_changes(reopened)[0]["color"] == t.data["color"]


def test_saved_reference_pose_does_not_move_source():
    d, t = mechanism()
    d.drive("Hinge", 30, commit=False)
    td.length_reference(d, pose="Closed", capstan_radius={"Cable": 4})
    assert d.joint_value("Hinge") == pytest.approx(30)
    assert td.length_changes(d)[0]["change_mm"] == pytest.approx(t.length() - 10)
    for opts in ({"scale": 0}, {"capstan_radius": -1}, {"scale": float("nan")}):
        before = d._definition()
        with pytest.raises(ValueError):
            td.length_reference(d, **opts)
        assert d._definition() == before


def test_capstan_pitch_sets_travel_per_turn():
    d = cc.Design("Helical reference", show=False)
    t = td.create(d, "Cable", path=[td.capstan((0, 0, 0), 5, 1, pitch=2), td.anchor((5, 0, 12))])
    initial = t.length()
    td.length_reference(d)
    path = t.data["path"]
    path[-1]["point"][2] += 5
    t.edit(path=path)
    assert td.length_changes(d)[0]["capstan_turns"] == pytest.approx((t.length() - initial) / math.hypot(10*math.pi, 2))


def test_motion_reuses_unchanged_tendon_and_keeps_its_name():
    d, _ = mechanism()
    fixed = td.create(d, "Fixed cable", path=[td.anchor((0, 0, 5)), td.anchor((0, 20, 5))])
    before = d.build_stats()
    d.drive("Hinge", 30)
    assert not d.errors
    after = d.build_stats()
    feature = next(k for k, v in after["features"].items() if v["name"] == "Tendon Fixed cable")
    assert after["features"][feature]["builds"] == before["features"][feature]["builds"]
    assert any(b["name"] == fixed.name for b in d.bodies)
    td.length_reference(d)
    d.errors
    assert d.build_stats()["features_built"] == after["features_built"]



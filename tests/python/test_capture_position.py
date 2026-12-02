"""Fusion's Capture Position / Revert: moves made live are pending until captured or reverted."""

import pytest

import cleancad as cc


def bar(d, name, length=100, width=20, t=10):
    s = d.sketch(name + "_sk", "XY")
    s.rect((0, -width / 2), (length, width / 2))
    d.extrude(name, s, t)
    return [b for b in d.bodies if b["createdBy"] == name][0]["id"]


def two_bars(d):
    base = d.component("Base")
    base_body = bar(d, "base", length=100)
    d.activate()
    arm = d.component("Arm", activate=True)
    arm_body = bar(d, "arm", length=60)
    d.activate()
    d.ground(base)
    return base, base_body, arm, arm_body


def hinged(d):
    base, base_body, arm, arm_body = two_bars(d)
    d.joint("J1", "revolute", a=(base, d.origin(point=(100, 0, 10))), b=(arm, d.origin(point=(0, 0, 0))))
    assert d.errors == {}
    return base, arm


def test_nothing_pending_at_first():
    d = cc.Design("c", show=False)
    two_bars(d)
    assert d.position_pending is False
    assert d.position_moved == []
    assert d.capture_position() is False
    assert d.revert_position() is False


def test_a_drag_is_pending_and_capture_keeps_it_as_one_undo_step():
    d = cc.Design("c", show=False)
    base, _, arm, _ = two_bars(d)
    depth = d._doc.undo_depth
    d.drag(arm, (0, 80, 0))
    d.end_drag(commit=False)
    assert d.position_pending is True
    assert d.position_moved == [str(arm)]
    assert d.world_point(arm) == pytest.approx([0, 80, 0], abs=1e-6)
    assert d._doc.undo_depth == depth   # (nothing stored yet)
    assert d.capture_position() == "Position1"
    assert d.position_pending is False
    assert d._doc.undo_depth == depth + 1
    assert d._doc.undo_label == "Capture Position"
    assert d.world_point(arm) == pytest.approx([0, 80, 0], abs=1e-6)
    # Undo after a capture: back to before it.
    d.undo()
    assert d.position_pending is False
    assert d.world_point(arm) == pytest.approx([0, 0, 0], abs=1e-6)


def test_revert_puts_everything_back():
    d = cc.Design("c", show=False)
    base, arm = hinged(d)
    d.drive("J1", 60, commit=False)
    d.drag(arm, (0, 0, 300))   # (a second move, by a drag)
    d.end_drag(commit=False)
    assert d.position_pending
    assert d.revert_position() is True
    assert not d.position_pending
    assert d.joint_value("J1") == pytest.approx(0, abs=1e-6)
    assert d.world_point(arm) == pytest.approx([100, 0, 10], abs=1e-6)


def test_undo_while_pending_takes_back_the_last_move():
    d = cc.Design("c", show=False)
    base, arm = hinged(d)
    depth = d._doc.undo_depth
    d.drive("J1", 30, commit=False)
    d.drive("J1", 70, commit=False)
    assert d.joint_value("J1") == pytest.approx(70)
    assert d._doc.can_undo
    assert d.undo()
    assert d.joint_value("J1") == pytest.approx(30)
    assert d.position_pending
    assert d.undo()
    assert d.joint_value("J1") == pytest.approx(0, abs=1e-9)
    assert not d.position_pending
    assert d._doc.undo_depth == depth   # (nothing committed was undone)
    # A drive kept (commit=True) is its own step, as ever.
    d.drive("J1", 45)
    assert d._doc.undo_depth == depth + 1 and not d.position_pending


def test_another_op_without_a_prompt_reverts_as_before():
    d = cc.Design("c", show=False)
    base, arm = hinged(d)
    d.drive("J1", 50, commit=False)
    d.param("w", "10 mm")
    assert not d.position_pending
    assert d.joint_value("J1") == pytest.approx(0, abs=1e-6)


def test_save_captures_what_is_pending(tmp_path):
    d = cc.Design("c", show=False)
    base, arm = hinged(d)
    d.drive("J1", 90, commit=False)
    path = tmp_path / "moved.ccd"
    d.save(path)
    assert not d.position_pending
    assert d._doc.undo_label == "Capture Position"
    assert d.joint_value("J1") == pytest.approx(90)
    again = cc.open(str(path))
    assert again.joint_value("J1") == pytest.approx(90)


def test_a_motion_is_pending_too():
    d = cc.Design("c", show=False)
    base, arm = hinged(d)
    d.motion("J1", from_=0, to=120, duration=0.2, fps=20)
    assert d.position_pending
    d.undo()
    assert not d.position_pending
    assert d.joint_value("J1") == pytest.approx(0, abs=1e-6)


# ---- Capture Position is a Position feature on the timeline (Fusion's)

def positions_on_timeline(d):
    return [t for t in d.timeline() if t[1] == "position"]


def test_capture_adds_a_position_feature_named_in_turn():
    d = cc.Design("c", show=False)
    base, _, arm, _ = two_bars(d)
    n = len(d.timeline())
    d.drag(arm, (0, 80, 0))
    d.end_drag(commit=False)
    assert d.capture_position() == "Position1"
    tl = d.timeline()
    assert len(tl) == n + 1 and tl[-1][:3] == ("Position1", "position", "ok"), tl
    assert d.positions[0]["name"] == "Position1" and d.positions[0]["occurrences"] == [str(arm)]
    d.drag(arm, (0, 120, 0))
    d.end_drag(commit=False)
    assert d.capture_position() == "Position2"
    assert [p["name"] for p in d.positions] == ["Position1", "Position2"]
    assert d.world_point(arm) == pytest.approx([0, 120, 0], abs=1e-6)


def test_rolled_back_suppressed_or_deleted_the_parts_stand_as_before_it_and_nothing_is_rebuilt():
    d = cc.Design("c", show=False)
    base, arm = hinged(d)
    d.drive("J1", 50, commit=False)
    p1 = d.capture_position()
    assert d.joint_value("J1") == pytest.approx(50)
    d.drive("J1", 80, commit=False)
    p2 = d.capture_position()
    d.bodies   # (built)
    built = cc._native.features_built_ever()
    d.rollback(p1)
    assert d.joint_value("J1") == pytest.approx(50)   # (after Position1, before Position2)
    d.rollback("J1")
    assert d.joint_value("J1") == pytest.approx(0, abs=1e-6)
    d.rollback(None)
    assert d.joint_value("J1") == pytest.approx(80)
    d.suppress(p2)
    assert d.joint_value("J1") == pytest.approx(50)
    assert [p["status"] for p in d.positions] == ["ok", "suppressed"]
    d.suppress(p2, False)
    assert d.joint_value("J1") == pytest.approx(80)
    d.delete(p2)
    assert d.joint_value("J1") == pytest.approx(50)
    d.undo()
    assert d.joint_value("J1") == pytest.approx(80)
    d.move(p2, after="J1")   # (moved before Position1: Position1 has the last word now)
    assert d.joint_value("J1") == pytest.approx(50)
    d.bodies
    assert cc._native.features_built_ever() == built   # placement only: no feature built for any of it
    assert d.info()["built"] == 0


def test_undo_takes_the_position_out():
    d = cc.Design("c", show=False)
    base, arm = hinged(d)
    n = len(d.timeline())
    d.drive("J1", 30, commit=False)
    d.capture_position()
    assert len(d.timeline()) == n + 1
    d.undo()
    assert len(d.timeline()) == n and positions_on_timeline(d) == []
    assert d.joint_value("J1") == pytest.approx(0, abs=1e-6)
    d.redo()
    assert d.joint_value("J1") == pytest.approx(30)


def test_a_move_after_a_capture_shows_as_told_and_rolling_back_still_undoes_the_capture():
    d = cc.Design("c", show=False)
    base, _, arm, _ = two_bars(d)
    d.drag(arm, (0, 80, 0))
    d.end_drag(commit=False)
    p1 = d.capture_position()
    d.move_occurrence(arm, x=0, y=50, z=0)   # (stored at once: in Position1, which has the last word on it)
    assert d.world_point(arm) == pytest.approx([0, 50, 0], abs=1e-6)
    d.suppress(p1)
    assert d.world_point(arm) == pytest.approx([0, 0, 0], abs=1e-6)
    d.suppress(p1, False)
    d.drag(arm, (10, 10, 0))
    d.end_drag(commit=True)   # (a drag kept: the same)
    assert d.world_point(arm) == pytest.approx([10, 10, 0], abs=1e-6)
    d.suppress(p1)
    assert d.world_point(arm) == pytest.approx([0, 0, 0], abs=1e-6)


def test_revert_goes_back_to_the_latest_position():
    d = cc.Design("c", show=False)
    base, arm = hinged(d)
    d.drive("J1", 40, commit=False)
    d.capture_position()
    d.drive("J1", 100, commit=False)
    d.drag(arm, (0, 0, 200))
    d.end_drag(commit=False)
    d.motion("J1", from_=100, to=130, duration=0.2, fps=20)
    assert d.position_pending
    assert d.revert_position()
    assert not d.position_pending
    assert d.joint_value("J1") == pytest.approx(40)


def test_save_captures_into_a_position(tmp_path):
    d = cc.Design("c", show=False)
    base, arm = hinged(d)
    d.drive("J1", 90, commit=False)
    path = tmp_path / "moved.ccd"
    d.save(path)
    assert [p["name"] for p in d.positions] == ["Position1"]
    again = cc.open(str(path), show=False)
    assert [p["name"] for p in again.positions] == ["Position1"]
    assert again.joint_value("J1") == pytest.approx(90)
    assert again.info()["built"] == 0   # (its built state kept with it: the capture's rebuild was waited for)


def test_a_file_with_positions_stored_the_old_way_opens_unchanged(tmp_path):
    # Before Position features, Capture Position was assembly.pose: the placements and joint values stored in the design.
    d = cc.Design("c", show=False)
    base, arm = hinged(d)
    d.drive("J1", 70, commit=False)
    d.commit_pose("Capture Position")
    path = tmp_path / "old.ccd"
    d.save(path)
    again = cc.open(str(path), show=False)
    assert positions_on_timeline(again) == []
    assert again.joint_value("J1") == pytest.approx(70)
    assert again.info()["built"] == 0
    assert not again._doc.modified


def test_an_assembly_takes_positions():
    a = cc.Design("asm", kind="assembly", show=False)
    p = a.component("P", transform=(0, 0, 0))
    a.activate()
    a.drag(p, (30, 0, 0))
    a.end_drag(commit=False)
    assert a.capture_position() == "Position1"
    assert a.world_point(p) == pytest.approx([30, 0, 0], abs=1e-6)


# ---- Views and other ops that change nothing placed keep moves pending (finding 26)

def test_saving_a_view_keeps_an_uncommitted_drive():
    d = cc.Design("c", show=False)
    base, arm = hinged(d)
    d.drive("J1", 60, commit=False)
    d.save_view("tmp", yaw=10, pitch=20)
    assert d.position_pending
    assert d.joint_value("J1") == pytest.approx(60)
    assert any(v["name"] == "tmp" for v in d.named_views)
    d.appearance([b for b in d.bodies if b["createdBy"] == "arm"][0]["id"], "#c9a44c")
    assert d.position_pending and d.joint_value("J1") == pytest.approx(60)
    d.delete_view("tmp")   # (it had failed: "no view 'tmp'")
    assert d.position_pending and d.joint_value("J1") == pytest.approx(60)
    assert not any(v["name"] == "tmp" for v in d.named_views)
    # Undo while pending still takes the move back first; captured afterwards as ever.
    assert d.capture_position() == "Position1"
    assert d.joint_value("J1") == pytest.approx(60)


def test_a_pose_saved_keeps_the_moves_pending():
    d = cc.Design("c", show=False)
    base, arm = hinged(d)
    d.drive("J1", 25, commit=False)
    d.save_pose("bent")
    assert d.position_pending and d.joint_value("J1") == pytest.approx(25)
    d.revert_position()
    assert d.joint_value("J1") == pytest.approx(0, abs=1e-6)
    d.pose("bent")
    assert d.joint_value("J1") == pytest.approx(25)

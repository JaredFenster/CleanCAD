"""A joint lock fixes every value in the solver, including loops and motion-link followers."""

import pytest

import cleancad as cc
from test_assembly import _two_bars
from test_joint_loops import four_bar, assert_closed


def hinge(kind="revolute"):
    d = cc.Design("Locked joint", show=False)
    base, _, arm, _ = _two_bars(d)
    d.ground(base)
    origin = d.origin(point=(0, 0, 0))
    j = d.joint("Pivot Angle", kind, a=(base, origin), b=(arm, origin))
    return d, arm, j


def test_lock_current_pending_value_is_saved_undoable_and_builds_nothing(tmp_path):
    d, arm, j = hinge()
    d.drive(j, 35, commit=False)
    before = d.world(arm)
    built = cc._native.features_built_ever()
    depth = d._doc.undo_depth
    d.lock_joint(j)
    assert d._doc.undo_depth == depth + 1
    assert d._doc.undo_label == "Lock Pivot Angle"
    assert d.joints[0]["locked"] is True
    assert d._feature("Pivot Angle")["data"]["locked"] is True
    assert d.joint_value(j) == pytest.approx(35)
    assert d.world(arm) == pytest.approx(before)
    assert cc._native.features_built_ever() == built
    d.undo()
    assert d.joints[0]["locked"] is False
    assert d.joint_value(j) == pytest.approx(35)
    assert d.position_pending
    d.redo()
    assert d.joints[0]["locked"] is True
    assert d.joint_value(j) == pytest.approx(35)
    d.save(str(tmp_path / "locked.ccd"))
    loaded = cc.open(str(tmp_path / "locked.ccd"))
    assert loaded.joints[0]["locked"] is True
    assert loaded.joint_value("Pivot Angle") == pytest.approx(35)
    loaded.lock_joint("Pivot Angle", False)
    assert not loaded.joints[0]["locked"]
    assert loaded.drive("Pivot Angle", 60)["ok"]
    assert loaded.joint_value("Pivot Angle") == pytest.approx(60)


@pytest.mark.parametrize("kind,values", [
    ("revolute", {"rotation": 35}), ("slider", {"slide": 12}),
    ("cylindrical", {"rotation": 25, "slide": 7}),
    ("pin_slot", {"rotation": 25, "slide": 7}),
    ("planar", {"rotation": 25, "slide1": 3, "slide2": 7}),
    ("ball", {"yaw": 25, "pitch": 10, "roll": 15}),
])
def test_lock_refuses_drive_and_motion_stops_drag_and_pose_leaves_values(kind, values):
    d, arm, j = hinge(kind)
    d.save_pose("zero")
    d.drive(j, values)
    d.lock_joint(j)
    before = d.world(arm)
    assert d.assembly()["dof"] == 0
    with pytest.raises(cc.OpError, match="Pivot Angle is locked: unlock it to move it"):
        d.drive(j, 90)
    with pytest.raises(cc.OpError, match="Pivot Angle is locked: unlock it to move it"):
        d._op("joint.drive", joint="Pivot Angle", values=90)
    with pytest.raises(cc.OpError, match="Pivot Angle is locked: unlock it to move it"):
        d.motion(j, to=90, duration=0.1, fps=10)
    d.drag(arm, (150, 100, 80), grab=d.world_point(arm, (60, 0, 0)))
    assert d.world(arm) == pytest.approx(before, abs=1e-8)
    d.pose("zero")
    assert d.world(arm) == pytest.approx(before, abs=1e-8)
    assert d.joints[0]["values"] == pytest.approx(values)
    d.lock_joint(j, False)
    d.pose("zero")
    assert all(abs(v) < 1e-8 for v in d.joints[0]["values"].values())


def test_a_locked_loop_joint_stops_the_other_input_but_an_extra_freedom_can_move():
    for split in (False, True):
        d = cc.Design("Locked loop", show=False)
        p = four_bar(d, split=split)
        d.drive("J1", 15)
        d.save_pose("far")
        d.drive("J1", 0)
        d.lock_joint("J3")
        fixed = d.joint_value("J3")
        d.drive("J1", 10)
        assert d.joint_value("J3") == pytest.approx(fixed, abs=1e-10)
        assert_closed(d, p)
        if not split:
            assert abs(d.joint_value("J1")) < 1e-5
        else:
            assert d.joint_value("J1") == pytest.approx(10, abs=1e-5)
        d.pose("far")
        assert d.joint_value("J3") == pytest.approx(fixed, abs=1e-10)
        assert_closed(d, p)


def test_locking_a_motion_link_follower_holds_its_driver():
    d, arm, j = hinge()
    other = d.component("Other")
    d.activate()
    base = d.occurrences[0]["path"]
    origin = d.origin(point=(0, 0, 0))
    d.joint("Follower", "revolute", a=(base, origin), b=(other, origin))
    d.motion_link("Link", "Pivot Angle", "Follower", ratio=-2)
    d.drive(j, 20)
    d.lock_joint("Follower")
    d.drive(j, 60)
    assert d.joint_value(j) == pytest.approx(20)
    assert d.joint_value("Follower") == pytest.approx(-40)
    d.lock_joint("Follower", False)
    assert d.drive(j, 30)["ok"]
    assert d.joint_value("Follower") == pytest.approx(-60)


def test_lock_over_an_existing_position_undoes_to_the_same_pending_value():
    d, arm, j = hinge()
    d.drive(j, 10, commit=False)
    d.capture_position()
    count = len(d.positions)
    d.drive(j, 27, commit=False)
    depth = d._doc.undo_depth
    built = cc._native.features_built_ever()
    d.lock_joint(j)
    assert d.joint_value(j) == pytest.approx(27)
    assert not d.position_pending
    assert len(d.positions) == count
    assert d._doc.undo_depth == depth + 1
    assert cc._native.features_built_ever() == built
    d.undo()
    assert not d.joints[0]["locked"]
    assert d.joint_value(j) == pytest.approx(27)
    assert d.position_pending
    d.revert_position()
    assert d.joint_value(j) == pytest.approx(10)


def test_unrelated_pending_moves_and_their_history_survive_lock_undo():
    d, arm, j = hinge()
    loose = d.component("Loose")
    d.activate()
    d.drive(j, 30, commit=False)
    d.drag(loose, (50, 20, 0))
    before = d.world(loose)
    d.lock_joint(j)
    assert d.joint_value(j) == pytest.approx(30)
    assert d.position_pending
    assert d.world(loose) == pytest.approx(before)
    d.undo()   # undo the lock, without undoing either of the earlier pending moves
    assert not d.joints[0]["locked"]
    assert d.joint_value(j) == pytest.approx(30)
    assert d.world(loose) == pytest.approx(before)
    d.undo()   # the loose part's pending drag history is restored too
    assert d.world_point(loose, (0, 0, 0)) == pytest.approx([0, 0, 0])
    assert d.joint_value(j) == pytest.approx(30)
    d.undo()
    assert d.joint_value(j) == pytest.approx(0)


def test_lock_of_pending_projected_part_never_builds_and_save_resolves_projection(tmp_path):
    from test_ref_sketch_follow import make_part, top_edge, projected_ends

    plate = make_part(str(tmp_path), "Plate", 40)
    base = make_part(str(tmp_path), "Base", 10)
    d = cc.Design("Projected lock", kind="assembly", show=False)
    qb = d.insert_design(base, grounded=True)
    qa = d.insert_design(plate)
    d.joint("Slide", "slider", a=qb, b=qa, axis="x")
    s = d.sketch("Layout", "XY")
    body, edge = top_edge(d, qa)
    projection = s.project(body, edges=[edge])
    before = s.points
    d.drive("Slide", 25, commit=False)
    built = cc._native.features_built_ever()
    d.lock_joint("Slide")
    assert d.joint_value("Slide") == pytest.approx(25)
    assert s.points == before
    assert cc._native.features_built_ever() == built
    d.undo()
    assert not d.joints[0]["locked"]
    assert d.joint_value("Slide") == pytest.approx(25)
    assert d.position_pending
    assert cc._native.features_built_ever() == built
    d.redo()
    assert d.joints[0]["locked"]
    assert d.joint_value("Slide") == pytest.approx(25)
    assert cc._native.features_built_ever() == built
    path = str(tmp_path / "Projected lock.cca")
    d.save(path)
    _, a, _, b = projected_ends(s, projection)
    assert sorted([a[0], b[0]]) == pytest.approx([5, 45])
    loaded = cc.open(path, show=False)
    assert loaded.joints[0]["locked"]
    assert loaded.joint_value("Slide") == pytest.approx(25)
    assert loaded.sketch_of("Layout").points == s.points


def test_saved_lock_keeps_its_exact_value_through_nested_flexible_insertions(tmp_path):
    from test_flexible_subassembly import parts, sub_assembly

    parts(str(tmp_path))

    def lock_current(d):
        d.drive("Turn", 37, commit=False)
        d.lock_joint("Turn")
        assert d.joints[0]["locked"]
        assert not d.position_pending

    source, path = sub_assembly(str(tmp_path), extra=lock_current)
    top = cc.Design("Locked subassembly", kind="assembly", show=False)
    top.insert_design(path, transform=(200, 0, 0), grounded=True, flexible=True)
    joint = top.joints[0]
    assert joint["locked"]
    assert top.joint_value(joint["key"]) == pytest.approx(37)
    assert joint["key"] in top._feature(joint["id"])["data"]["locked_values"]
    with pytest.raises(cc.OpError, match="is locked"):
        top.drive(joint["name"], 70)
    nested_path = str(tmp_path / "Nested.cca")
    top.save(nested_path)
    outer = cc.Design("Outer", kind="assembly", show=False)
    outer.insert_design(nested_path, grounded=True, flexible=True)
    joint = outer.joints[0]
    assert joint["locked"]
    assert outer.joint_value(joint["key"]) == pytest.approx(37)
    assert joint["key"] in outer._feature(joint["id"])["data"]["locked_values"]
    outer.lock_joint(joint["name"], False)
    assert outer.drive(joint["name"], 55)["ok"]
    assert outer.joint_value(joint["name"]) == pytest.approx(55)


def test_consecutive_model_and_lock_undo_refreshes_the_live_solver_before_snapshotting():
    d, arm, j = hinge()
    d.lock_joint(j)
    d.edit("Pivot Angle", type="ball")
    assert d.joints[0]["type"] == "ball"   # leave the live solver with three values
    d.undo()   # return to a revolute, but do not read/wait for its result
    d.undo()   # unlock: the old ball solver must not be compared with the revolute snapshot
    assert d.joints[0]["type"] == "revolute"
    assert not d.joints[0]["locked"]
    d.redo()
    assert d.joints[0]["locked"]
    assert d.joints[0]["type"] == "revolute"

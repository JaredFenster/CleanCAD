"""Contact sets stop parts at each other; joint origins are named places joints can use; selection sets remember."""
import cleancad as cc
import pytest


def slider_rig():
    """A block on a slider running along X at a wall 40 mm off: their faces meet when the slide is 30."""
    d = cc.Design("rig", show=False)
    wall = d.component("Wall")
    d.box("W", 10, 40, 40, center=(45, 0))
    d.activate()
    d.ground(wall, True)
    block = d.component("Block")
    d.box("B", 10, 10, 10)
    d.activate()
    d.joint("J", "slider", a=(wall, d.origin(point=(0, 0, 5))), b=(block, d.origin(point=(0, 0, 5))), axis="x")
    assert not d.errors, d.errors
    return d, wall, block


def test_without_contact_it_goes_straight_through():
    d, _, _ = slider_rig()
    r = d.drive("J", 60)
    assert r["values"]["slide"] == pytest.approx(60)
    assert not r["limited"]


def test_contact_stops_it_at_the_wall():
    d, _, _ = slider_rig()
    d.contact_sets(True)
    r = d.drive("J", 60)
    assert r["limited"]
    # The wall's face is at x = 40, the block's front 5 past its centre.
    assert r["values"]["slide"] == pytest.approx(35, abs=0.1)
    assert r["values"]["slide"] < 35.01


def test_small_steps_get_close_to_touching_and_stop():
    d, _, _ = slider_rig()
    d.contact_sets(True)
    last = None
    for v in range(0, 60, 1):
        last = d.drive("J", v, commit=False)
    assert last["values"]["slide"] == pytest.approx(35, abs=1.01)


def test_it_can_back_away_again():
    d, _, _ = slider_rig()
    d.contact_sets(True)
    d.drive("J", 60)
    r = d.drive("J", 0)
    assert r["values"]["slide"] == pytest.approx(0)


def test_dragging_stops_too():
    d, _, block = slider_rig()
    d.contact_sets(True)
    r = d.drag(block, (100, 0, 5), grab=(0, 0, 5))
    assert d.joint_value("J", "slide") < 35.01


def test_parts_touching_at_the_start_can_still_move():
    d = cc.Design("touch", show=False)
    wall = d.component("Wall")
    d.box("W", 10, 40, 40, center=(10, 0))  # its face at x = 5
    d.activate()
    d.ground(wall, True)
    block = d.component("Block")
    d.box("B", 10, 10, 10)  # its face at x = 5: touching
    d.activate()
    d.joint("J", "slider", a=(wall, d.origin(point=(0, 0, 5))), b=(block, d.origin(point=(0, 0, 5))), axis="x")
    d.contact_sets(True)
    r = d.drive("J", -20)
    assert r["values"]["slide"] == pytest.approx(-20)


def test_only_the_set_collides():
    d, wall, block = slider_rig()
    d.contact_sets(True, occurrences=[block])  # the wall isn't in it
    r = d.drive("J", 60)
    assert r["values"]["slide"] == pytest.approx(60)


def test_a_revolute_arm_stops_at_a_post():
    d = cc.Design("arm", show=False)
    base = d.component("Base")
    d.cylinder("Hub", 10, 10)
    d.box("Post", 5, 5, 10, center=(0, 25))
    d.box("Post2", 5, 5, 10, center=(0, -25))
    d.activate()
    d.ground(base, True)
    arm = d.component("Arm")
    d.box("Bar", 40, 6, 5, center=(20, 20), plane=None)
    d.activate()
    d.joint("J", "revolute", a=(base, d.origin(point=(0, 0, 2))), b=(arm, d.origin(point=(0, 20, 2))))
    assert not d.errors, d.errors
    d.contact_sets(True)
    r = d.drive("J", 90)
    assert r["limited"]
    assert 40 < abs(r["values"]["rotation"]) < 90


def test_contact_is_undoable_and_saved(tmp_path):
    d, _, _ = slider_rig()
    d.contact_sets(True)
    assert d.contact_enabled
    d.undo()
    assert not d.contact_enabled
    d.redo()
    f = tmp_path / "c.ccd"
    d.save(f)
    again = cc.open(f)
    assert again.contact_enabled
    assert again.drive("J", 60)["limited"]


def test_joint_origin_is_used_by_a_joint():
    d = cc.Design("jo", show=False)
    a = d.component("A")
    d.box("BA", 20, 20, 10)
    d.activate()
    d.ground(a, True)
    b = d.component("B", transform=(100, 0, 0))
    d.box("BB", 10, 10, 10)
    d.activate()
    top = d.faces("Body1", occurrence=a).normal("+Z").first
    jo = d.joint_origin("Top", top, offset=(0, 0, 5))
    assert not d.errors, d.errors
    d.joint("J", "rigid", a=(a, d.origin(joint_origin=jo)), b=(b, d.origin(point=(0, 0, 0))))
    assert not d.errors, d.errors
    # B's origin lands 5 above A's top.
    assert d.world_point(b, (0, 0, 0))[2] == pytest.approx(15)


def test_joint_origin_lists_and_moves_with_its_face():
    d = cc.Design("jo", show=False)
    d.param("h", "10 mm")
    a = d.component("A")
    d.box("BA", 20, 20, "h")
    d.activate()
    d.ground(a, True)
    top = d.faces("Body1", occurrence=a).normal("+Z").first
    d.joint_origin("Top", top)
    assert d.joint_origins[0]["name"] == "Top"
    assert d.joint_origins[0]["position"][2] == pytest.approx(10)
    d.set(h="30 mm")
    assert d.joint_origins[0]["position"][2] == pytest.approx(30)


def test_joint_origin_after_the_joint_is_refused():
    d = cc.Design("jo", show=False)
    a = d.component("A")
    d.box("BA", 20, 20, 10)
    d.activate()
    d.ground(a, True)
    b = d.component("B", transform=(100, 0, 0))
    d.box("BB", 10, 10, 10)
    d.activate()
    d.joint("J", "rigid", a=(a, {"joint_origin": "Nope"}), b=(b, d.origin(point=(0, 0, 0))))
    assert d.errors


def test_selection_sets_remember_through_an_edit():
    d = cc.Design("sets", show=False)
    d.param("w", "40 mm")
    d.box("B", "w", 30, 10)
    top = d.faces().normal("+Z").first
    side = d.edges().parallel("Z").max("X").first
    d.selection_set("Mine", [top, side])
    assert [s["name"] for s in d.selection_sets] == ["Mine"]
    d.set(w="80 mm")
    got = d.selection_set_items("Mine")
    assert len(got) == 2
    assert got[0]["kind"] == "face" and got[1]["kind"] == "edge"
    assert got[0]["body"] == d.bodies[0]["id"]
    # Still the top face.
    t = d.topology(d.bodies[0]["name"])["faces"]
    assert any(f["topo"] == got[0]["topo"] or f.get("index") == got[0]["topo"] for f in t)


def test_selection_set_of_bodies_undo_and_delete():
    d = cc.Design("sets", show=False)
    d.box("A", 10, 10, 10)
    d.selection_set("All", [d.bodies[0]["name"]])
    assert d.selection_set_items("All")[0]["kind"] == "body"
    d.undo()
    assert d.selection_sets == []
    d.redo()
    d.delete_selection_set("All")
    assert d.selection_sets == []
    with pytest.raises(Exception):
        d.delete_selection_set("All")
    with pytest.raises(Exception):
        d.selection_set("", [d.bodies[0]["name"]])

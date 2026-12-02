"""Components, occurrences and joints, through the ops."""

import json
import math
import os

import pytest

import cleancad as cc


def plate(d, name="plate", w=40, h=20, t=5, hole=None):
    s = d.sketch(name + "_sk", "XY")
    s.rect((0, 0), (w, h))
    if hole:
        s.circle((w / 2, h / 2), d=hole)
    d.extrude(name, s, t)
    return d.bodies[-1]["id"]


def bar(d, name, length=100, width=20, t=10):
    """A bar along +X from the origin, in the active component: a body."""
    s = d.sketch(name + "_sk", "XY")
    s.rect((0, -width / 2), (length, width / 2))
    d.extrude(name, s, t)
    return [b for b in d.bodies if b["createdBy"] == name][0]["id"]


def near(a, b, tol=1e-6):
    return all(abs(x - y) <= tol for x, y in zip(a, b))


def test_a_design_without_components_is_as_before():
    d = cc.Design("plain", show=False)
    plate(d)
    assert d.components == [{"id": "", "name": "Root", "active": True, "occurrences": [""]}]
    assert d.occurrences == []
    assert d.info().get("assembly") is None
    assert d._feature("plate").get("component") is None
    assert "components" not in d._definition()


def test_new_component_takes_new_features():
    d = cc.Design("c", show=False)
    p = d.component("Arm")
    assert isinstance(p, cc.Placed)
    assert d.active_component == p.component
    body = bar(d, "arm")
    assert d._feature("arm")["component"] == p.component
    assert d.body(body)["owner"] == p.component
    assert d.body(body)["component"] is True
    d.activate()
    assert d.active_component == ""
    root = bar(d, "base")
    assert d.body(root)["owner"] == ""
    assert d.occurrences[0]["component_name"] == "Arm"
    assert d.occurrences[0]["name"] == "Arm:1"


def test_a_copy_shares_the_geometry_and_has_its_own_place():
    d = cc.Design("c", show=False)
    p = d.component("Arm")
    bar(d, "arm", length=100)
    d.activate()
    q = d.occurrence(p, transform=(0, 50, 0))
    assert d.world_point(q, (100, 0, 0)) == pytest.approx([100, 50, 0])
    assert d.world_point(p, (100, 0, 0)) == pytest.approx([100, 0, 0])
    # One body, built once; an edit shows in every occurrence.
    assert len(d.bodies) == 1
    v = d.bodies[0]["volume"]
    d.edit("arm", distance="20 mm")
    assert d.bodies[0]["volume"] == pytest.approx(2 * v)
    assert len(d.occurrences) == 2


def test_moving_an_occurrence_regenerates_nothing():
    d = cc.Design("c", show=False)
    p = d.component("Arm")
    bar(d, "arm")
    d.activate()
    assert d.info()["built"] >= 0
    built_before = d.info()
    d.move_occurrence(p, x=10, rz=90)
    info = d.info()
    assert info["built"] == 0
    assert all(f["cached"] for f in info["timeline"] if f["type"] != "joint")
    assert d.world_point(p, (100, 0, 0)) == pytest.approx([10, 100, 0], abs=1e-9)
    d.move_occurrence(p, relative=True, x=5)
    assert d.world_point(p, (100, 0, 0)) == pytest.approx([15, 100, 0], abs=1e-9)
    d.undo()
    assert d.world_point(p, (100, 0, 0)) == pytest.approx([10, 100, 0], abs=1e-9)
    d.undo()
    assert d.world_point(p, (100, 0, 0)) == pytest.approx([100, 0, 0], abs=1e-9)
    assert built_before["bodies"][0]["volume"] == d.info()["bodies"][0]["volume"]


def test_op_component_makes_one():
    d = cc.Design("c", show=False)
    s = d.sketch("sk", "XY")
    s.rect((0, 0), (10, 10))
    d.extrude("box", s, 5, op="component")
    comp = d._feature("box")["component"]
    assert comp
    assert d.errors == {}
    assert d.bodies[0]["owner"] == comp
    assert d.occurrences[0]["component"] == comp
    assert d.active_component == ""   # stays where it was, as Fusion's
    # Geometry didn't move.
    assert d.bodies[0]["bbox"][1] == pytest.approx([10, 10, 5])


def test_components_from_bodies():
    d = cc.Design("c", show=False)
    a = bar(d, "a", length=50)
    b = bar(d, "b", length=70)
    made = d.components_from_bodies([a, b], names=["First", "Second"])
    assert [m.name for m in made] == ["First", "Second"]
    assert [m.body for m in made] == [a, b]
    assert d.body(a)["owner"] == made[0].component
    assert d.body(b)["owner"] == made[1].component
    # A body whose component moved stays a body in it: it moves with the occurrence.
    d.move_occurrence(made[1], z=30)
    assert d.world_point(made[1], (0, 0, 0)) == pytest.approx([0, 0, 30])
    assert d.errors == {}
    d.undo()
    d.undo()
    assert d.body(a)["owner"] == ""


def test_join_and_cut_stay_in_their_component():
    d = cc.Design("c", show=False)
    bar(d, "root_bar")
    p = d.component("Arm")
    arm = bar(d, "arm")
    v_arm = d.body(arm)["volume"]
    d.activate()
    root_v = d.bodies[0]["volume"]
    # A cut in the root doesn't touch the component's body, in other coordinates.
    s = d.sketch("cutter", "XY")
    s.rect((0, -30), (5, 30))
    d.extrude("cut", s, 10, op="cut")
    assert d.body(arm)["volume"] == pytest.approx(v_arm)
    assert d.bodies[0]["volume"] < root_v
    # Asked to, by name: refused.
    s2 = d.sketch("cutter2", "XY")
    s2.rect((10, -30), (15, 30))
    d.extrude("cut2", s2, 10, op="cut", bodies=[arm])
    assert "activate" in " ".join(d.errors["cut2"])
    assert p


def test_fillet_of_another_components_body_is_refused():
    d = cc.Design("c", show=False)
    d.component("Arm")
    arm = bar(d, "arm")
    d.activate()
    d.fillet("f", d.edges(arm).parallel("Z").first, "1 mm")
    assert "activate" in " ".join(d.errors["f"])


def test_nested_components_compose_transforms():
    d = cc.Design("c", show=False)
    outer = d.component("Outer", transform={"x": 100})
    inner = d.component("Inner", transform={"y": 10})   # inside the active one: Outer
    assert str(inner) == str(outer) + "/" + inner.id
    bar(d, "b", length=10)
    d.activate()
    assert d.world_point(inner, (0, 0, 0)) == pytest.approx([100, 10, 0])
    d.move_occurrence(outer, rz=90, x=100)
    assert d.world_point(inner, (0, 0, 0)) == pytest.approx([100 - 10, 0, 0], abs=1e-9)
    # Placing Outer again places Inner again: every instance has a path of its own.
    twice = d.occurrence(outer.component, transform={"x": 500})
    paths = [o["path"] for o in d.occurrences]
    assert str(twice) + "/" + inner.id in paths
    assert d.world_point(str(twice) + "/" + inner.id, (0, 0, 0)) == pytest.approx([500, 10, 0], abs=1e-9)


def test_a_component_cant_go_inside_itself():
    d = cc.Design("c", show=False)
    outer = d.component("Outer")
    d.component("Inner")
    with pytest.raises(cc.OpError, match="inside itself"):
        d.occurrence(outer.component)
    d.activate(outer)
    with pytest.raises(cc.OpError, match="inside itself"):
        d.occurrence(outer.component)


def test_op_errors_name_the_field():
    d = cc.Design("c", show=False)
    p = d.component("Arm")
    with pytest.raises(cc.OpError, match="'component'"):
        d.occurrence("nosuch")
    with pytest.raises(cc.OpError, match="'occurrence'"):
        d.move_occurrence("o99", x=1)
    with pytest.raises(cc.OpError, match="'name'"):
        d.component("Arm")
    with pytest.raises(cc.OpError, match="transform"):
        d.move_occurrence(p, transform=[1, 2, 3, 4])
    d.activate()
    with pytest.raises(cc.OpError, match="'type'"):
        d.joint("J", "hinge", a=p, b=p)
    with pytest.raises(cc.OpError, match="'b'"):
        d.joint("J", "revolute", a=p, b=p)


def _two_bars(d):
    base = d.component("Base")
    base_body = bar(d, "base", length=100)
    d.activate()
    arm = d.component("Arm", activate=True)
    arm_body = bar(d, "arm", length=60)
    d.activate()
    return base, base_body, arm, arm_body


def test_revolute_on_geometry_snaps_and_drives():
    d = cc.Design("c", show=False)
    base, base_body, arm, arm_body = _two_bars(d)
    d.ground(base)
    # The base's right-hand end face and the arm's left-hand end face: their centres meet.
    a = d.faces(base_body, occurrence=base).normal("+X").first
    b = d.faces(arm_body, occurrence=arm).normal("-X").first
    d.joint("J1", "revolute", a=a, b=b, flip=True)
    assert d.errors == {}
    # The arm's end face centre is on the base's, and it lies along on from the base.
    assert d.world_point(arm, (0, 0, 5)) == pytest.approx([100, 0, 5], abs=1e-6)
    assert d.world_point(arm, (60, 0, 5))[0] == pytest.approx(160, abs=1e-6)
    # Nothing rebuilt to place it.
    assert d.info()["built"] == 0


def test_revolute_about_a_hole_with_limits():
    d = cc.Design("c", show=False)
    base = d.component("Base")
    s = d.sketch("bs", "XY")
    s.rect((0, -10), (100, 10))
    s.circle((90, 0), d=8)
    d.extrude("base", s, 10)
    base_body = d.bodies[0]["id"]
    d.activate()
    arm = d.component("Arm")
    s = d.sketch("as", "XY")
    s.rect((-10, -10), (70, 10))
    s.circle((0, 0), d=8)
    d.extrude("arm", s, 10)
    arm_body = [b for b in d.bodies if b["createdBy"] == "arm"][0]["id"]
    d.activate()
    d.ground(base)

    hole_a = d.faces(base_body).type("cylinder").first
    hole_b = d.faces(arm_body).type("cylinder").first
    d.joint("Pin", "revolute", a=hole_a, b=hole_b, offset="10 mm",
            limits={"rotation": ("-90 deg", "90 deg", "30 deg")})
    assert d.errors == {}
    assert d.joint_value("Pin") == pytest.approx(30)
    # Its rest; the arm's far end, 60 from the pin.
    for angle in (0, 45, -45):
        r = d.drive("Pin", angle)
        assert r["ok"] and not r["limited"]
        assert d.joint_value("Pin") == pytest.approx(angle)
        c, s_ = math.cos(math.radians(angle)), math.sin(math.radians(angle))
        z_axis_up = d.world_point(arm, (60, 0, 0))
        assert z_axis_up[0] == pytest.approx(90 + 60 * c, abs=1e-6)
        assert abs(z_axis_up[1]) == pytest.approx(60 * abs(s_), abs=1e-6)
    # Past a limit: stopped there, and flagged.
    r = d.drive("Pin", 120)
    assert r["limited"]
    assert d.joint_value("Pin") == pytest.approx(90)
    assert d.joints[0]["at_limit"] == ["rotation"]
    # Undo takes the drive back; nothing rebuilt.
    d.undo()
    assert d.joint_value("Pin") == pytest.approx(-45)
    assert d.info()["built"] == 0
    # Reference persists: an upstream edit moves the hole, and the joint with it.
    d.edit("arm", distance="20 mm")
    assert d.errors == {}
    assert d.refs("Pin")
    assert all(r["how"] in ("name", "context") for r in d.refs("Pin"))


def test_slider_cylindrical_ball_planar_pin_slot():
    d = cc.Design("c", show=False)
    base, base_body, arm, arm_body = _two_bars(d)
    d.ground(base)
    a = (base, d.origin(point=(0, 0, 0)))
    b = (arm, d.origin(point=(0, 0, 0)))
    for i, (kind, values, expect) in enumerate([
        ("slider", {"slide": 25}, (0, 0, 25)),
        ("cylindrical", {"rotation": 90, "slide": 10}, (0, 0, 10)),
        ("ball", {"yaw": 0, "pitch": 0, "roll": 0}, (0, 0, 0)),
        ("planar", {"rotation": 0, "slide1": 3, "slide2": 4}, (3, 4, 0)),
        ("pin_slot", {"rotation": 0, "slide": 7}, (7, 0, 0)),
    ]):
        name = "J%d" % i
        d.joint(name, kind, a=a, b=b)
        assert d.errors == {}, kind
        r = d.drive(name, values)
        assert r["ok"], kind
        assert d.world_point(arm, (0, 0, 0)) == pytest.approx(list(expect), abs=1e-6), kind
        d.delete(name)


def test_joint_axis_and_slide_directions():
    d = cc.Design("c", show=False)
    base, _, arm, _ = _two_bars(d)
    d.ground(base)
    d.joint("S", "slider", a=(base, d.origin(point=(0, 0, 0))), b=(arm, d.origin(point=(0, 0, 0))), axis="x")
    d.drive("S", 12)
    assert d.world_point(arm, (0, 0, 0)) == pytest.approx([12, 0, 0], abs=1e-6)
    d.delete("S")
    d.joint("P", "pin_slot", a=(base, d.origin(point=(0, 0, 0))), b=(arm, d.origin(point=(0, 0, 0))), slide="y")
    d.drive("P", {"slide": 9})
    assert d.world_point(arm, (0, 0, 0)) == pytest.approx([0, 9, 0], abs=1e-6)
    d.delete("P")
    with pytest.raises(cc.OpError, match="slide"):
        d.joint("Q", "pin_slot", a=(base, d.origin(point=(0, 0, 0))), b=(arm, d.origin(point=(0, 0, 0))), slide="z")
        assert "slide" in " ".join(d.errors["Q"])
        raise cc.OpError("'slide' reported")


def test_joint_angle_and_flip():
    d = cc.Design("c", show=False)
    base, _, arm, _ = _two_bars(d)
    d.ground(base)
    p0 = d.origin(point=(0, 0, 0))
    d.joint("J", "rigid", a=(base, p0), b=(arm, p0), angle="90 deg")
    assert d.world_point(arm, (10, 0, 0)) == pytest.approx([0, 10, 0], abs=1e-9)
    d.delete("J")
    d.joint("J", "rigid", a=(base, p0), b=(arm, p0), flip=True)
    assert d.world_point(arm, (0, 0, 10)) == pytest.approx([0, 0, -10], abs=1e-9)
    assert d.world_point(arm, (10, 0, 0)) == pytest.approx([10, 0, 0], abs=1e-9)


def test_limits_tightened_later_hold():
    d = cc.Design("c", show=False)
    base, _, arm, _ = _two_bars(d)
    d.ground(base)
    p0 = d.origin(point=(0, 0, 0))
    d.joint("J", "revolute", a=(base, p0), b=(arm, p0))
    d.drive("J", 80)
    d._op("feature.edit", feature="J", data={"limits": {"rotation": {"min": "-10 deg", "max": "45 deg"}}})
    assert d.joint_value("J") == pytest.approx(45)
    assert d.joints[0]["at_limit"] == ["rotation"]
    d._op("feature.edit", feature="J", data={"limits": {"rotation": {"min": "50 deg", "max": "10 deg"}}})
    assert "'limits.rotation'" in " ".join(d.errors["J"])


def test_motion_values_over_time_and_ping_pong():
    d = cc.Design("c", show=False)
    base, _, arm, _ = _two_bars(d)
    d.ground(base)
    p0 = d.origin(point=(0, 0, 0))
    d.joint("S", "slider", a=(base, p0), b=(arm, p0), limits={"slide": ("0 mm", "50 mm")})
    m = d.motion("S", values=[(0, 0), (1, 10), (2, 100)], duration=2, fps=10, sample=[arm])
    assert m["frames"] == 21
    assert m["values"][10] == pytest.approx(10)
    assert m["values"][-1] == pytest.approx(50)    # stopped by the limit
    assert m["limited"] > 0
    assert m["trace"][10][0][2] == pytest.approx(10)
    m = d.motion("S", from_=0, to=40, duration=1, fps=10, mode="ping_pong")
    assert m["values"][-1] == pytest.approx(40)
    with pytest.raises(cc.OpError, match="'to'"):
        d._doc.assembly_motion(json.dumps({"joint": "S", "value": "slide", "to": "nope nope"}))
    d.delete("S")
    d.joint("U", "slider", a=(base, p0), b=(arm, p0))
    with pytest.raises(cc.OpError, match="'to'"):
        d.motion("U")
    with pytest.raises(cc.OpError, match="'joint'"):
        d.motion("nosuch")
    with pytest.raises(cc.OpError, match="'mode'"):
        d.motion("U", to=1, mode="sideways")


def test_as_built_joint_moves_nothing():
    d = cc.Design("c", show=False)
    base, _, arm, _ = _two_bars(d)
    d.ground(base)
    d.move_occurrence(arm, x=30, y=40, rz=20)
    before = d.world(arm)
    d.as_built_joint("AB", "revolute", base, arm, origin=d.origin(point=(30, 40, 0)), on="a")
    assert d.errors == {}
    assert d.world(arm) == pytest.approx(before, abs=1e-9)
    assert d.joint_value("AB") == pytest.approx(0)
    d.drive("AB", 90)
    # Turning about (30, 40) in the world: the arm's origin stays on it.
    assert d.world_point(arm, (0, 0, 0)) == pytest.approx([30, 40, 0], abs=1e-6)
    p = d.world_point(arm, (10, 0, 0))
    assert p[0] == pytest.approx(30 + 10 * math.cos(math.radians(110)), abs=1e-6)
    assert p[1] == pytest.approx(40 + 10 * math.sin(math.radians(110)), abs=1e-6)


def test_rigid_group_keeps_together_and_ground():
    d = cc.Design("c", show=False)
    base, _, arm, _ = _two_bars(d)
    third = d.occurrence(arm.component, transform={"z": 100})
    d.move_occurrence(arm, y=50)
    d.rigid_group("RG", [arm, third])
    assert d.errors == {}
    d.drag(arm, (0, 500, 0), commit=True)
    assert d.world_point(arm, (0, 0, 0)) == pytest.approx([0, 500, 0], abs=1e-6)
    assert d.world_point(third, (0, 0, 0)) == pytest.approx([0, 450, 100], abs=1e-6)
    # Grounded: it holds, and so does what's in its group.
    d.ground(arm)
    r = d.drag(third, (9, 9, 9))
    assert not r["ok"]
    assert d.world_point(third, (0, 0, 0)) == pytest.approx([0, 450, 100], abs=1e-6)
    d.ground(arm, False)
    assert d.drag(third, (1, 2, 3))["ok"]


def _four_bar(d, a=40, b=120, c=100, ground=130, angle=0.3):
    """Links along +X, assembled in place, with as-built joints at world points (so that they close)."""
    s = d.component("Frame")
    bar(d, "frame", length=ground)
    d.activate()
    d.ground(s)

    def link(name, length, x, y, rot):
        p = d.component(name, transform={"x": x, "y": y, "rz": math.degrees(rot)})
        bar(d, name.lower(), length=length)
        d.activate()
        return p

    ax, ay = a * math.cos(angle), a * math.sin(angle)
    dx, dy = ground - ax, -ay
    length = math.hypot(dx, dy)
    beta = math.acos((b * b + length * length - c * c) / (2 * b * length))
    cang = math.atan2(dy, dx) + beta
    bx, by = ax + b * math.cos(cang), ay + b * math.sin(cang)
    rang = math.atan2(by, bx - ground)
    crank = link("Crank", a, 0, 0, angle)
    coupler = link("Coupler", b, ax, ay, cang)
    rocker = link("Rocker", c, ground, 0, rang)
    d.as_built_joint("J1", "revolute", s, crank, origin=d.origin(point=(0, 0, 0)))
    d.as_built_joint("J2", "revolute", crank, coupler, origin=d.origin(point=(ax, ay, 0)))
    d.as_built_joint("J3", "revolute", s, rocker, origin=d.origin(point=(ground, 0, 0)))
    d.as_built_joint("J4", "revolute", coupler, rocker, origin=d.origin(point=(bx, by, 0)))
    return s, crank, coupler, rocker


def test_a_loop_of_joints_closes_and_follows():
    d = cc.Design("c", show=False)
    s, crank, coupler, rocker = _four_bar(d)
    info = d.assembly()
    assert d.errors == {}
    assert info["loops"] == 1
    assert info["dof"] == 1
    for delta in (20, 120, 240, 359):
        r = d.drive("J1", delta)
        assert r["ok"]
        # The coupler's far end and the rocker's stay together.
        assert near(d.world_point(coupler, (120, 0, 0)), d.world_point(rocker, (100, 0, 0)), 1e-3)
        # The rocker turns about its pivot; the crank about its own.
        assert near(d.world_point(rocker, (0, 0, 0)), (130, 0, 0), 1e-6)
    # Saved and reopened: the same pose.


def test_motion_play_range_and_links():
    d = cc.Design("c", show=False)
    s, crank, coupler, rocker = _four_bar(d)
    m = d.motion("J1", to=360, from_=0, duration=1, fps=60, sample=[rocker])
    assert m["frames"] == 61
    assert m["stuck"] == 0
    assert m["values"][-1] == pytest.approx(math.radians(360))
    assert m["ms_mean"] < 16
    # Nothing committed by it: it undoes nothing, and the design is as it was.
    assert d.joint_value("J1") == pytest.approx(360)
    assert d.commit_pose("kept") is True
    assert d.joint_value("J1") == pytest.approx(360)
    d.undo()
    assert d.joint_value("J1") == pytest.approx(0)


def test_motion_link_gears():
    d = cc.Design("c", show=False)
    base, _, arm, _ = _two_bars(d)
    d.ground(base)
    other = d.occurrence(arm.component, transform={"y": 100})
    d.joint("G1", "revolute", a=(base, d.origin(point=(0, 0, 0))), b=(arm, d.origin(point=(0, 0, 0))))
    d.joint("G2", "revolute", a=(base, d.origin(point=(0, 100, 0))), b=(other, d.origin(point=(0, 0, 0))),
            limits={"rotation": ("-40 deg", "40 deg")})
    d.motion_link("ML", "G1", "G2", ratio=-0.5)
    assert d.errors == {}
    d.drive("G1", 60)
    assert d.joint_value("G2") == pytest.approx(-30)
    # The follower's limit stops the driver.
    r = d.drive("G1", 180)
    assert r["limited"]
    assert d.joint_value("G2") == pytest.approx(-40)
    assert d.joint_value("G1") == pytest.approx(80)
    # Rack: 360 deg : 10 mm.
    d.delete("ML")
    rack = d.occurrence(arm.component, transform={"y": 200})
    d.joint("R", "slider", a=(base, d.origin(point=(0, 200, 0))), b=(rack, d.origin(point=(0, 0, 0))), axis="x")
    d.motion_link("MR", "G1", "R", a_amount="360 deg", b_amount="10 mm", b_value="slide")
    d.drive("G1", 720)
    assert d.joint_value("R") == pytest.approx(20)
    # Link errors name the field.
    d.motion_link("Bad", "G1", "R", ratio=1, b_value="nope")
    assert "b_value" in " ".join(d.errors["Bad"])


def test_over_constrained_joint_turns_red():
    d = cc.Design("c", show=False)
    base, _, arm, _ = _two_bars(d)
    d.ground(base)
    d.joint("J1", "revolute", a=(base, d.origin(point=(0, 0, 0))), b=(arm, d.origin(point=(0, 0, 0))))
    d.joint("J2", "revolute", a=(base, d.origin(point=(50, 0, 0))), b=(arm, d.origin(point=(0, 0, 0))))
    assert "over-constrained" in " ".join(d.errors["J2"])
    assert not [j for j in d.joints if j["name"] == "J2"][0]["ok"]
    # The other still goes, saying the loop through it isn't held.
    r = d.drive("J1", 30)
    assert d.joint_value("J1") == pytest.approx(30)
    assert not r["ok"] and "J2" in r["message"] and "over-constrained" in r["message"]
    # Suppressed, it's gone from the solve.
    d.suppress("J2")
    assert "J2" not in d.errors
    assert d.assembly()["loops"] == 0


def test_rolled_back_joint_leaves_things_where_they_were():
    d = cc.Design("c", show=False)
    base, _, arm, _ = _two_bars(d)
    d.ground(base)
    d.move_occurrence(arm, z=77)
    d.joint("J1", "rigid", a=(base, d.origin(point=(10, 0, 0))), b=(arm, d.origin(point=(0, 0, 0))))
    assert d.world_point(arm, (0, 0, 0)) == pytest.approx([10, 0, 0], abs=1e-9)
    d.rollback("arm")
    assert d.world_point(arm, (0, 0, 0)) == pytest.approx([0, 0, 77], abs=1e-9)
    d.rollback(None)
    assert d.world_point(arm, (0, 0, 0)) == pytest.approx([10, 0, 0], abs=1e-9)


def test_joint_expressions_follow_parameters():
    d = cc.Design("c", show=False)
    base, _, arm, _ = _two_bars(d)
    d.param("reach", "30 mm")
    d.param("top", "60 deg")
    d.ground(base)
    d.joint("S", "slider", a=(base, d.origin(point=("reach", 0, 0))), b=(arm, d.origin(point=(0, 0, 0))),
            offset="reach / 2", limits={"slide": ("0 mm", "reach * 2")})
    assert d.errors == {}
    assert d.world_point(arm, (0, 0, 0)) == pytest.approx([30, 0, 15], abs=1e-6)
    d.set(reach="40 mm")
    assert d.world_point(arm, (0, 0, 0)) == pytest.approx([40, 0, 20], abs=1e-6)
    r = d.drive("S", 100)
    assert r["limited"]
    assert d.joint_value("S") == pytest.approx(80)
    assert d.info()["built"] == 0
    # An expression on a parameter that's gone is refused, as a feature's is.
    with pytest.raises(cc.OpError):
        d.remove_param("reach")


def test_preview_commits_nothing():
    d = cc.Design("c", show=False)
    base, _, arm, _ = _two_bars(d)
    d.ground(base)
    n = len(d.timeline())
    gen = d._doc.generation
    p = d.joint("J", "rigid", a=(base, d.origin(point=(9, 0, 0))), b=(arm, d.origin(point=(0, 0, 0))), preview=True)
    occ = [o for o in p["assembly"]["occurrences"] if o["path"] == str(arm)][0]
    assert occ["transform"][3] == pytest.approx(9)
    assert len(d.timeline()) == n
    assert d._doc.generation == gen
    # An op on occurrences previews too.
    p = d.preview("occurrence.move", occurrence=str(arm), x=33)
    assert [o for o in p["assembly"]["occurrences"] if o["path"] == str(arm)][0]["transform"][3] == pytest.approx(33)
    assert d.world(arm)[3] == pytest.approx(0)


def test_deleting_an_occurrence_takes_its_joints():
    d = cc.Design("c", show=False)
    base, _, arm, _ = _two_bars(d)
    copy = d.occurrence(arm.component)
    d.joint("J", "rigid", a=(base, d.origin(point=(0, 0, 0))), b=(copy, d.origin(point=(0, 0, 0))))
    assert "J" in [t[0] for t in d.timeline()]
    d.delete_occurrence(copy)
    assert "J" not in [t[0] for t in d.timeline()]
    assert d.errors == {}
    assert len(d.occurrences) == 2
    d.undo()
    assert "J" in [t[0] for t in d.timeline()]
    # The last occurrence takes the component and its features.
    n = len(d.bodies)
    d.delete_occurrence(base)
    assert len(d.bodies) == n - 1
    assert d.component is not None
    assert [c["name"] for c in d.components] == ["Root", "Arm"]


def test_sub_assembly_rides_and_flexes():
    """A sub-assembly's joint works in each of its occurrences on its own; it moves as a whole
    when its parent does."""
    d = cc.Design("c", show=False)
    sub = d.component("Sub")
    base = d.component("SubBase")
    bar(d, "sb", length=20)
    d.activate(sub)
    arm = d.component("SubArm")
    bar(d, "sa", length=30)
    d.activate(sub)
    d.joint("Hinge", "revolute", a=(str(base.id), d.origin(point=(0, 0, 0))), b=(str(arm.id), d.origin(point=(0, 0, 0))))
    d.activate()
    other = d.occurrence(sub.component, transform={"x": 1000})
    assert d.errors == {}
    joints = d.joints
    assert sorted(j["key"].split("@")[1] for j in joints) == sorted([str(sub), str(other)])
    # Each instance's hinge drives its own arm.
    d.drive("Hinge", 90, prefix=str(other))
    arm_a = str(sub) + "/" + arm.id
    arm_b = str(other) + "/" + arm.id
    assert d.world_point(arm_b, (30, 0, 0)) == pytest.approx([1000, 30, 0], abs=1e-6)
    assert d.world_point(arm_a, (30, 0, 0)) == pytest.approx([30, 0, 0], abs=1e-6)
    # The sub-assembly moved takes all of it along.
    d.drag(other, (2000, 0, 0), commit=True)
    assert d.world_point(arm_b, (30, 0, 0)) == pytest.approx([2000, 30, 0], abs=1e-6)
    assert d.world_point(str(other) + "/" + base.id, (0, 0, 0)) == pytest.approx([2000, 0, 0], abs=1e-6)
    assert d.joint_value(d.joints[1]["key"]) == pytest.approx(90)


def test_a_joint_on_a_nested_part_moves_its_top_occurrence():
    d = cc.Design("c", show=False)
    base = d.component("Base")
    bar(d, "b", length=10)
    d.activate()
    d.ground(base)
    sub = d.component("Sub")
    inner = d.component("Inner", transform={"x": 5})
    bar(d, "i", length=10)
    d.activate()
    d.joint("J", "rigid", a=(base, d.origin(point=(100, 0, 0))), b=(str(inner), d.origin(point=(0, 0, 0))))
    assert d.errors == {}
    # The nested part lands on the point; its parent goes along.
    assert d.world_point(inner, (0, 0, 0)) == pytest.approx([100, 0, 0], abs=1e-6)
    assert d.world_point(sub, (0, 0, 0)) == pytest.approx([95, 0, 0], abs=1e-6)


def test_feature_with_reference_into_a_moved_occurrence():
    """A sketch on a face of another component's occurrence: placed as the occurrence sits, kept
    as it sat (no regeneration when that occurrence moves later)."""
    d = cc.Design("c", show=False)
    tower = d.component("Tower", transform={"x": 100, "z": 20})
    t = bar(d, "tower", length=10)
    d.activate()
    top = d.faces(t, occurrence=tower).normal("+Z").first
    s = d.sketch("on_top", top)
    s.rect((-1, -1), (1, 1))
    d.extrude("post", s, 5)
    assert d.errors == {}
    post = [b for b in d.bodies if b["createdBy"] == "post"][0]
    # Tower's top is at z = 10 in its own coordinates, 30 in the root's.
    assert post["bbox"][0][2] == pytest.approx(30, abs=1e-6)
    assert post["bbox"][1][2] == pytest.approx(35, abs=1e-6)
    d.move_occurrence(tower, x=500)
    assert d.info()["built"] == 0
    post2 = [b for b in d.bodies if b["createdBy"] == "post"][0]
    assert post2["bbox"][0][2] == pytest.approx(30, abs=1e-6)


def test_plane_from_a_moved_occurrences_face():
    d = cc.Design("c", show=False)
    p = d.component("P", transform={"z": 50})
    b = bar(d, "pb", length=10)
    d.activate()
    d.plane("Pl", base=d.faces(b, occurrence=p).normal("+Z").first, offset=1)
    assert d.errors == {}
    planes = d.info()["planes"]
    assert planes[0]["origin"][2] == pytest.approx(61, abs=1e-6)


def test_project_from_a_moved_occurrence():
    d = cc.Design("c", show=False)
    p = d.component("P", transform={"x": 200})
    b = bar(d, "pb", length=10)
    d.activate()
    s = d.sketch("sk", "XY")
    s.project(b + "@" + str(p), edges=[d.edges(b).parallel("X").first])
    assert d.errors == {}
    xs = [c for c in s.curves if c.get("projected")]
    assert xs
    # The bar runs x = 0..10 in its component, 200..210 where it sits.
    pts = s.points
    assert min(pts[xs[0]["p0"]][0], pts[xs[0]["p1"]][0]) == pytest.approx(200, abs=1e-6)


def test_profile_sketch_from_a_component_placed_elsewhere_is_refused():
    d = cc.Design("c", show=False)
    s = d.sketch("sk", "XY")
    s.rect((0, 0), (10, 10))
    p = d.component("P", transform={"x": 50})
    with pytest.raises(cc.OpError, match="'profiles'"):
        d.extrude("e", s, 5)
    # Placed the same way it's fine.
    d.move_occurrence(p, x=0)
    d.extrude("e", s, 5)
    assert d.errors == {}


def test_saved_and_reopened(tmp_path):
    d = cc.Design("c", show=False)
    s, crank, coupler, rocker = _four_bar(d)
    d.drive("J1", 77)
    pose = d.world(rocker)
    active = d.active_component
    path = tmp_path / "a.ccd"
    d.save(path)
    e = cc.open(path, show=False)
    assert e.world(rocker) == pytest.approx(pose, abs=1e-6)
    assert e.joint_value("J1") == pytest.approx(77)
    assert e.active_component == active
    assert e.errors == {}
    assert [c["name"] for c in e.components] == [c["name"] for c in d.components]
    # And goes on working.
    assert e.drive("J1", 100)["ok"]


def test_older_design_opens_as_one_root(tmp_path):
    """A design saved before components: no keys for them; features in the root."""
    import zipfile
    d = cc.Design("old", show=False)
    plate(d)
    defn = d._definition()
    for k in ("components", "occurrences", "activeComponent"):
        defn.pop(k, None)
    path = tmp_path / "old.ccd"
    with zipfile.ZipFile(path, "w") as z:
        z.writestr("design.json", json.dumps(defn))
    e = cc.open(path, show=False)
    assert e.errors == {}
    assert e.bodies[0]["owner"] == ""
    assert e.components[0]["id"] == ""
    # And takes components from here on.
    p = e.component("New")
    bar(e, "n")
    assert e.body([b for b in e.bodies if b["createdBy"] == "n"][0]["id"])["owner"] == p.component


def test_undo_of_every_assembly_op_comes_back():
    d = cc.Design("c", show=False)
    base, _, arm, _ = _two_bars(d)
    d.ground(base)
    defn = d._definition()
    d.rename_occurrence(arm, "Lever")
    d.rename_component(arm.component, "LeverComp")
    q = d.occurrence(arm.component)
    d.move_occurrence(q, x=5)
    d.delete_occurrence(q)
    d.ground(base, False)
    with d.transaction("x"):
        d.occurrence(arm.component)
        d.occurrence(arm.component)
    d.undo()
    for _ in range(6):
        d.undo()
    assert d._definition() == defn


def test_transaction_keeps_one_undo_step():
    d = cc.Design("c", show=False)
    base, _, arm, _ = _two_bars(d)
    n = len(d.occurrences)
    with d.transaction("many"):
        for i in range(5):
            d.occurrence(arm.component, transform={"x": i * 10})
    assert len(d.occurrences) == n + 5
    d.undo()
    assert len(d.occurrences) == n


def test_selection_form_with_occurrence_binds_and_keeps_old_form():
    d = cc.Design("c", show=False)
    p = d.component("A")
    b = bar(d, "b")
    d.activate()
    f = d.faces(b, occurrence=p).normal("+Z").first
    # As the view's pick gives it: {'body', 'kind', 'index', 'topo', 'occurrence'}.
    item = {"body": b, "kind": "face", "index": 0, "topo": f["topo"], "occurrence": str(p)}
    ref = d.ref(item)
    assert "face" in ref
    # Old form, no occurrence: as ever.
    item2 = {"body": b, "kind": "face", "index": 0, "topo": f["topo"]}
    assert "face" in d.ref(item2)
    # A scene object's id for a body works where a body id does.
    assert d._doc.topology_json(b)
    d.plane("Pl", base={"body": b + "@" + str(p), "kind": "face", "topo": f["topo"]}, offset=1)
    assert d.errors == {}


@pytest.mark.skipif(os.environ.get("CC_SKIP_SLOW") == "1", reason="slow")
def test_many_occurrences_stay_quick():
    d = cc.Design("c", show=False)
    p = d.component("P")
    bar(d, "pb", length=10)
    d.activate()
    with d.transaction("many"):
        for i in range(400):
            d.occurrence(p.component, transform={"x": i * 20})
    a = d.assembly()
    assert a["parts"] == 402
    assert a["solve_ms"] < 50
    d.move_occurrence(p, x=-5)
    assert d.info()["built"] == 0


def test_mate_puts_an_underside_on_a_top():
    # The Joint dialog's joints meet face to face (Fusion's): a block's underside picked onto a
    # rail's top sits on it; its top picked onto the rail's top turns it over onto it. Without
    # mate (joints made before), b's z lines up with a's and both sank into the rail.
    def place(face, mate):
        d = cc.Design("mate", show=False)
        rail = d.component("Rail")
        s = d.sketch("rs", "XY")
        s.rect((0, 0), (100, 10))
        d.extrude("RE", s, 10)
        d.activate()
        blk = d.component("Block")
        s = d.sketch("bs", "XY")
        s.rect((0, 30), (20, 50))
        d.extrude("BE", s, 10)
        d.activate()
        d.ground(rail, True)
        rb, bb = d.bodies[0]["name"], d.bodies[1]["name"]
        d.joint("J", "rigid", a=d.faces(rb, occurrence=rail).normal("+Z").first,
                b=d.faces(bb, occurrence=blk).normal(face).first, mate=mate)
        assert d.errors == {}
        return d.world(blk), d.interference()
    w, hits = place("-Z", True)
    assert hits == [] and w[11] == pytest.approx(10) and w[10] == pytest.approx(1)   # on top, upright
    w, hits = place("+Z", True)
    assert hits == [] and w[11] == pytest.approx(20) and w[10] == pytest.approx(-1)  # on top, turned over
    w, hits = place("-Z", False)
    assert hits   # (as before: sunk in)


def test_a_copy_of_a_component_is_on_the_timeline():
    """Copying an occurrence is a timeline entry: rolled back or suppressed the copy isn't there; deleting one deletes the other."""
    d = cc.Design("c", show=False)
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), 10, 10)
    d.extrude("E", s, 5, op="component")
    q = d.occurrences[0]["path"]
    n0 = len(d.timeline())
    c = d.copy_occurrence(q, transform=(30, 0, 0))
    tl = d.timeline()
    assert len(tl) == n0 + 1 and tl[-1][1] == "copy_component", tl
    paths = lambda: sorted(o["path"] for o in d.assembly()["occurrences"])
    assert len(paths()) == 2, d.assembly()["occurrences"]
    # Rolled back: the copy isn't there.
    d.rollback("E")
    assert len(paths()) == 1
    d.rollback(None)
    assert len(paths()) == 2
    # Suppressed likewise.
    d.suppress(tl[-1][0])
    assert len(paths()) == 1
    d.suppress(tl[-1][0], False)
    assert len(paths()) == 2
    # Deleting the entry deletes the copy.
    d.delete(tl[-1][0])
    assert len(d.occurrences) == 1 and len(d.timeline()) == n0
    d.undo()
    assert len(d.occurrences) == 2
    # Deleting the copy deletes the entry.
    d.delete_occurrence(c)
    assert len(d.timeline()) == n0 and len(d.occurrences) == 1


def test_copy_in_an_assembly(tmp_path):
    p = cc.Design("part", show=False)
    s = p.sketch("s", "XY")
    s.rect_center((0, 0), 10, 10)
    p.extrude("E", s, 5)
    path = str(tmp_path / "part.ccd")
    p.save(path)
    a = cc.Design("asm", kind="assembly", show=False)
    q = a.insert_design(path)
    a.copy_occurrence(q, transform=(20, 0, 0))
    assert [t[1] for t in a.timeline()][-1] == "copy_component"
    assert len(a.assembly()["occurrences"]) == 2


def test_joints_to_the_origin_a_construction_plane_and_a_sketch():
    """A joint's side may be the origin's planes / axes / point (the ground), a construction plane or a sketch's point:
    which occurrence it's on is worked out from what it is."""
    d = cc.Design("j", show=False)
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), 10, 10)
    d.extrude("E", s, 4, op="component")
    q = d.occurrences[0]["path"]
    d.move_occurrence(q, x=30, y=5, z=7)
    top = d.faces("Body1", occurrence=q).normal("+Z").first
    # The part's top face onto the root's XY plane at the origin.
    d.joint("J", "rigid", a=d.origin(geometry="XY"), b=top, mate=True)
    assert not d.errors, d.errors
    w = d.world(q)
    assert abs(w[3]) < 1e-6 and abs(w[7]) < 1e-6 and abs(w[11] + 4) < 1e-6, w   # top face on z = 0, centred
    d.undo()
    # Onto an offset construction plane.
    d.plane("P", base="XY", offset=20)
    d.joint("J", "rigid", a=d.origin(geometry="P"), b=top, mate=True)
    assert not d.errors, d.errors
    assert abs(d.world(q)[11] - 16) < 1e-6, d.world(q)
    d.undo()
    # Onto a sketch's point.
    k = d.sketch("k", "XY")
    pt = k.point((12, -3))
    d.joint("J", "rigid", a=d.origin(geometry=k.ref(pt)), b=top, mate=True)
    assert not d.errors, d.errors
    w = d.world(q)
    assert abs(w[3] - 12) < 1e-6 and abs(w[7] + 3) < 1e-6, w


def test_a_tangent_mate_finds_the_round_ones_radius_either_way_round():
    """The Mate dialog's tangent: a flat face and a round one, picked in either order; the joint finds the radius."""
    for order in ("flat_first", "round_first"):
        d = cc.Design("t", show=False)
        s = d.sketch("s", "XY")
        s.rect_center((0, 0), 60, 40)
        d.extrude("Plate", s, 5, op="component")
        plate = d.occurrences[0]["path"]
        d.ground(plate, True)
        k = d.sketch("k", "XZ")
        k.circle((0, 0), d="8 mm")
        d.extrude("Pin", k, 20, op="component")
        pin = [o["path"] for o in d.occurrences if o["path"] != plate][0]
        d.move_occurrence(pin, z=30)
        top = d.faces(d.bodies[0]["id"], occurrence=plate).normal("+Z").first
        side = d.faces(d.bodies[1]["id"], occurrence=pin).type("cylinder").first
        a, b = (top, side) if order == "flat_first" else (side, top)
        d.joint("T", "tangent", a=a, b=b)
        assert not d.errors, (order, d.errors)
        w = d.world(pin)
        assert abs(w[11] - 9) < 1e-6, (order, w)   # the pin's axis 4 mm over the plate's top (z = 5)


def test_one_mate_feature_holds_several_mates():
    # SolidWorks' PropertyManager kept open: several mates between the same parts in one feature ("more"), as if each were
    # its own: the block set down on the rail and against its end face, the same pose either way.
    import json

    d = cc.Design("multi", show=False)
    rail = d.component("Rail")
    s = d.sketch("rs", "XY")
    s.rect((0, 0), (100, 10))
    d.extrude("RE", s, 10)
    d.activate()
    blk = d.component("Block")
    s = d.sketch("bs", "XY")
    s.rect((30, 30), (50, 50))
    d.extrude("BE", s, 10)
    d.activate()
    d.ground(rail, True)
    rb, bb = d.bodies[0]["name"], d.bodies[1]["name"]
    d.mate("M1", "coincident", a=d.faces(rb, occurrence=rail).normal("+Z").first, b=d.faces(bb, occurrence=blk).normal("-Z").first)
    d.mate("M2", "coincident", a=d.faces(rb, occurrence=rail).normal("-X").first, b=d.faces(bb, occurrence=blk).normal("+X").first)
    assert d.errors == {}
    two = d.world(blk)
    data = {f["name"]: f["data"] for f in json.loads(d._doc.definition_json())["features"]}
    d.delete("M2")
    d.edit("M1", more=[data["M2"]])
    assert d.errors == {}
    one = d.world(blk)
    assert one == pytest.approx(two, abs=1e-6)
    assert len([t for t in d.timeline() if t[1] == "joint"]) == 1


def test_mate_more_makes_one_feature_of_several_mates_as_picked():
    # d.mate(more=...) with faces as picked (not stored yet): each mate's sides bound to their occurrences, as the main one's.
    d = cc.Design("multi2", show=False)
    plate = d.component("Plate")
    s = d.sketch("ps", "XY")
    s.rect_center((0, 0), 60, 40)
    d.extrude("PE", s, 5)
    d.activate()
    blk = d.component("Block")
    s = d.sketch("bs", "XY")
    s.rect((20, -20), (30, -10))
    d.extrude("BE", s, 10)
    d.activate()
    d.ground(plate, True)
    d.move_occurrence(blk, x=-5, y=3, z=9)
    pb, bb = d.bodies[0]["name"], d.bodies[1]["name"]
    P = lambda n: d.faces(pb, occurrence=plate).normal(n).first
    B = lambda n: d.faces(bb, occurrence=blk).normal(n).first
    d.mate("M", "coincident", a=P("-Y"), b=B("-Y"), flip=True,
           more=[("coincident", P("+X"), B("+X"), {"flip": True}), ("distance", P("+Z"), B("+Z"), {"distance": "10 mm", "flip": True})])
    assert d.errors == {}
    assert len([t for t in d.timeline() if t[1] == "joint"]) == 1
    occ = {o["path"]: o for o in d.assembly()["occurrences"]}
    assert occ[str(blk)]["fully_constrained"]
    w = d.world(blk)
    assert [round(w[3], 6), round(w[7], 6), round(w[11], 6)] == [0, 0, 5]


def test_each_occurrence_says_whether_its_fully_constrained():
    d = cc.Design("dof", show=False)
    rail = d.component("Rail")
    s = d.sketch("rs", "XY")
    s.rect((0, 0), (100, 10))
    d.extrude("RE", s, 10)
    d.activate()
    blk = d.component("Block")
    s = d.sketch("bs", "XY")
    s.rect((30, 30), (50, 50))
    d.extrude("BE", s, 10)
    d.activate()
    d.ground(rail, True)
    rb, bb = d.bodies[0]["name"], d.bodies[1]["name"]
    occ = lambda: {o["path"]: o for o in d.assembly()["occurrences"]}
    assert occ()[str(blk)]["free_dof"] == 6 and not occ()[str(blk)]["fully_constrained"]
    d.mate("M1", "coincident", a=d.faces(rb, occurrence=rail).normal("+Z").first, b=d.faces(bb, occurrence=blk).normal("-Z").first)
    d.mate("M2", "coincident", a=d.faces(rb, occurrence=rail).normal("-X").first, b=d.faces(bb, occurrence=blk).normal("+X").first)
    assert occ()[str(blk)]["free_dof"] == 1
    d.mate("M3", "coincident", a=d.faces(rb, occurrence=rail).normal("-Y").first, b=d.faces(bb, occurrence=blk).normal("+Y").first)
    assert d.errors == {}
    assert occ()[str(blk)]["free_dof"] == 0 and occ()[str(blk)]["fully_constrained"]
    assert occ()[str(rail)]["fully_constrained"]   # (grounded)

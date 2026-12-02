'CleanCAD regression coverage.'

import json
import math
import zipfile

import pytest

import cleancad as cc

TOL = 1e-6           # mm and rad: what a loop's joints hold to


def bar(d, name, length=100, width=10, t=5):
    s = d.sketch(name + "_sk", "XY")
    s.rect((0, -width / 2), (length, width / 2))
    d.extrude(name, s, t)


def link(d, name, length, transform, parent=None):
    p = d.component(name, transform=transform, parent=parent)
    bar(d, name.lower(), length=length)
    d.activate()
    return p


def four_bar_pose(a, b, c, ground, angle):
    """The open branch at a crank angle: (A, coupler angle, B, rocker angle)."""
    ax, ay = a * math.cos(angle), a * math.sin(angle)
    dx, dy = ground - ax, -ay
    L = math.hypot(dx, dy)
    beta = math.acos((b * b + L * L - c * c) / (2 * b * L))
    cang = math.atan2(dy, dx) + beta
    bx, by = ax + b * math.cos(cang), ay + b * math.sin(cang)
    return (ax, ay), cang, (bx, by), math.atan2(by, bx - ground)


def four_bar(d, a=40, b=120, c=100, ground=130, angle=0.3, close="revolute", sub=None, split=False):
    """A planar four-bar in the XY plane, links along their own +X, assembled in place with as-built joints at world
    points (each value 0 where it starts). sub: the rocker inside a sub-assembly placed with that transform. split: the
    coupler in two halves hinged in the middle, "H" (a five-bar: two values)."""
    frame = d.component("Frame")
    bar(d, "frame", length=ground)
    d.activate()
    d.ground(frame)
    (ax, ay), cang, (bx, by), rang = four_bar_pose(a, b, c, ground, angle)
    crank = link(d, "Crank", a, {"rz": math.degrees(angle)})
    mx, my = ax + b / 2 * math.cos(cang), ay + b / 2 * math.sin(cang)
    coupler = link(d, "Coupler", b / 2 if split else b, {"x": ax, "y": ay, "rz": math.degrees(cang)})
    coupler2 = link(d, "Coupler2", b / 2, {"x": mx, "y": my, "rz": math.degrees(cang)}) if split else None
    if sub is not None:
        holder = d.component("RockerSub", transform=sub)
        d.activate()
        m = d.world(holder)
        R = [[m[0], m[1], m[2]], [m[4], m[5], m[6]], [m[8], m[9], m[10]]]
        t = (m[3], m[7], m[11])
        local = [sum(R[k][i] * ((ground, 0, 0)[k] - t[k]) for k in range(3)) for i in range(3)]
        turn = math.degrees(rang - math.atan2(R[1][0], R[0][0]))
        inner = link(d, "Rocker", c, {"x": local[0], "y": local[1], "z": local[2], "rz": turn}, parent=holder.component)
        rocker = str(holder) + "/" + inner.id
    else:
        rocker = link(d, "Rocker", c, {"x": ground, "rz": math.degrees(rang)})
    d.as_built_joint("J1", "revolute", frame, crank, origin=d.origin(point=(0, 0, 0)))
    d.as_built_joint("J2", "revolute", crank, coupler, origin=d.origin(point=(ax, ay, 0)))
    d.as_built_joint("J3", "revolute", frame, rocker, origin=d.origin(point=(ground, 0, 0)))
    d.as_built_joint("J4", close, coupler2 if split else coupler, rocker, origin=d.origin(point=(bx, by, 0)))
    if split:
        d.as_built_joint("H", "revolute", coupler, coupler2, origin=d.origin(point=(mx, my, 0)))
    return {"frame": frame, "crank": crank, "coupler": coupler, "coupler2": coupler2, "rocker": rocker,
            "abcd": (a, b, c, ground), "angle": angle}


def pin_gap(d, p):
    """The coupler's far end against the rocker's (the closing joint's two places, measured on the parts)."""
    a, b, c, ground = p["abcd"]
    end = d.world_point(p["coupler2"], (b / 2, 0, 0)) if p["coupler2"] else d.world_point(p["coupler"], (b, 0, 0))
    return math.dist(end, d.world_point(p["rocker"], (c, 0, 0)))


def rocker_angle(d, p):
    q0 = d.world_point(p["rocker"], (0, 0, 0))
    q1 = d.world_point(p["rocker"], (10, 0, 0))
    return math.atan2(q1[1] - q0[1], q1[0] - q0[0])


def rocker_wanted(d, p):
    """The rocker's angle in closed form, for the crank where it is now."""
    return four_bar_pose(*p["abcd"], p["angle"] + math.radians(d.joint_value("J1")))[3]


def loop_gaps(d):
    """Every loop joint's own gap as the solver has it now (mm, deg)."""
    return {j["name"]: (j.get("gap", 0), j.get("angle_gap", 0)) for j in d.joints if j["in_loop"]}


def assert_closed(d, p, tol=TOL):
    assert pin_gap(d, p) < tol
    gaps = loop_gaps(d)
    assert gaps
    for name, (g, a) in gaps.items():
        assert g < tol, (name, g)
        assert math.radians(a) < tol, (name, a)


def diff(a, b):
    return abs(math.remainder(a - b, 2 * math.pi))


# ---- the planar four-bar --------------------------------------------------------------------------------------------

def test_a_four_bar_holds_through_a_turn_live_and_committed():
    d = cc.Design("fb", show=False)
    p = four_bar(d)
    a = d.assembly()
    assert d.errors == {}
    assert (a["dof"], a["loops"]) == (1, 1)
    assert_closed(d, p)
    for commit in (False, True):
        for deg in range(0, 361, 30):
            r = d.drive("J1", deg + 17.19, commit=commit)
            assert r["ok"] and not r["limited"], r
            assert_closed(d, p)
            assert diff(rocker_angle(d, p), rocker_wanted(d, p)) < TOL
    # Rebuilt from what's committed (any op), it's where it was left: closed, nothing moved.
    before = d.world(p["rocker"])
    d.save_view("x")
    assert d.world(p["rocker"]) == pytest.approx(before, abs=1e-9)
    assert_closed(d, p)


def test_driving_the_rocker_drives_the_crank_back():
    d = cc.Design("fb", show=False)
    p = four_bar(d)
    start = rocker_angle(d, p)
    for k in range(1, 6):
        r = d.drive("J3", 4 * k, commit=False)
        assert r["ok"], r
        assert_closed(d, p)
        assert diff(rocker_angle(d, p), start + math.radians(4 * k)) < TOL
        assert diff(rocker_angle(d, p), rocker_wanted(d, p)) < TOL


def test_a_ball_closing_the_four_bar_holds():
    d = cc.Design("fb", show=False)
    p = four_bar(d, close="ball")
    assert d.errors == {}
    for deg in (40, 120, 250, 359):
        r = d.drive("J1", deg, commit=False)
        assert r["ok"], r
        assert_closed(d, p)
        assert diff(rocker_angle(d, p), rocker_wanted(d, p)) < TOL


def test_a_loop_through_a_nested_occurrence():
    d = cc.Design("fb", show=False)
    p = four_bar(d, sub={"x": 40, "y": -25, "z": 0, "rz": 33})
    assert d.errors == {}
    assert d.assembly()["loops"] == 1
    assert_closed(d, p)
    for deg in (60, 180, 300):
        r = d.drive("J1", deg, commit=deg == 180)
        assert r["ok"], r
        assert_closed(d, p)
        assert diff(rocker_angle(d, p), rocker_wanted(d, p)) < TOL


# ---- a spatial RSSR -------------------------------------------------------------------------------------------------

PHI0 = math.radians(30)     # the rocker's start: 30 deg from straight down, towards +Y


def rssr_tip(phi):
    return (30.0, 40 * math.sin(phi), 100 - 40 * math.cos(phi))


def rssr(d):
    """A crank about Z at the origin (radius 30), a rocker about X at (30, 0, 100) (radius 40, its tip PHI0 from straight
    down), a coupler with a ball at each end from the crank's tip (along +X to start) to the rocker's."""
    frame = d.component("Frame")
    bar(d, "frame", length=30)
    d.activate()
    d.ground(frame)
    B = rssr_tip(PHI0)
    L = math.dist((30, 0, 0), B)
    u = (0.0, B[1] / L, B[2] / L)                          # the coupler's +X
    v = (0.0, math.sin(PHI0), -math.cos(PHI0))             # the rocker's +X
    crank = link(d, "Crank", 30, {"x": 0})
    coupler = link(d, "Coupler", L, [0, 1, 0, 30, u[1], 0, u[2], 0, u[2], 0, -u[1], 0])
    rocker = link(d, "Rocker", 40, [0, 1, 0, 30, v[1], 0, v[2], 0, v[2], 0, -v[1], 100])
    d.as_built_joint("R1", "revolute", frame, crank, origin=d.origin(point=(0, 0, 0)))
    d.as_built_joint("S1", "ball", crank, coupler, origin=d.origin(point=(30, 0, 0)))
    d.as_built_joint("R2", "revolute", frame, rocker, origin=d.origin(point=(30, 0, 100), z=(1, 0, 0), x=(0, 1, 0)))
    d.as_built_joint("S2", "ball", coupler, rocker, origin=d.origin(point=B))
    return crank, coupler, rocker, L


def rssr_rocker(theta, L, phi):
    """The rocker's tip angle (from straight down, towards +Y) for a crank angle: Newton from `phi`, on its branch."""
    A = (30 * math.cos(theta), 30 * math.sin(theta), 0)

    def f(p):
        return math.dist(rssr_tip(p), A) ** 2 - L * L
    for _ in range(100):
        h = 1e-7
        step = f(phi) / ((f(phi + h) - f(phi - h)) / (2 * h))
        phi -= step
        if abs(step) < 1e-15:
            break
    return phi


def test_a_spatial_rssr_holds():
    d = cc.Design("rssr", show=False)
    crank, coupler, rocker, L = rssr(d)
    a = d.assembly()
    assert d.errors == {}
    assert a["loops"] == 1
    assert a["dof"] == 2    # the crank, and the coupler spinning on its own axis
    phi = PHI0
    for deg in (5, 15, 30, 45, 30, 0, -20, -40):
        r = d.drive("R1", deg, commit=False)
        assert r["ok"], r
        # Both balls hold: the crank's tip on the coupler's foot, the coupler's top on the rocker's tip.
        assert math.dist(d.world_point(crank, (30, 0, 0)), d.world_point(coupler, (0, 0, 0))) < TOL
        assert math.dist(d.world_point(coupler, (L, 0, 0)), d.world_point(rocker, (40, 0, 0))) < TOL
        for name, (g, ang) in loop_gaps(d).items():
            assert g < TOL and math.radians(ang) < TOL, name
        tip = d.world_point(rocker, (40, 0, 0))
        phi = rssr_rocker(math.radians(deg), L, phi)
        assert math.atan2(tip[1], 100 - tip[2]) == pytest.approx(phi, abs=TOL)


# ---- limits in a loop -----------------------------------------------------------------------------------------------

def test_a_limit_in_the_loop_stops_the_drive_and_says_which():
    d = cc.Design("fb", show=False)
    p = four_bar(d)
    d.edit("J3", limits={"rotation": ("-6 deg", "6 deg")})   # (a tuple, through d.edit: it had been dropped)
    j3 = [j for j in d.joints if j["name"] == "J3"][0]
    assert j3["limits"]["rotation"] == {"min": pytest.approx(-6), "max": pytest.approx(6)}
    r = d.drive("J1", 200, commit=False)
    assert r["ok"] and r["limited"], r
    assert "J3" in r["message"] and "limit" in r["message"], r
    assert abs(d.joint_value("J3")) == pytest.approx(6, abs=1e-6)
    assert "rotation" in [j for j in d.joints if j["name"] == "J3"][0]["at_limit"]
    assert 0 < d.joint_value("J1") < 200
    assert_closed(d, p)
    # Back the other way: free of it.
    r = d.drive("J1", 0, commit=False)
    assert r["ok"] and not r["limited"], r
    assert d.joint_value("J3") == pytest.approx(0, abs=1e-6)
    assert_closed(d, p)


def test_a_zero_range_limit_holds_a_hinge_in_a_two_value_loop():
    # A five-bar: the coupler hinged in the middle. Free, the hinge folds as the crank turns; limited to 0..0, it doesn't.
    d = cc.Design("five", show=False)
    p = four_bar(d, split=True)
    assert d.errors == {}
    assert d.assembly()["dof"] == 2
    r = d.drive("J1", 60, commit=False)
    assert r["ok"], r
    assert abs(d.joint_value("H")) > 1        # (it does fold, unheld)
    assert_closed(d, p)
    d.revert_position()
    d.edit("H", limits={"rotation": (0, 0)})
    assert d.assembly()["dof"] == 2           # (a limit isn't a constraint: the count stays)
    for deg in (40, 80, 120, 200, 300, 0):
        r = d.drive("J1", deg, commit=False)
        assert r["ok"], r
        assert abs(d.joint_value("H")) < 1e-9
        assert_closed(d, p)
        assert diff(rocker_angle(d, p), rocker_wanted(d, p)) < TOL


def test_limits_written_as_a_list_are_limits():
    d = cc.Design("five", show=False)
    p = four_bar(d, split=True)
    d._op("feature.edit", feature=d._ref("H"), data={"limits": {"rotation": ["0 deg", "0 deg", "0 deg"]}})
    assert [j for j in d.joints if j["name"] == "H"][0]["limits"]["rotation"] == {"min": 0, "max": 0, "rest": 0}
    d.drive("J1", 90, commit=False)
    assert abs(d.joint_value("H")) < 1e-9
    assert_closed(d, p)
    with pytest.raises(cc.OpError, match="limits"):
        d._op("feature.edit", feature=d._ref("H"), data={"limits": {"rotation": "nope"}})


def test_a_narrow_limit_holds_a_drag_in_the_loop():
    d = cc.Design("fb", show=False)
    p = four_bar(d)
    d.edit("J3", limits={"rotation": ("-3 deg", "3 deg")})
    tip = d.world_point(p["rocker"], (100, 0, 0))
    limited = False
    for k in range(1, 30):
        r = d.drag(p["rocker"], (tip[0] - 2 * k, tip[1] + 2 * k, tip[2]), grab=tip if k == 1 else None)
        assert_closed(d, p)
        assert -3 - 1e-6 <= d.joint_value("J3") <= 3 + 1e-6
        limited = limited or r["limited"]
        if r["limited"]:
            assert "J3" in r.get("message", ""), r
    assert limited


# ---- what can't be reached ------------------------------------------------------------------------------------------

def test_out_of_reach_is_not_ok_and_names_the_loop():
    # A double rocker: its input can't go all the way round.
    d = cc.Design("dr", show=False)
    p = four_bar(d, a=100, b=60, c=100, ground=130, angle=0.5)
    r = d.drive("J1", 180, commit=False)
    assert not r["ok"], r
    msg = r["message"]
    assert "loop" in msg and "J4" in msg and "J1" in msg and "mm" in msg, msg
    reached = d.joint_value("J1")
    assert 0 < reached < 180
    assert_closed(d, p)
    # It went as far as the mechanism goes: a hair further can't close.
    r2 = d.drive("J1", reached + 0.01, commit=False)
    assert not r2["ok"]
    assert d.joint_value("J1") == pytest.approx(reached, abs=1e-6)
    assert_closed(d, p)


def test_a_motion_through_a_loop_holds_and_says_when_it_sticks():
    d = cc.Design("fb", show=False)
    p = four_bar(d)
    m = d.motion("J1", from_=0, to=360, duration=1, fps=30, sample=[p["rocker"]])
    assert m["stuck"] == 0 and "message" not in m
    assert_closed(d, p)
    d2 = cc.Design("dr", show=False)
    p2 = four_bar(d2, a=100, b=60, c=100, ground=130, angle=0.5)
    m2 = d2.motion("J1", from_=0, to=180, duration=1, fps=30)
    assert m2["stuck"] > 0
    assert "J4" in m2["message"]
    assert_closed(d2, p2)


def test_drag_keeps_the_loop_closed_live_and_committed():
    d = cc.Design("fb", show=False)
    p = four_bar(d)
    tip = d.world_point(p["rocker"], (100, 0, 0))
    for k in range(1, 25):
        r = d.drag(p["rocker"], (tip[0] - 1.5 * k, tip[1] - 1.0 * k, tip[2]), grab=tip if k == 1 else None)
        assert r["ok"], r
        assert_closed(d, p)
    d.end_drag(commit=True)
    assert_closed(d, p)
    assert math.dist(d.world_point(p["rocker"], (100, 0, 0)), tip) > 10


# ---- with motion links, rigid groups, contact ------------------------------------------------------------------------

def test_a_motion_link_into_the_loop_and_a_rigid_group_in_it():
    d = cc.Design("fb", show=False)
    p = four_bar(d, split=True)
    d.rigid_group("RG", [p["coupler"], p["coupler2"]])   # (the five-bar's hinge held: a four-bar again)
    gear = link(d, "Gear", 20, {"y": 200})
    d.as_built_joint("G", "revolute", p["frame"], gear, origin=d.origin(point=(0, 200, 0)))
    d.motion_link("ML", "G", "J1", ratio=-0.5)
    assert d.errors == {}
    assert d.assembly()["dof"] == 1
    for deg in (-60, -200, -400):
        r = d.drive("G", deg, commit=False)
        assert r["ok"], r
        assert d.joint_value("J1") == pytest.approx(-0.5 * deg, abs=1e-6)
        assert abs(d.joint_value("H")) < 1e-9
        assert_closed(d, p)
        assert diff(rocker_angle(d, p), rocker_wanted(d, p)) < TOL


def test_contact_sets_leave_loops_closed():
    d = cc.Design("fb", show=False)
    p = four_bar(d)
    d.contact_sets(True)
    for deg in (40, 90, 160):
        r = d.drive("J1", deg, commit=False)
        assert r["ok"], r
        assert_closed(d, p)




def test_an_as_built_joint_at_a_world_point_between_placed_parts_is_where_it_was_given():
    # (Finding 23: the horn and the rod had transforms of their own; the rod-horn joint's world point was read in the
    # horn's own coordinates: a pivot 200 mm off, the rod's end 11 mm off the horn's pin, and the drive said ok.)
    d = cc.Design("fb", show=False)
    p = four_bar(d, angle=0.7)
    a = p["abcd"][0]
    for deg in (10, 50, 140, 260):
        assert d.drive("J1", deg, commit=False)["ok"]
        # The crank's tip stays on the coupler's start: J2 is where its world point was.
        assert math.dist(d.world_point(p["crank"], (a, 0, 0)), d.world_point(p["coupler"], (0, 0, 0))) < TOL
        assert_closed(d, p)


def test_an_as_built_joint_on_a_face_of_the_other_part():
    # The place picked on b (the arm's end face), the joint riding with a: where that face is.
    d = cc.Design("face", show=False)
    frame = d.component("Frame")
    bar(d, "frame", length=50)
    d.activate()
    d.ground(frame)
    arm = link(d, "Arm", 60, {"x": 20, "y": 30, "rz": 25})
    body = [b for b in d.bodies if b["createdBy"] == "arm"][0]["id"]
    u = (math.cos(math.radians(25)), math.sin(math.radians(25)))
    end = max(d.faces(body, occurrence=arm), key=lambda f: f.c[0] * u[0] + f.c[1] * u[1])
    at = d.world_point(arm, (60, 0, 2.5))
    d.as_built_joint("J", "revolute", frame, arm, origin=d.origin(end), on="a")
    assert d.errors == {}
    r = d.drive("J", 90, commit=False)
    assert r["ok"]
    # It turns about the end face's axis (the arm's length) through the face's centre: that stays put.
    assert d.world_point(arm, (60, 0, 2.5)) == pytest.approx(at, abs=1e-6)


def test_an_older_as_built_joint_keeps_its_meaning(tmp_path):
    # Saved before "origin_on": a numeric origin is read in the `on` side's own coordinates, as it always was.
    d = cc.Design("old", show=False)
    frame = d.component("Frame")
    bar(d, "frame", length=50)
    d.activate()
    d.ground(frame)
    arm = link(d, "Arm", 60, {"x": 20, "y": 30, "rz": 25})
    other = link(d, "Other", 30, {"x": 100})
    d.as_built_joint("J", "revolute", arm, other, origin=d.origin(point=(60, 0, 0)), on="a")
    assert "origin_on" in [f for f in d._definition()["features"] if f["name"] == "J"][0]["data"]
    path = str(tmp_path / "old.ccd")
    d.save(path)
    with zipfile.ZipFile(path) as z:
        files = {n: z.read(n) for n in z.namelist()}
    design = json.loads(files["design.json"])
    for f in design["features"]:
        if f["name"] == "J":
            f["data"].pop("origin_on")
    files["design.json"] = json.dumps(design).encode()
    for n in ("state.json", "state.bin", "built.json"):
        files.pop(n, None)
    with zipfile.ZipFile(path, "w") as z:
        for n, b in files.items():
            z.writestr(n, b)
    e = cc.open(path)
    start = e.world_point(other, (0, 0, 0))
    e.drive("J", 90, commit=False)
    # Its pivot: the arm's own (60, 0, 0), the arm's tip; the other part's origin keeps its distance from that.
    pivot = e.world_point(arm, (60, 0, 0))
    assert math.dist(pivot, e.world_point(other, (0, 0, 0))) == pytest.approx(math.dist(pivot, start), abs=1e-6)
    assert math.dist(e.world_point(other, (0, 0, 0)), start) > 1


# ---- redundant constraints: a planar linkage whose axes aren't quite parallel --------------------------------------

@pytest.mark.parametrize("tilt", [1e-8, 1e-7, 1e-6, 5e-6])
def test_a_four_bar_a_hair_off_parallel_still_moves(tilt):
    # Strictly a spatial 4R, which can't move; as modelled (a STEP's rounding, a pin's axis picked off a face) it's a planar
    # four-bar. Its redundant constraints (rotations out of the plane, slides along the axes) no value can make up are held
    # to a rigid tie's tolerance; what the values do reach closes as ever. (It had been "can't close", 1e-7 mm out, dof 0.)
    d = cc.Design("fb", show=False)
    p = four_bar(d)
    d.edit("J3", origin=d.origin(point=(130, 0, 0), z=(math.sin(tilt), 0, math.cos(tilt)), x=(math.cos(tilt), 0, -math.sin(tilt))))
    a = d.assembly()
    assert d.errors == {}
    assert (a["dof"], a["loops"]) == (1, 1)
    for deg in (5, 20, 60, 140, 250, 0):
        r = d.drive("J1", deg, commit=False)
        assert r["ok"] and not r["limited"], (deg, r)
        assert d.joint_value("J1") == pytest.approx(deg, abs=1e-9)
        assert pin_gap(d, p) < 1e-3
        for name, (g, ang) in loop_gaps(d).items():
            assert g < 1e-3 and math.radians(ang) < 1e-5, (name, g, ang)
        assert diff(rocker_angle(d, p), rocker_wanted(d, p)) < 1e-4
    # Dragged: it follows, not snapping back to the one place a spatial 4R closes.
    tip = d.world_point(p["crank"], (40, 0, 0))
    r = d.drag(p["crank"], (tip[0] - 10, tip[1] + 15, tip[2]), grab=tip)
    assert r["ok"], r
    assert abs(d.joint_value("J1")) > 5
    assert pin_gap(d, p) < 1e-3


def test_a_four_bar_well_off_parallel_is_said_to_be_stuck():
    # 0.6 deg out is a real spatial linkage, not a planar one with rounding: it can't move, and a drive says so.
    d = cc.Design("fb", show=False)
    p = four_bar(d)
    t = 0.01
    d.edit("J3", origin=d.origin(point=(130, 0, 0), z=(math.sin(t), 0, math.cos(t)), x=(math.cos(t), 0, -math.sin(t))))
    r = d.drive("J1", 20, commit=False)
    assert not r["ok"] and "can't close" in r["message"], r

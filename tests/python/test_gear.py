"""Involute gears (d.gear, d.gear_pair; core/doc/src/features/Gear.cpp), checked by what they build: the circles against the
formulas, the tooth's arc at the pitch circle and the flank against the true involute (read off the solid by point-in-solid
bisection), pairs that mesh without touching at their centre distance and run into each other closer, helical gears as the
spur profile screwed along the axis, internal gears, edits, and joints with a motion link."""

import math

import pytest

import cleancad as cc

DEG = math.pi / 180


def inv(a):
    return math.tan(a) - a


def boundary(d, body, rho, a_in, a_out, z, center=(0.0, 0.0)):
    """The polar angle (about center) where the circle of radius rho at height z leaves the solid, between a_in (inside) and
    a_out (outside)."""
    for _ in range(55):
        m = (a_in + a_out) / 2
        p = (center[0] + rho * math.cos(m), center[1] + rho * math.sin(m), z)
        if d.inside(body, p, tol=1e-9):
            a_in = m
        else:
            a_out = m
    return (a_in + a_out) / 2


def body_of(d, feature):
    f = d._feature(feature)
    return [b for b in d.bodies if b["createdBy"] in (f["id"], f["name"])][0]


def gear_row(d, name):
    return [g for g in d.gears if g["name"] == name][0]


def cylinder_radii(d, body):
    return sorted({round(f["r"], 9) for f in d.topology(body)["faces"] if f.get("type") == "cylinder"})


# ---- One gear's geometry

@pytest.mark.parametrize("z, m, x", [(20, 2.0, 0.0), (13, 1.0, 0.4), (57, 0.8, -0.2)])
def test_spur_circles_tooth_and_involute(z, m, x):
    d = cc.Design("g", show=False)
    alpha = 20 * DEG
    backlash = 0.06 * m
    s = d.gear("G", z, m, 6, profile_shift=x, backlash=backlash, bore=m * 3)
    assert s.status == "ok", s.messages
    g = gear_row(d, "G")
    r = z * m / 2
    rb = r * math.cos(alpha)
    assert g["pitch_diameter"] == pytest.approx(2 * r, abs=1e-12)
    assert g["base_diameter"] == pytest.approx(2 * rb, abs=1e-12)
    assert g["tip_diameter"] == pytest.approx(2 * r + 2 * m * (1 + x), abs=1e-12)
    assert g["root_diameter"] == pytest.approx(2 * r - 2 * m * (1.25 - x), abs=1e-12)
    thickness = math.pi * m / 2 + 2 * x * m * math.tan(alpha) - backlash / 2
    assert g["tooth_thickness"] == pytest.approx(thickness, abs=1e-12)
    b = body_of(d, "G")["id"]
    # The solid itself: its tip and root cylinders, its bore.
    radii = cylinder_radii(d, b)
    for want in (g["tip_diameter"] / 2, g["root_diameter"] / 2, m * 1.5):
        assert any(abs(rr - want) < 1e-7 for rr in radii), (want, radii)
    # Tooth 0 stands on +x: its arc at the pitch circle.
    half = boundary(d, b, r, 0, math.pi / z, 3)
    assert 2 * r * half == pytest.approx(thickness, abs=2e-7)
    # The flank, off the solid, against the true involute from just above the base circle to the tip.
    psi = thickness / (2 * r)
    worst = 0
    lo = max(rb * 1.002, g["root_diameter"] / 2 + 0.3 * m)
    for i in range(24):
        rho = lo + (g["tip_diameter"] / 2 - 1e-4 - lo) * i / 23
        a = boundary(d, b, rho, 0, math.pi / z, 3)
        want = psi + inv(alpha) - inv(math.acos(min(1.0, rb / rho))) if rho > rb * 1.0013 else None
        if want is not None:
            worst = max(worst, abs(a - want) * rho)
    assert worst < 1e-6
    # Every face named for what it is; the bore once.
    names = [f["names"][0] for f in d.topology(b)["faces"]]
    fid = d._feature("G")["id"]
    assert names.count(fid + ":gear/bore") == 1
    assert {fid + ":gear/start", fid + ":gear/end", fid + ":gear/t0.tip", fid + ":gear/t0.flank+", fid + ":gear/t0.flank-"} <= set(names)
    assert len(set(names)) == len(names)


def test_root_fillet_and_volume_from_the_profile():
    d = cc.Design("g", show=False)
    d.gear("G", 24, 1.5, 5)
    g = gear_row(d, "G")
    assert g["root_fillet"] == pytest.approx(0.38 * 1.5)
    # The volume is the face's area times the width: the face read off the solid at mid height through d.inside on a grid
    # would be coarse; instead width scaling: twice as wide, twice the volume, exactly.
    v1 = d.measure(body_of(d, "G")["id"])["volume"]
    d.edit("G", width=10)
    assert d.measure(body_of(d, "G")["id"])["volume"] == pytest.approx(2 * v1, rel=1e-9)
    # A fillet too big for the space is made as big as fits, and said.
    e = cc.Design("e", show=False)
    s = e.gear("G", 12, 1, 5, root_fillet=0.9)
    assert s.status == "warning" and "the most that fits" in " ".join(s.messages)


def test_parameters_regenerate_and_volume_is_stable():
    d = cc.Design("g", show=False)
    s = d.gear("G", 20, 2, 8, bore=6)
    params = s.params
    assert len(params) >= 4
    b = body_of(d, "G")["id"]
    v0 = d.measure(b)["volume"]
    teeth = d._feature("G")["data"]["teeth"]
    d.set(**{teeth: 26})
    assert gear_row(d, "G")["teeth"] == 26
    assert gear_row(d, "G")["pitch_diameter"] == pytest.approx(52)
    v1 = d.measure(body_of(d, "G")["id"])["volume"]
    assert v1 > v0
    d.edit("G", module=1.5)
    assert gear_row(d, "G")["pitch_diameter"] == pytest.approx(39)
    d.edit("G", module=2)
    d.set(**{teeth: 20})
    assert d.measure(body_of(d, "G")["id"])["volume"] == pytest.approx(v0, rel=1e-10)
    assert d.errors == {}


def test_refusals():
    d = cc.Design("g", show=False)
    d.strict = True
    with pytest.raises(cc.FeatureFailed, match="pointed"):
        d.gear("G", 20, 2, 5, profile_shift=1.4)
    d.strict = None
    assert d.timeline() == []
    for kw, text in [(dict(teeth=3), "4 or more"), (dict(backlash=5), "backlash"), (dict(kind="helical"), "helix_angle"),
                     (dict(bore=50), "bore"), (dict(kind="cog"), "kind")]:
        args = dict(teeth=20, module=2, width=5)
        args.update(kw)
        s = d.gear(None, **args)
        assert s.status == "error" and text in " ".join(s.messages), (kw, s.messages)


# ---- Pairs

def test_pair_meshes_at_its_centre_distance_and_interferes_closer():
    d = cc.Design("g", show=False)
    p1, p2 = d.gear_pair("P", (18, 30), 1.5, 6, backlash=0.1, bore=4)
    assert d.errors == {}
    g2 = gear_row(d, "P2")
    assert g2["center_distance"] == pytest.approx((18 + 30) * 1.5 / 2, abs=1e-12)
    assert g2["ratio"] == pytest.approx(-18 / 30)
    assert d.interference() == []
    # The backlash (play at the pitch circle) lets the centres come b / (2 tan(alpha)) closer before the teeth touch: 80% of
    # that, still clear; 120%, they run into each other.
    limit = 0.1 / (2 * math.tan(20 * DEG))
    d.move_body("Closer", [body_of(d, "P2")["id"]], x=-0.8 * limit)
    assert d.interference() == []
    d.edit("Closer", x=-1.2 * limit)
    clash = d.interference()
    assert len(clash) == 1 and clash[0]["volume"] > 1e-6


def test_shifted_pair_takes_the_working_centre_distance():
    d = cc.Design("g", show=False)
    d.gear_pair("P", (14, 25), 2, 5, profile_shift=(0.4, 0.1), backlash=0.08)
    alpha = 20 * DEG
    iw = inv(alpha) + 2 * math.tan(alpha) * 0.5 / 39
    lo, hi = 0.1, 0.8   # inv^-1 by bisection
    for _ in range(100):
        mid = (lo + hi) / 2
        lo, hi = (mid, hi) if inv(mid) < iw else (lo, mid)
    a = 39 * math.cos(alpha) / math.cos(lo)
    assert gear_row(d, "P2")["center_distance"] == pytest.approx(a, abs=1e-9)
    assert d.interference() == []


def test_mating_gear_follows_the_first():
    d = cc.Design("g", show=False)
    d.gear_pair("P", (20, 40), 1, 4, backlash=0.05)
    assert gear_row(d, "P2")["center_distance"] == pytest.approx(30)
    d.edit("P1", teeth=24)
    assert gear_row(d, "P2")["center_distance"] == pytest.approx(32)
    d.edit("P1", module=1.25)
    assert gear_row(d, "P2")["pitch_diameter"] == pytest.approx(50)
    assert d.interference() == []


def test_mesh_angle_and_a_turned_first_gear():
    d = cc.Design("g", show=False)
    d.gear("A", 17, 2, 5, rotation="7 deg", backlash=0.1)
    d.gear("B", 23, None, 5, mesh_with="A", mesh_angle="40 deg", backlash=0.1)
    b = gear_row(d, "B")
    a = (17 + 23) * 2 / 2
    assert b["center"][0] == pytest.approx(a * math.cos(40 * DEG), abs=1e-9)
    assert b["center"][1] == pytest.approx(a * math.sin(40 * DEG), abs=1e-9)
    assert d.interference() == []


# ---- Helical and herringbone

def test_helical_is_the_transverse_profile_screwed():
    beta, mn, z, w = 20 * DEG, 2.0, 18, 12
    d = cc.Design("g", show=False)
    d.gear("H", z, mn, w, helix_angle="20 deg")
    g = gear_row(d, "H")
    mt = mn / math.cos(beta)
    at = math.atan(math.tan(20 * DEG) / math.cos(beta))
    assert g["pitch_diameter"] == pytest.approx(z * mt)
    assert g["pressure_angle_transverse"] == pytest.approx(at / DEG)
    assert g["lead"] == pytest.approx(math.pi * z * mt / math.tan(beta))
    assert g["tip_diameter"] == pytest.approx(z * mt + 2 * mn)
    assert g["root_diameter"] == pytest.approx(z * mt - 2.5 * mn)
    # Screwed, a rigid motion: the volume is the end face's area times the width.
    b = body_of(d, "H")["id"]
    start = d.faces(b).named("gear/start").first
    assert d.measure(b)["volume"] == pytest.approx(d.measure(start)["area"] * w, rel=1e-6)
    # The transverse tooth: pi m_t / 2 at the pitch circle.
    r = z * mt / 2
    t0 = boundary(d, b, r, 0, math.pi / z, 1e-3)
    tm = boundary(d, b, r, 0, -math.pi / z, 1e-3)
    assert r * (t0 - tm) == pytest.approx(math.pi * mt / 2, abs=1e-6)
    # Right-handed: the tooth turns anticlockwise as it rises, w tan(beta) / r.
    t1 = boundary(d, b, r, 0 + w * math.tan(beta) / r, math.pi / z + w * math.tan(beta) / r, w - 1e-3)
    assert t1 - t0 == pytest.approx((w - 2e-3) * math.tan(beta) / r, abs=2e-6)
    f = cc.Design("f", show=False)
    f.gear("L", z, mn, w, helix_angle="20 deg", left_handed=True)
    bl = body_of(f, "L")["id"]
    u1 = boundary(f, bl, r, -w * math.tan(beta) / r, math.pi / z - w * math.tan(beta) / r, w - 1e-3)
    u0 = boundary(f, bl, r, 0, math.pi / z, 1e-3)
    assert u1 - u0 == pytest.approx(-(w - 2e-3) * math.tan(beta) / r, abs=2e-6)


def test_helical_pair_opposite_hands():
    d = cc.Design("g", show=False)
    p1, p2 = d.gear_pair("H", (15, 26), 1.25, 8, helix_angle="25 deg", backlash=0.1)
    assert d.errors == {}
    assert gear_row(d, "H1")["left_handed"] is False and gear_row(d, "H2")["left_handed"] is True
    assert d.interference() == []
    # The same hand is said, and the teeth cross.
    s = d.gear("Same", 26, None, 8, mesh_with="H1", mesh_angle="180 deg", left_handed=False, backlash=0.1)
    assert s.status == "warning" and "opposite hands" in " ".join(s.messages)


def test_herringbone():
    d = cc.Design("g", show=False)
    s = d.gear("HB", 16, 2, 14, helix_angle="30 deg", herringbone=True, bore=5)
    assert s.status == "ok", s.messages
    b = body_of(d, "HB")
    assert b["bbox"][0][2] == pytest.approx(0, abs=1e-7) and b["bbox"][1][2] == pytest.approx(14, abs=1e-7)
    e = cc.Design("e", show=False)
    e.gear("H", 16, 2, 14, helix_angle="30 deg", bore=5)
    assert d.measure(b["id"])["volume"] == pytest.approx(e.measure(body_of(e, "H")["id"])["volume"], rel=2e-6)
    # The two ends have the profile the same way round; the middle turned by half the twist.
    r = gear_row(d, "HB")["pitch_diameter"] / 2
    a0 = boundary(d, b["id"], r, 0, math.pi / 16, 1e-3)
    a1 = boundary(d, b["id"], r, 0, math.pi / 16, 14 - 1e-3)
    assert a1 == pytest.approx(a0, abs=1e-5)
    names = [f["names"][0] for f in d.topology(b["id"])["faces"]]
    assert any(n.endswith("flank+a") for n in names) and any(n.endswith("flank+b") for n in names)


# ---- Internal

def test_internal_gear_and_its_pinion():
    d = cc.Design("g", show=False)
    p, ring = d.gear_pair("I", (16, 44), 1.5, 6, kind="internal", backlash=0.1, rim=80)
    assert d.errors == {}, d.errors
    g = gear_row(d, "I2")
    m, z = 1.5, 44
    r = z * m / 2
    assert g["tip_diameter"] == pytest.approx(2 * r - 2 * m)
    assert g["root_diameter"] == pytest.approx(2 * r + 2.5 * m)
    assert g["center_distance"] == pytest.approx((44 - 16) * m / 2)
    assert g["ratio"] == pytest.approx(16 / 44)
    b = body_of(d, "I2")
    assert b["bbox"][1][0] - b["bbox"][0][0] == pytest.approx(80, abs=1e-6)
    # The ring's tooth 0: its arc at the pitch circle (as an external gear's, the backlash taken off).
    cx, cy = g["center"][:2]
    rot = g["rotation"] * DEG   # (tooth 0 turned to mesh)
    half = boundary(d, b["id"], r, rot, rot + math.pi / z, 3, center=(cx, cy)) - rot
    assert 2 * r * half == pytest.approx(math.pi * m / 2 - 0.05, abs=2e-7)
    assert d.interference() == []
    # The ring moved towards the pinion's teeth (they mesh on the pinion's -x side): clear within the backlash, not past it.
    limit = 0.1 / (2 * math.tan(20 * DEG))
    d.move_body("Closer", [b["id"]], x=0.8 * limit)
    assert d.interference() == []
    d.edit("Closer", x=1.2 * limit)
    assert len(d.interference()) == 1


def test_internal_helical_takes_the_pinions_hand():
    d = cc.Design("g", show=False)
    d.gear_pair("I", (14, 40), 1, 5, kind="internal", helix_angle="15 deg", backlash=0.1)
    assert d.errors == {}, d.errors
    assert gear_row(d, "I1")["left_handed"] == gear_row(d, "I2")["left_handed"]
    assert d.interference() == []


# ---- Joints

def test_gears_turn_together_on_joints_with_a_motion_link():
    d = cc.Design("g", show=False)
    z1, z2 = 15, 33
    d.gear_pair("G", (z1, z2), 2, 6, backlash=0.15, bore=6, op="component")
    occ = {n: [o["path"] for o in d.occurrences if o["component"] == body_of(d, n)["owner"]][0] for n in ("G1", "G2")}
    q1, q2 = occ["G1"], occ["G2"]
    c2 = gear_row(d, "G2")["center"]
    bore1 = d.faces(body_of(d, "G1")["id"], occurrence=q1).named("gear/bore").first
    d.joint("J1", "revolute", a=d.origin(point=(0, 0, 0)), b=bore1)
    d.joint("J2", "revolute", a=d.origin(point=(c2[0], c2[1], 0)), b=(q2, d.origin(point=(c2[0], c2[1], 0))))
    d.motion_link("ML", "J1", "J2", ratio=-z1 / z2)
    assert d.errors == {}, d.errors
    for angle in (7, 13.5, 24, 100):
        d.drive("J1", angle)
        assert d.joint_value("J2") == pytest.approx(-angle * z1 / z2, abs=1e-6)
        assert d.interference() == [], angle
    # The wrong way round, they clash.
    d.edit("ML", ratio=z1 / z2)
    d.drive("J1", 13.5)
    assert d.interference() != []
    d.edit("ML", ratio=-z1 / z2)
    # The joint on the bore stays on it when the teeth change.
    d.edit("G1", teeth=17)
    assert d.errors == {}, d.errors
    assert [r for r in d.refs("J1") if r.get("how") not in (None, "name")] == []


# ---- Tip shortening and the generated (trochoid) root

def test_shifted_pair_keeps_its_tip_clearance():
    d = cc.Design("g", show=False)
    m, z1, z2, x1, x2 = 2.0, 12, 20, 0.5, 0.4
    d.gear_pair("P", (z1, z2), m, 6, profile_shift=(x1, x2), backlash=0.1)
    assert d.errors == {}, d.errors
    g1, g2 = gear_row(d, "P1"), gear_row(d, "P2")
    a = g2["center_distance"]
    k = (x1 + x2) - (a - (z1 + z2) * m / 2) / m
    assert k > 0.05
    for g, z, x in ((g1, z1, x1), (g2, z2, x2)):
        assert g["tip_reduction"] == pytest.approx(k, abs=1e-12)
        assert g["tip_diameter"] == pytest.approx(z * m + 2 * m * (1 + x - k), abs=1e-9)
    # The tips clear the other's root by 0.25 m, as an unshifted pair's do.
    assert a - g1["tip_diameter"] / 2 - g2["root_diameter"] / 2 == pytest.approx(0.25 * m, abs=1e-9)
    assert a - g2["tip_diameter"] / 2 - g1["root_diameter"] / 2 == pytest.approx(0.25 * m, abs=1e-9)
    assert d.interference() == []
    # Without it, the tips come nearer.
    e = cc.Design("e", show=False)
    e.gear_pair("P", (z1, z2), m, 6, profile_shift=(x1, x2), backlash=0.1, tip_shortening=False)
    h1 = gear_row(e, "P1")
    assert a - h1["tip_diameter"] / 2 - gear_row(e, "P2")["root_diameter"] / 2 == pytest.approx((0.25 - k) * m, abs=1e-9)


def rack_fillet_point(phi, z, m, alpha=20 * DEG, rho=None, x=0.0, backlash=0.0):
    """A point of a hobbed gear's root fillet (the envelope of the rack's tip round), in the frame where tooth 0 stands on +x:
    the rack rolling on the pitch circle, its tip round's centre at (uc, wc) from the rolling line."""
    r = z * m / 2
    rho = 0.38 * m if rho is None else rho
    s = math.pi * m / 2 + 2 * x * m * math.tan(alpha) - backlash / 2
    e2 = (math.pi * m - s) / 2
    w_tip = -m * (1.25 - x)
    wc = w_tip + rho
    uc = e2 + wc * math.tan(alpha) - rho / math.cos(alpha)
    X, Y = uc - r * phi, r + wc
    n = math.hypot(uc - r * phi, wc)
    ex, ey = X + rho * (uc - r * phi) / n, Y + rho * wc / n
    c, s_ = math.cos(-phi), math.sin(-phi)
    gx, gy = c * ex - s_ * ey, s_ * ex + c * ey
    delta = math.pi / z - math.pi / 2
    return math.hypot(gx, gy), math.atan2(gy, gx) + delta, (uc, wc, rho)


def test_trochoid_root_is_what_the_rack_cuts():
    z, m = 30, 2.0
    d = cc.Design("g", show=False)
    s = d.gear("G", z, m, 4, root="trochoid")
    assert s.status == "ok", s.messages
    g = gear_row(d, "G")
    root = g["root"]
    assert root["undercut"] is False
    r, alpha = z * m / 2, 20 * DEG
    rb = r * math.cos(alpha)
    _, _, (uc, wc, rho) = rack_fillet_point(0, z, m)
    wT = wc - rho * math.sin(alpha)
    rs = math.hypot(rb, r * math.sin(alpha) + wT / math.sin(alpha))   # where the rack's flank starts the involute
    assert root["join_radius"] == pytest.approx(rs, abs=1e-6)
    assert root["fit"] < 2e-5
    b = body_of(d, "G")["id"]
    # The solid's root fillet, read by bisection, against the rack tip round's envelope.
    phi_root = uc / r
    phi_T = (uc + wc / math.tan(alpha)) / r
    worst = 0
    for i in range(1, 12):
        phi = phi_T + (phi_root - phi_T) * i / 12
        rr, theta, _ = rack_fillet_point(phi, z, m)
        got = boundary(d, b, rr, 0, math.pi / z, 2)
        worst = max(worst, abs(got - theta) * rr)
    assert worst < 5e-5
    assert any(abs(rr - g["root_diameter"] / 2) < 1e-7 for rr in cylinder_radii(d, b))


def test_undercut_comes_out_under_17_teeth():
    m, alpha = 1.0, 20 * DEG
    d = cc.Design("g", show=False)
    d.gear("U", 10, m, 3, root="trochoid")
    d.gear("N", 18, m, 3, root="trochoid", center=(40, 0))   # (17 is the limit: a rack of addendum 1 m at 20 deg)
    assert d.errors == {}, d.errors
    assert gear_row(d, "U")["root"]["undercut"] is True
    assert gear_row(d, "N")["root"]["undercut"] is False
    # Undercut: just above the base circle the flank is cut in, under the involute; higher up it's the involute.
    z, r = 10, 5.0
    rb = r * math.cos(alpha)
    b = body_of(d, "U")["id"]
    psi = math.pi / (2 * z) + inv(alpha)
    join = gear_row(d, "U")["root"]["join_radius"]
    assert join > rb + 0.02   # (the trochoids reach 0.027 mm up the flank at 10 teeth)
    lo = rb * 1.0005
    under = psi - inv(math.acos(rb / lo)) - boundary(d, b, lo, 0, math.pi / z, 1.5)
    assert under * lo > 0.004   # (0.0068 mm cut in at the base circle)
    hi = (join + gear_row(d, "U")["tip_diameter"] / 2) / 2
    assert boundary(d, b, hi, 0, math.pi / z, 1.5) == pytest.approx(psi - inv(math.acos(rb / hi)), abs=1e-6 / hi)


def test_generated_roots_mesh_turning():
    d = cc.Design("g", show=False)
    d.gear("A", 10, 1.5, 4, root="trochoid", backlash=0.1)
    d.gear("B", 30, None, 4, root="trochoid", backlash=0.1, mesh_with="A")
    assert d.errors == {}, d.errors
    pitch = 360 / 10
    for f in (0.0, 0.17, 0.41, 0.73):
        d.edit("A", rotation="%r deg" % (f * pitch))
        assert d.interference() == [], f

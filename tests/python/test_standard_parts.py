"""The standard parts library: every family's catalogue numbers, and the holes the parts cut (findings 16 and 35)."""
import math

import cleancad as cc
import pytest

PI = math.pi


def cyl(d, h):
    return PI / 4 * d * d * h


def frustum(R, r, h):
    return PI * h / 3 * (R * R + R * r + r * r)


def part(family, size, **kw):
    d = cc.Design("p", show=False)
    d.standard_part("P", family, size, op="new", **kw)
    assert not d.errors, d.errors
    assert len(d.bodies) == 1 and d.bodies[0]["solids"] == 1, d.bodies
    return d, d.bodies[0]


def box(lo, hi, b):
    assert b["bbox"][0] == pytest.approx(lo, abs=2e-3) and b["bbox"][1] == pytest.approx(hi, abs=2e-3), b["bbox"]
    return True


# ---- The catalogue

def test_catalogue_has_the_small_sizes_and_the_new_families():
    sizes = cc.Design.standard_part_sizes()
    for fam in ("socket_head_screw", "hex_bolt", "hex_nut", "washer", "flat_head_screw"):
        for s in ("M1.6", "M2", "M2.5", "M3"):
            assert s in sizes[fam], (fam, s)
    assert {"M2", "M2.5", "M3"} <= set(sizes["button_head_screw"])
    for fam in ("shoulder_screw", "heat_set_insert", "clinch_nut", "flush_clinch_nut", "standoff", "male_female_standoff",
                "flanged_bearing"):
        assert sizes[fam], fam
    for b in ("MR62", "MR63", "MR84", "684", "625", "MR74", "693"):
        assert b in sizes["ball_bearing"], b
    for b in ("MF52", "MF63", "MF84", "F684"):
        assert b in sizes["flanged_bearing"], b
    cat = cc.Design.standard_part_catalog()
    assert all(v["source"] and v["cut"] for v in cat.values())
    assert cat["clinch_nut"]["sheet"] and cat["ball_bearing"]["shielded"]


# ---- Each family against its catalogue

def test_socket_head_m2():   # ISO 4762 M2: dk 3.8, k 2
    d, b = part("socket_head_screw", "M2", length=8)
    assert box([-1.9, -1.9, -8], [1.9, 1.9, 2], b)


def test_socket_head_m1_6():   # dk 3.0, k 1.6
    d, b = part("socket_head_screw", "M1.6", length=5)
    assert box([-1.5, -1.5, -5], [1.5, 1.5, 1.6], b)


def test_button_head_m3():   # ISO 7380-1 M3: dk 5.7, k 1.65
    d, b = part("button_head_screw", "M3", length=10)
    # (The socket opens the dome's top: the highest point is its rim, under k.)
    lo, hi = b["bbox"]
    assert lo == pytest.approx([-2.85, -2.85, -10], abs=2e-3) and hi[:2] == pytest.approx([2.85, 2.85], abs=2e-3)
    assert 1.4 < hi[2] < 1.65 + 1e-3


def test_flat_head_m3_is_flush_and_90_degrees():   # ISO 10642 M3: dk 6.72, k 1.86; length overall
    d, b = part("flat_head_screw", "M3", length=10)
    assert box([-3.36, -3.36, -10], [3.36, 3.36, 0], b)
    # The head's cone: radius 3.36 at the top, 1.5 at 1.86 down (45 deg each side: 90 included).
    assert d.inside(b["id"], (3.36 - 0.5 - 0.05, 0, -0.5))
    assert not d.inside(b["id"], (3.36 - 0.5 + 0.05, 0, -0.5))


def test_flat_head_shorter_than_its_head_is_refused():
    d = cc.Design("p", show=False)
    d.standard_part("P", "flat_head_screw", "M6", length=2, op="new")
    assert "P" in d.errors


def test_hex_bolt_nut_washer_m2():
    d, b = part("hex_bolt", "M2", length=6)   # ISO 4017 M2: s 4, k 1.4
    assert b["bbox"][1][2] == pytest.approx(1.4, abs=1e-3)
    assert b["bbox"][1][1] == pytest.approx(2.0, abs=1e-3)
    d, b = part("hex_nut", "M2", )   # ISO 4032 M2: s 4, m 1.6
    assert b["bbox"][1][2] == pytest.approx(1.6, abs=1e-3)
    d, b = part("washer", "M2.5")   # ISO 7089 M2.5: 2.7 / 6 / 0.5
    assert b["volume"] == pytest.approx(PI / 4 * (6 ** 2 - 2.7 ** 2) * 0.5, rel=1e-4)


def test_shoulder_screw_iso_7379():   # 6.5: M5, b 9.75, dk 10, k 4.5
    d, b = part("shoulder_screw", "6.5", length=12)
    assert box([-5, -5, -12 - 9.75], [5, 5, 4.5], b)
    # The shoulder Ø6.5 from 0 to -12, the thread Ø5 below.
    assert d.inside(b["id"], (3.2, 0, -6)) and not d.inside(b["id"], (3.3, 0, -6))
    assert d.inside(b["id"], (2.45, 0, -15)) and not d.inside(b["id"], (2.55, 0, -15))


def test_heat_set_insert_m3():   # CNC Kitchen M3 standard: 5.7 long, Ø4.6
    d, b = part("heat_set_insert", "M3")
    assert box([-2.3, -2.3, -5.7], [2.3, 2.3, 0], b)


def test_clinch_nut_picks_its_shank_by_the_sheet():   # PEM S/CLS M3: E 6.35, T 1.5; A 0.77 / 0.97 / 1.38
    d, b = part("clinch_nut", "M3")
    assert box([-3.175, -3.175, -0.97], [3.175, 3.175, 1.5], b)
    d, b = part("clinch_nut", "M3", sheet=1.6)
    assert b["bbox"][0][2] == pytest.approx(-1.38, abs=1e-3)
    d, b = part("clinch_nut", "M3", sheet=0.8)
    assert b["bbox"][0][2] == pytest.approx(-0.77, abs=1e-3)
    d, b = part("clinch_nut", "M4")
    assert b["bbox"][1][2] == pytest.approx(2.0, abs=1e-3) and b["bbox"][1][0] == pytest.approx(7.87 / 2, abs=1e-3)
    d = cc.Design("p", show=False)
    d.standard_part("P", "clinch_nut", "M3", sheet=0.5, op="new")
    assert "thinner" in " ".join(d.errors["P"])


def test_flush_clinch_nut_m3():   # PEM F-M3-1: C 4.35, A 1.53
    d, b = part("flush_clinch_nut", "M3")
    assert box([-2.175, -2.175, -1.53], [2.175, 2.175, 0], b)


def test_standoffs_m3():   # hex 5.5 across flats; M-F: a 6 mm stud
    d, b = part("standoff", "M3", length=10)
    assert b["bbox"][1][1] == pytest.approx(2.75, abs=1e-3) and b["bbox"][1][2] == pytest.approx(10, abs=1e-3)
    assert b["volume"] == pytest.approx(math.sqrt(3) / 2 * 5.5 ** 2 * 10 - cyl(2.5, 10), rel=1e-4)
    d, b = part("male_female_standoff", "M3", length=10)
    assert b["bbox"][0][2] == pytest.approx(-6, abs=1e-3)


@pytest.mark.parametrize("size,D,B", [("684ZZ", 9, 4), ("684", 9, 2.5), ("MR84ZZ", 8, 3), ("MR62", 6, 2.5), ("MR63ZZ", 6, 2.5),
                                      ("625", 16, 5), ("693-2RS", 8, 4)])
def test_ball_bearings(size, D, B):
    d, b = part("ball_bearing", size)
    assert box([-D / 2, -D / 2, 0], [D / 2, D / 2, B], b)


@pytest.mark.parametrize("size,D,B,F,fw", [("MF63ZZ", 6, 2.5, 7.2, 0.6), ("MF52ZZ", 5, 2.5, 6.1, 0.6), ("F684ZZ", 9, 4, 10.3, 1.0)])
def test_flanged_bearings(size, D, B, F, fw):
    d, b = part("flanged_bearing", size)
    assert box([-F / 2, -F / 2, -(B - fw)], [F / 2, F / 2, fw], b)


def test_unknown_size_lists_the_sizes():
    d = cc.Design("p", show=False)
    d.standard_part("P", "ball_bearing", "999", op="new")
    msg = " ".join(d.errors["P"])
    assert "MR84" in msg and "684" in msg


def test_at_center_and_rotation():
    d = cc.Design("p", show=False)
    d.standard_part("P", "hex_nut", "M6", op="new", at=(10, 5, 3))
    assert d.bodies[0]["bbox"][0][2] == pytest.approx(0, abs=1e-6)   # taken square onto XY
    c = [(a + b) / 2 for a, b in zip(*d.bodies[0]["bbox"])]
    assert c[:2] == pytest.approx([10, 5], abs=1e-6)
    d.edit("P", at=None, center=(-4, 2), rotation="30 deg")
    c = [(a + b) / 2 for a, b in zip(*d.bodies[0]["bbox"])]
    assert c[:2] == pytest.approx([-4, 2], abs=1e-6)


# ---- Cuts

def plate(t=10, name="Plate"):
    d = cc.Design("cut", show=False)
    d.box(name, 40, 40, t)
    d._plate = d.bodies[0]["id"]
    return d


def removed(d, before=None):
    v = d.measure(d._plate)["volume"]
    return before - v


def test_screw_cuts_its_clearance_hole():
    d = plate(20)
    v0 = d.measure(d._plate)["volume"]
    d.standard_part("S", "socket_head_screw", "M3", length=10, at=(5, 5, 20), plane=d.plane("top", base="XY", offset=20), cut=True)
    assert not d.errors, d.errors
    assert d.standard_part_cut("S") == "S Hole"
    # ISO 273 M3 normal: 3.4, the screw's length deep, flat.
    assert removed(d, before=v0) == pytest.approx(cyl(3.4, 10), rel=1e-5)
    # The part is in a component of its own; the plate's in the root and the screw doesn't overlap it.
    assert any(b["id"] != d._plate for b in d.bodies)
    assert d.interference() == []


def test_counterbored_socket_head_sits_in_it():
    d = plate(20)
    v0 = d.measure(d._plate)["volume"]
    d.standard_part("S", "socket_head_screw", "M3", length=10, plane=d.plane("top", base="XY", offset=20),
                    cut={"counterbore": True})
    assert not d.errors, d.errors
    # ISO 4762's counterbore 6.5 x 3.4, then 3.4 down to the screw's end.
    assert removed(d, before=v0) == pytest.approx(cyl(6.5, 3.4) + cyl(3.4, 10), rel=1e-5)
    screw = next(b for b in d.bodies if b["id"] != d._plate)
    assert screw["bbox"][1][2] == pytest.approx(20 - 3.4 + 3, abs=1e-3)
    assert d.interference() == []


def test_flat_head_countersinks_at_90_degrees():
    d = plate(20)
    v0 = d.measure(d._plate)["volume"]
    d.standard_part("F", "flat_head_screw", "M3", length=12, plane=d.plane("top", base="XY", offset=20), cut=True)
    assert not d.errors, d.errors
    R, r = 6.72 / 2, 3.4 / 2
    h = R - r   # 90 deg: as deep as it narrows
    assert removed(d, before=v0) == pytest.approx(frustum(R, r, h) + cyl(3.4, 12 - h), rel=1e-5)
    plate_id = d._plate
    # 45 deg off the axis: at 1 mm down the countersink is 2.36 across the radius.
    assert not d.inside(plate_id, (2.30, 0, 19))
    assert d.inside(plate_id, (2.42, 0, 19))
    cones = d.faces(d._plate).type("cone")
    assert len(cones) == 1
    assert d.interference() == []


def test_insert_bore():
    d = plate(20)
    v0 = d.measure(d._plate)["volume"]
    d.standard_part("I", "heat_set_insert", "M3", plane=d.plane("top", base="XY", offset=20), cut=d._plate)
    assert not d.errors, d.errors
    assert removed(d, before=v0) == pytest.approx(cyl(4.0, 5.7 + 1), rel=1e-5)   # Ø4.0, L + 1


def test_clinch_nut_hole_through_its_sheet():
    d = plate(1.5)
    v0 = d.measure(d._plate)["volume"]
    d.standard_part("N", "clinch_nut", "M3", sheet=1.5, plane=d.plane("top", base="XY", offset=1.5), cut=True)
    assert not d.errors, d.errors
    assert removed(d, before=v0) == pytest.approx(cyl(4.22, 1.5), rel=1e-5)


def test_bearing_seat_and_flanged_seat():
    d = plate(10)
    v0 = d.measure(d._plate)["volume"]
    d.standard_part("B", "ball_bearing", "684ZZ", plane=d.plane("top", base="XY", offset=10), cut=True)
    assert not d.errors, d.errors
    assert removed(d, before=v0) == pytest.approx(cyl(9, 4), rel=1e-5)
    brg = next(b for b in d.bodies if b["id"] != d._plate)
    assert brg["bbox"][0][2] == pytest.approx(6, abs=1e-3) and brg["bbox"][1][2] == pytest.approx(10, abs=1e-3)
    d = plate(10)
    d.standard_part("B", "flanged_bearing", "MF63ZZ", plane=d.plane("top", base="XY", offset=10), cut=True)
    assert removed(d, before=40 * 40 * 10) == pytest.approx(cyl(6, 2.5 - 0.6), rel=1e-5)
    assert d.interference() == []


def test_shoulder_screw_bore_and_tapped_thread():
    d = plate(30)
    v0 = d.measure(d._plate)["volume"]
    d.standard_part("SH", "shoulder_screw", "8", length=10, plane=d.plane("top", base="XY", offset=30), cut=True)
    assert not d.errors, d.errors
    # The shoulder's bore 8.1 its length deep, then M6's tap drill (5.0) for b = 11.25, a cosmetic thread on it.
    assert removed(d, before=v0) == pytest.approx(cyl(8.1, 10) + cyl(5.0, 11.25), rel=1e-5)
    assert any(t["designation"].startswith("M6") for t in d.info()["threads"])


def test_new_body_part_doesnt_cut_itself():
    d = plate(20)
    d.standard_part("P", "dowel_pin", "4", length=8, op="new", plane=d.plane("top", base="XY", offset=20), cut=True)
    assert not d.errors, d.errors
    assert d.measure(d._plate)["volume"] == pytest.approx(40 * 40 * 20 - cyl(4, 8), rel=1e-6)
    pin = next(b for b in d.bodies if b["id"] != d._plate)
    assert pin["volume"] == pytest.approx(cyl(4, 8), rel=1e-6)


def test_one_undo_step_and_redo():
    d = plate(20)
    n = len(d.timeline())
    d.standard_part("S", "socket_head_screw", "M4", length=12, plane=d.plane("top", base="XY", offset=20), cut=True)
    assert len(d.timeline()) == n + 3   # the plane, the part, its hole
    d.undo()
    assert len(d.timeline()) == n + 1
    assert d.measure(d._plate)["volume"] == pytest.approx(40 * 40 * 20, rel=1e-9)
    d.redo()
    assert d.measure(d._plate)["volume"] == pytest.approx(40 * 40 * 20 - cyl(4.5, 12), rel=1e-5)


def test_the_hole_follows_the_parts_edits_and_goes_with_it():
    d = plate(20)
    d.param("L", "10 mm")
    d.param("top", "20 mm")
    d.standard_part("S", "socket_head_screw", "M3", length="L", plane=d.plane("P", base="XY", offset="top"), center=(5, 0),
                    cut=True)
    full = 40 * 40 * 20
    assert d.measure(d._plate)["volume"] == pytest.approx(full - cyl(3.4, 10), rel=1e-5)
    d.set(L="14 mm")
    assert d.measure(d._plate)["volume"] == pytest.approx(full - cyl(3.4, 14), rel=1e-5)
    d.edit("S", size="M4")
    assert d.measure(d._plate)["volume"] == pytest.approx(full - cyl(4.5, 14), rel=1e-5)
    d.edit("S", cut={"fit": "close"})
    assert d.measure(d._plate)["volume"] == pytest.approx(full - cyl(4.3, 14), rel=1e-5)
    # Moved with its plane: the hole goes with it (5 mm lower: 5 mm less of it in the plate).
    d.set(top="25 mm")
    assert d.measure(d._plate)["volume"] == pytest.approx(full - cyl(4.3, 9), rel=1e-5)
    d.edit("S", cut=None)
    assert d.standard_part_cut("S") is None
    assert d.measure(d._plate)["volume"] == pytest.approx(full, rel=1e-9)
    d.edit("S", cut=True)
    assert d.standard_part_cut("S") == "S Hole"
    assert not d.errors, d.errors
    d.delete("S")
    names = [t[0] for t in d.timeline()]
    assert "S Hole" not in names
    assert d.measure(d._plate)["volume"] == pytest.approx(full, rel=1e-9)


def test_saved_and_opened(tmp_path):
    d = plate(20)
    d.standard_part("S", "flat_head_screw", "M4", length=16, plane=d.plane("top", base="XY", offset=20), cut=True)
    d.standard_part("B", "flanged_bearing", "MF84ZZ", at=(12, 12, 20), plane="top", cut=True)
    assert not d.errors, d.errors
    v = d.measure(d._plate)["volume"]
    nb = len(d.bodies)
    f = tmp_path / "c.ccd"
    d.save(f)
    e = cc.open(f, show=False)
    assert not e.errors, e.errors
    assert len(e.bodies) == nb
    assert e.measure(d._plate)["volume"] == pytest.approx(v, rel=1e-9)
    assert e.standard_part_cut("B") == "B Hole"
    e.edit("B", size="MF63ZZ")
    assert e.measure(d._plate)["volume"] > v


def test_suppressed_part_cuts_nothing():
    d = plate(20)
    d.standard_part("S", "socket_head_screw", "M3", length=10, plane=d.plane("top", base="XY", offset=20), cut=True)
    d.suppress("S")
    assert d.measure(d._plate)["volume"] == pytest.approx(40 * 40 * 20, rel=1e-9)
    d.unsuppress("S")
    assert d.measure(d._plate)["volume"] == pytest.approx(40 * 40 * 20 - cyl(3.4, 10), rel=1e-5)


def test_assembly_refuses_a_cut():
    a = cc.Design("asm", kind="assembly", show=False)
    with pytest.raises(cc.OpError):
        a.standard_part("S", "socket_head_screw", "M3", length=10, cut=True)
    a.standard_part("S", "socket_head_screw", "M3", length=10)
    assert not a.errors


def test_counterbored_button_head_sits_in_it():
    d = plate(20)
    v0 = d.measure(d._plate)["volume"]
    d.standard_part("S", "button_head_screw", "M3", length=10, plane=d.plane("top", base="XY", offset=20),
                    cut={"counterbore": True})
    assert not d.errors, d.errors
    # ISO 7380 M3: dk 5.7, k 1.65; its counterbore 1 mm wider, 0.4 deeper (6.7 x 2.05), the clearance 3.4 down to its end.
    assert removed(d, before=v0) == pytest.approx(cyl(6.7, 2.05) + cyl(3.4, 10), rel=1e-5)
    screw = next(b for b in d.bodies if b["id"] != d._plate)
    assert screw["bbox"][0][2] == pytest.approx(20 - 2.05 - 10, abs=1e-3)
    assert screw["bbox"][1][2] < 20 - 0.39
    assert d.interference() == []
    d.edit("S", size="M8", length=20)   # 14 x 4.4: 16 x 5.0, then 9 through the rest of the 20 mm plate
    assert removed(d, before=v0) == pytest.approx(cyl(16, 5.0) + cyl(9, 15), rel=1e-5)


def part_path(d, name):
    f = next(f for f in d._definition()["features"] if f["name"] == name)
    return next(o["path"] for o in d.occurrences if o["component"] == f["component"])


def test_the_hole_follows_the_parts_occurrence_moved():
    d = plate(20)
    d.standard_part("S", "socket_head_screw", "M3", length=10, plane=d.plane("top", base="XY", offset=20), cut=True)
    full = 40 * 40 * 20
    want = full - cyl(3.4, 10)
    pid = d._plate
    assert not d.inside(pid, (0, 0, 15)) and d.inside(pid, (8, 0, 15))
    d.move_occurrence(part_path(d, "S"), x=8)
    assert d.measure(pid)["volume"] == pytest.approx(want, rel=1e-6)
    assert d.inside(pid, (0, 0, 15)) and not d.inside(pid, (8, 0, 15))
    screw = next(b for b in d.bodies if b["id"] != pid)
    assert d.interference() == [], screw
    # Turned on its side: the hole follows the turn (a tilted bore), and back where it was made, as made.
    d.move_occurrence(part_path(d, "S"), x=0)
    assert not d.inside(pid, (0, 0, 15)) and d.inside(pid, (8, 0, 15))
    d.undo()
    assert d.inside(pid, (0, 0, 15)) and not d.inside(pid, (8, 0, 15))


def test_the_moved_hole_is_saved_and_opened(tmp_path):
    d = plate(20)
    d.standard_part("S", "socket_head_screw", "M3", length=10, plane=d.plane("top", base="XY", offset=20), cut=True)
    d.move_occurrence(part_path(d, "S"), x=-6, y=4)
    pid = d._plate
    assert not d.inside(pid, (-6, 4, 15))
    f = tmp_path / "moved.ccd"
    _ = d.bodies
    d.save(f)
    e = cc.open(f, show=False)
    # Opened from its kept state, the cut where the part was moved to: nothing rebuilt (the followed placement is in the key).
    assert e.info()["built"] == 0, e.info()["built"]
    assert not e.inside(pid, (-6, 4, 15)) and e.inside(pid, (0, 0, 15))
    # Moved again after opening: the hole follows, building only from it.
    e.move_occurrence(part_path(e, "S"), x=6, y=-4)
    assert not e.inside(pid, (6, -4, 15)) and e.inside(pid, (-6, 4, 15))


def test_the_hole_follows_a_joint_driven():
    d = plate(20)
    d.standard_part("S", "socket_head_screw", "M3", length=10, plane=d.plane("top", base="XY", offset=20), cut=True)
    path = part_path(d, "S")
    d.joint("J", "slider", a=d.origin(geometry="XY"), b=path, axis="x")
    assert not d.errors, d.errors
    r = d.drive("J", 10)
    assert r["ok"], r
    pid = d._plate
    assert d.inside(pid, (0, 0, 15)) and not d.inside(pid, (10, 0, 15))

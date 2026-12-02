"""What a script gets back from a feature call, and what stops it carrying on past a failure: strict mode, the summary each call
returns, toward= instead of guessing flips, held sketch numbers, step-by-step volumes. (From an agent's rebuild of a 30-step Fusion
timeline: a red feature it didn't see, extrudes and planes the wrong way, a symmetric distance read as the whole.)"""
import math
import os

import pytest

import cleancad as cc


@pytest.fixture(autouse=True)
def not_strict():
    was = cc.strict(False)
    yield
    cc.strict(was)


def block(w=40, h=20, t=5):
    d = cc.Design("b", show=False)
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), w, h)
    d.extrude("E1", s, t)
    return d


def box(d, body=None):
    return d.measure(body or d.bodies[-1])["bbox"]


# ---- 1. Strict mode

def test_off_by_default_a_failure_stays_red():
    d = block()
    f = d.fillet("F1", [], "1 mm")
    assert f == "F1" and f.status == "error" and "no edges" in f.messages[0]
    assert d.timeline()[-1][:3] == ("F1", "fillet", "error")


def test_strict_takes_the_failure_back_out_and_says_why():
    d = block()
    depth = d._doc.undo_depth
    cc.strict(True)
    with pytest.raises(cc.FeatureFailed) as e:
        d.fillet("F1", [], "1 mm")
    assert isinstance(e.value, cc.OpError)
    text = str(e.value)
    assert "F1" in text and "fillet" in text and "no edges to fillet" in text and "taken back out" in text, text
    assert e.value.feature == "F1" and e.value.status == "error" and e.value.taken_back == "undone"
    assert [t[0] for t in d.timeline()] == ["base", "E1"], "the design is as it was"
    assert d._doc.undo_depth == depth, "and so is its undo history"
    # d.feature(...) and edits too
    with pytest.raises(cc.FeatureFailed):
        d.feature("fillet", "F2", edges=[], radius="1")
    f = d.fillet("F3", d.edges().parallel("Z"), "1 mm")
    assert f.status == "ok"
    with pytest.raises(cc.FeatureFailed, match="F3"):
        d.edit("F3", radius="50 mm")
    assert d._feature("F3")["data"]["radius"] and d.timeline()[-1][2] == "ok"
    assert d.params[d._feature("F3")["data"]["radius"]] == pytest.approx(1.0), "the edit undone"


def test_strict_per_design_overrides_the_default_and_preview_is_left_alone():
    d = block()
    cc.strict(True)
    d.strict = False
    assert d.fillet("F1", [], "1 mm").status == "error"
    d.strict = None   # follows cc.strict again
    assert d.strict is True
    r = d.fillet("F2", [], "1 mm", preview=True)
    assert isinstance(r, dict), "preview=True calls return what they did"
    with pytest.raises(cc.FeatureFailed):
        d.fillet("F3", [], "1 mm")
    with pytest.raises(ValueError):
        cc.strict("sometimes")


def test_strict_warnings_and_inside_a_transaction():
    d = block()
    s = d.sketch("far", "XY")
    s.circle((200, 0), r=3)
    cc.strict("warnings")
    with pytest.raises(cc.FeatureFailed) as e:
        d.extrude("Miss", s, 3, op="cut")   # touches no body: a warning
    assert e.value.status == "warning"
    assert "Miss" not in [t[0] for t in d.timeline()]
    cc.strict(True)
    assert d.extrude("Miss", s, 3, op="cut").status == "warning", "errors only: a warning goes through"
    with d.transaction("several"):
        with pytest.raises(cc.FeatureFailed) as e:
            d.fillet("Bad", [], "1 mm")
        assert e.value.taken_back == "deleted"
        d.fillet("Good", d.edges().parallel("Z"), "1 mm")
    names = [t[0] for t in d.timeline()]
    assert "Bad" not in names and "Good" in names


# ---- 2. What each call says it did

def test_a_feature_call_returns_its_name_with_what_it_did():
    d = cc.Design("s", show=False)
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), 40, 20)
    e = d.extrude("E1", s, 5)
    assert e == "E1" and isinstance(e, str) and str(e) == "E1" and "%s" % e == "E1"
    assert d._feature(e)["name"] == "E1", "it goes anywhere a name does"
    assert e.status == "ok" and e.messages == [] and e.params == {"distance": "d3"}
    assert e.added == ["Body1"] and e.removed == []
    row, = e.bodies
    assert row["before"] is None and row["after"] == pytest.approx(4000) and row["faces"] == 6
    assert e.faces == 6 and e.volume == pytest.approx(4000)
    assert e.bboxes["Body1"][1][2] == pytest.approx(5, abs=1e-5)
    assert repr(e) == "<E1 ok: Body1 new 4000.00 mm³, +6 faces, z 0.00..5.00>"
    f = d.fillet("F1", d.edges().parallel("Z"), "1 mm")
    assert f.bodies[0]["diff"] == pytest.approx(-4 * (1 - math.pi / 4) * 5, rel=1e-6)
    assert repr(f) == "<F1 ok: Body1 -4.29 mm³ (3995.71), +4 faces, z 0.00..5.00>"
    ed = d.edit("E1", distance="8 mm")
    assert ed == "E1" and ed.bodies[0]["after"] == pytest.approx((800 - 4 * (1 - math.pi / 4)) * 8, rel=1e-6)
    assert "z 0.00..8.00" in repr(ed)
    p = d.plane("P1", base="XY", offset=3)
    assert repr(p) == "<P1 ok: no body changed>"
    bad = d.chamfer("C1", [], "1 mm")
    assert repr(bad).startswith("<C1 error: ")


def test_the_summary_says_what_an_edit_broke_downstream():
    d = block(t=5)
    d.fillet("F1", d.edges().perpendicular("Z").max("Z"), "2 mm")
    assert d.timeline()[-1][2] == "ok"
    cc.strict(True)   # (strict goes by the feature called: an edit that breaks a later one is said, not refused)
    ed = d.edit("E1", distance="1 mm")
    assert d.timeline()[-1][2] == "error"
    assert ed.status == "ok" and ed.broke == ["F1"] and "breaks F1" in repr(ed)


# ---- 3. Which way, without guessing

def test_toward_sets_an_extrudes_side_from_the_sketch_normal():
    d = cc.Design("t", show=False)
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), 40, 20)
    for i, (toward, z0, z1) in enumerate([("-Z", -5, 0), ("+Z", 0, 5), ((0, 0, -3), -5, 0), ({"point": (9, 9, 50)}, 0, 5), ("Z", 0, 5)]):
        name = "E%d" % i
        d.extrude(name, s, 5, toward=toward)
        b = box(d, d.bodies[-1])
        assert (b[0][2], b[1][2]) == pytest.approx((z0, z1), abs=1e-6), (toward, b)
        d.delete(name)
    d.extrude("Down", s, "-5 mm", toward="+Z")   # the distance's sign counted: still up
    assert box(d)[1][2] == pytest.approx(5, abs=1e-6)
    d.delete("Down")
    d.extrude("Two", s, 5, direction="two", distance2=2, toward="-Z")   # side 1's
    b = box(d)
    assert (b[0][2], b[1][2]) == pytest.approx((-5, 2), abs=1e-6)
    for bad in (dict(toward="+X"), dict(toward="-Z", direction="symmetric"), dict(toward="-Z", flip=True), dict(toward="-Z", along="X")):
        with pytest.raises(ValueError):
            d.extrude("Bad", s, 5, **bad)
    # On XZ the normal is -Y: toward +Y flips it.
    sx = d.sketch("front", "XZ")
    sx.circle((0, 50), r=3)
    d.extrude("Front", sx, 5, toward="+Y")
    b = box(d)
    assert (b[0][1], b[1][1]) == pytest.approx((0, 5), abs=1e-6)
    d.edit("Front", toward="-Y")
    b = box(d, d.bodies[-1])
    assert (b[0][1], b[1][1]) == pytest.approx((-5, 0), abs=1e-6)


def test_toward_a_body_on_a_face_cut_and_a_surface():
    d = block(t=10)
    top = d.faces().normal("+Z").max("Z").first
    s = d.sketch("top", top)
    s.circle(s.to_sketch((0, 0, 10)), r=3)
    d.extrude("Pocket", s, 4, op="cut", toward="Body1")   # into it: toward its middle
    assert d.measure("Body1")["volume"] == pytest.approx(8000 - math.pi * 9 * 4, rel=1e-6)
    d.extrude("Skim", faces=[d.faces().normal("+Z").max("Z").first], distance=1, op="cut", toward="-Z")
    assert box(d, "Body1")[1][2] == pytest.approx(9, abs=1e-6)
    q = d.sketch("q", "XY")
    line = q.line((-50, -30), (50, -30))
    d.surface_extrude("Wall", [q.ref(line)], 7, toward="-Z")
    assert d.bodies[-1]["bbox"][0][2] == pytest.approx(-7, abs=1e-5)   # (a surface: d.bodies' box)


def test_toward_sets_an_offset_planes_side():
    d = block(t=10)
    d.param("gap", "3 mm")
    top = d.faces().normal("+Z").max("Z").first
    d.plane("Below", base=top, offset="gap", toward="-Z")
    d.plane("Front", base="XZ", offset=3, toward="+Y")   # XZ's normal is -Y
    d.plane("Up", base="XZ", offset=-3, toward={"point": (0, 40, 0)})
    d.plane("Same", base=top, offset=2, toward="Body1", flip=True)   # flip turns it over, the offset still goes by toward
    planes = {p["name"]: p for p in d.info()["planes"]}
    assert planes["Below"]["origin"][2] == pytest.approx(7)
    assert planes["Front"]["origin"][1] == pytest.approx(3)
    assert planes["Up"]["origin"][1] == pytest.approx(3)
    assert planes["Same"]["origin"][2] == pytest.approx(8)
    d.set(gap="4 mm")
    assert {p["name"]: p for p in d.info()["planes"]}["Below"]["origin"][2] == pytest.approx(6), "the expression kept, negated"
    with pytest.raises(ValueError, match="square"):
        d.plane("Side", base="XY", offset=3, toward="+X")


def test_symmetric_half_is_the_distance_on_each_side():
    d = cc.Design("sym", show=False)
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), 10, 10)
    d.extrude("Half", s, 24, direction="symmetric")
    b = box(d)
    assert b[1][2] - b[0][2] == pytest.approx(48), "half (the default, Fusion's): 24 each side"
    d.edit("Half", measure="whole")
    b = box(d)
    assert b[1][2] - b[0][2] == pytest.approx(24)


# ---- 4. As-built joints say what they need

def test_as_built_joint_without_an_origin_says_so():
    d = cc.Design("j", show=False)
    a = d.component("A")
    s = d.sketch("sa", "XY")
    s.rect_center((0, 0), 10, 10)
    d.extrude("EA", s, 2)
    d.activate()
    b = d.component("B")
    s = d.sketch("sb", "XY")
    s.rect_center((20, 0), 10, 10)
    d.extrude("EB", s, 2)
    d.activate()
    with pytest.raises(ValueError, match=r"origin=d\.origin"):
        d.as_built_joint("J", "rigid", a, b)


# ---- 5. An inserted design's name is the occurrence's, as given

def test_insert_design_names_the_occurrence_as_given(tmp_path):
    p = cc.Design("Plate", show=False)
    s = p.sketch("sk", "XY")
    s.rect_center((0, 0), 40, 20)
    p.extrude("E", s, 5)
    path = os.path.join(str(tmp_path), "Plate.ccd")
    p.save(path)
    a = cc.Design("Asm", show=False, kind="assembly")
    q = a.insert_design(path, name="X:1")
    assert q.name == "X:1"
    assert [o["name"] for o in a.occurrences] == ["X:1"]
    assert [c["name"] for c in a.components if c.get("name") != a.name and c.get("id")] == ["X"], a.components
    q2 = a.insert_design(path, name="X:2", transform=(0, 50, 0))
    assert q2.name == "X:2" and sorted(o["name"] for o in a.occurrences) == ["X:1", "X:2"]
    a.undo()
    a.undo()
    assert a.occurrences == [] and not a.timeline(), "each insert one undo step"
    a.insert_design(path)
    assert [o["name"] for o in a.occurrences] == ["Plate:1"], "no name: Fusion's <component>:<n>, as before"


# ---- 6. A profile of numbers held where it's drawn

def test_hold_fully_constrains_a_polyline_of_numbers():
    d = cc.Design("h", show=False)
    s = d.sketch("L", "XY")
    pts = [(10, 5), (40, 5), (40, 15), (25, 15), (25, 35), (10, 35)]
    s.polyline(*pts, closed=True, hold=True)
    st = s.status()
    assert st["fully_constrained"] and st["dof"] == 0 and not st["redundant"] and not st["failed"], st
    loose = d.sketch("L2", "XY")
    loose.polyline(*pts, closed=True)
    assert loose.status()["dof"] == 12, "without hold a plain number pins nothing"
    # A 0 beside a held number: on the axis, as with expressions; negative numbers keep their side.
    t = d.sketch("T", "XY")
    t.polyline((0, 0), (30, 0), (30, 10), (-12.5, 10), (-12.5, 4), (0, 4), closed=True, hold=True)
    assert t.status()["fully_constrained"], t.status()
    assert t.points[[p for p, v in t.points.items() if v[0] < -1 and v[1] > 5][0]] == pytest.approx((-12.5, 10))
    r = d.sketch("R", "XY")
    r.rect((-30, -10), (-5, 20), hold=True)
    r.circle((-15, 0), r=3, hold=True)
    r.line((5, 5), (15, 25), hold=True)
    r.point((7, -3), hold=True)
    assert r.status()["fully_constrained"] and not r.status()["redundant"], r.status()
    d.extrude("E", s, 4)
    assert d.bodies[0]["volume"] == pytest.approx((30 * 10 + 15 * 20) * 4)


# ---- 7. Step by step against another CAD's volumes

def stepped():
    d = block(40, 20, 10)
    d.fillet("F1", d.edges().parallel("Z"), "2 mm")
    s = d.sketch("hole", "XY")
    s.circle((0, 0), r=3)
    d.extrude("Hole", s, extent="all", op="cut")
    return d


def test_compare_volumes_finds_the_first_step_that_diverges():
    d = stepped()
    plate = 8000.0
    fillet = plate - 4 * (4 - math.pi) * 10
    hole = fillet - math.pi * 9 * 10
    depth, rollback = d._doc.undo_depth, d._definition()["rollback"]
    r = d.compare_volumes({"Hole": hole, "E1": plate, "F1": fillet, "base": 0})
    assert [x["feature"] for x in r["steps"]] == ["base", "E1", "F1", "Hole"], "in the timeline's order"
    assert all(x["ok"] for x in r["steps"]) and r["first_divergence"] is None, r
    assert r["steps"][2]["got"] == pytest.approx(fillet, rel=1e-9)
    assert d._doc.undo_depth == depth and d._definition()["rollback"] == rollback, "the marker back, no undo step"
    off = d.compare_volumes([("E1", plate), ("F1", fillet - 50), ("Hole", hole), ("Nope", 1.0)])
    assert off["first_divergence"] == "F1"
    assert off["steps"][1]["diff"] == pytest.approx(50, rel=1e-6) and not off["steps"][1]["ok"]
    assert off["steps"][-1] == {"feature": "Nope", "expected": 1.0, "got": None, "diff": None, "ok": False}
    text = repr(off)
    assert "first divergence: F1" in text and "missing" in text
    # Rolled back first: it stays so. Inside a transaction: the marker put back by hand.
    d.rollback("F1")
    d.compare_volumes({"E1": plate})
    assert [t[2] for t in d.timeline()][-1] == "rolled back"
    d.rollback(None)
    with d.transaction("look"):
        assert d.compare_volumes({"E1": plate})["first_divergence"] is None
        assert d._definition()["rollback"] == -1

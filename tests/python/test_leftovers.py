"""Named views, timeline groups, no history, symmetric drafts, text on a path."""
import math

import pytest

import cleancad as cc


def plate():
    d = cc.Design("plate", show=False)
    s = d.sketch("sk", "XY")
    s.rect_center((0, 0), 60, 40)
    d.extrude("E", s, 10)
    d.fillet("F", d.edges().parallel("Z"), "3 mm")
    d.chamfer("C", d.edges().max("Z"), "1 mm")
    assert not d.errors, d.errors
    return d


# ---- Named views

def test_named_views_save_and_undo(tmp_path):
    d = plate()
    assert d.named_views == []
    d.save_view("Mine", yaw=10, pitch=20, target=(1, 2, 3), distance=250)
    v = d.named_views[0]
    assert v["name"] == "Mine" and v["yaw"] == 10 and v["target"] == [1, 2, 3] and v["distance"] == 250
    d.save_view("Mine", yaw=11)
    assert len(d.named_views) == 1 and d.named_views[0]["yaw"] == 11, "the same name is that view again"
    d.undo()
    assert d.named_views[0]["yaw"] == 10
    path = tmp_path / "x.ccd"
    d.save(str(path))
    assert cc.open(str(path)).named_views[0]["name"] == "Mine"
    d.delete_view("Mine")
    assert d.named_views == []
    with pytest.raises(cc.OpError):
        d.delete_view("Mine")
    with pytest.raises(cc.OpError):
        d.save_view("")
    with pytest.raises(cc.OpError):
        d.save_view("Bad", distance=-1)


# ---- Timeline groups

def test_groups_of_features(tmp_path):
    d = plate()
    g = d.timeline_group("Finish", ["F", "C"])
    rows = d.timeline_groups
    assert rows == [{"id": g, "name": "Finish", "features": ["F", "C"], "collapsed": False}]
    d.collapse_group(g)
    assert d.timeline_groups[0]["collapsed"] is True
    d.undo()
    assert d.timeline_groups[0]["collapsed"] is False
    assert not d.errors, "a group changes nothing built"
    path = tmp_path / "x.ccd"
    d.save(str(path))
    assert cc.open(str(path)).timeline_groups[0]["features"] == ["F", "C"]
    d.ungroup(g)
    assert d.timeline_groups == []


def test_group_refusals():
    d = plate()
    with pytest.raises(cc.OpError):
        d.timeline_group("One", ["F"])
    with pytest.raises(cc.OpError):
        d.timeline_group("Apart", ["sk", "C"])
    d.timeline_group("A", ["F", "C"])
    with pytest.raises(cc.OpError):
        d.timeline_group("B", ["E", "F"])
    with pytest.raises(cc.OpError):
        d.ungroup("nope")
    with pytest.raises(KeyError):
        d.timeline_group("C", ["F", "nope"])


def test_groups_keep_to_what_there_is():
    d = plate()
    d.timeline_group("Finish", ["E", "F", "C"])
    d.delete("C")
    assert d.timeline_groups[0]["features"] == ["E", "F"], "what's deleted leaves it"
    d.undo()
    assert d.timeline_groups[0]["features"] == ["E", "F", "C"]
    d.delete("F")
    assert d.timeline_groups[0]["features"] == ["E", "C"], "still side by side"
    d.undo()
    # Something moved in between them: then they're not together, and the group's gone.
    d.ungroup(d.timeline_groups[0]["id"])
    d.plane("P", base="XY", offset=5)
    d.timeline_group("Finish", ["F", "C"])
    d.move("P", "F")
    assert d.timeline_groups == []
    assert not d.errors, d.errors


# ---- No history

def test_flatten_keeps_the_bodies_and_drops_the_recipe():
    d = plate()
    d.param("w", "10 mm")
    d.param("h", "w * 2")
    d.appearance("Body1", "#c02020")
    volume, name = d.bodies[0]["volume"], d.bodies[0]["name"]
    d.flatten()
    assert not d.errors, d.errors
    assert [t[1] for t in d.timeline()] == ["base_feature"]
    assert d.bodies[0]["volume"] == pytest.approx(volume, rel=1e-6)
    assert d.bodies[0]["name"] == name
    assert d.bodies[0]["color"] == "#c02020", "its colour stays with it"
    assert d.params["h"] == pytest.approx(20), "user parameters keep their values"
    assert [p for p in d.parameters() if not p["user"]] == [], "the features' have gone"
    # Work goes on from there.
    s = d.sketch("more", d.faces().normal("+Z").max("Z").first)
    s.circle((0, 0), d="10 mm")
    d.extrude("Hole", s, -5, op="cut")
    assert not d.errors, d.errors
    assert d.bodies[0]["volume"] == pytest.approx(volume - math.pi * 25 * 5, rel=1e-3)
    for _ in range(4):
        d.undo()     # the extrude, the circle, the sketch, the flatten
    assert [t[0] for t in d.timeline()] == ["sk", "E", "F", "C"], "undo brings the history back"
    assert d.bodies[0]["volume"] == pytest.approx(volume, rel=1e-6)


def test_flatten_an_assembly_refuses_and_empty_is_fine():
    d = cc.Design("t", show=False)
    d.component("A")
    d.box("B", 10, 10, 10)
    d.activate()
    with pytest.raises(cc.OpError, match="assembly"):
        d.flatten()
    e = cc.Design("empty", show=False)
    e.flatten()
    assert e.timeline() == [] and e.bodies == []


# ---- Symmetric draft

def test_symmetric_draft_tapers_both_ways_from_the_plane():
    d = cc.Design("t", show=False)
    s = d.sketch("sk", "XY")
    s.rect_center((0, 0), 40, 40)
    d.extrude("E", s, 20, direction="symmetric")   # z -20..20
    side = d.faces().normal("+X").first
    d.draft("D", [side], "XY", "5 deg", symmetric=True)
    assert not d.errors, d.errors
    lo, hi = d.bodies[0]["bbox"]
    # At the plane it's where it was; at each end it's come in, or gone out, the same both ways.
    top = [f for f in d.faces().type("plane") if abs(f["dir"][2]) > 0.99 and f["c"][2] > 0][0]
    bottom = [f for f in d.faces().type("plane") if abs(f["dir"][2]) > 0.99 and f["c"][2] < 0][0]
    assert top["size"] == pytest.approx(bottom["size"], rel=1e-6)
    taper = 20 * math.tan(math.radians(5))
    assert abs(top["size"] - 40 * 40) == pytest.approx(40 * taper, rel=1e-3)
    # The volume changes by two wedges of the same size.
    assert d.bodies[0]["volume"] == pytest.approx(40 * 40 * 40 + 2 * (top["size"] - 1600) * 20 / 2, rel=1e-3)
    # Whole body solid, and it's still one body.
    assert len(d.bodies) == 1
    # The plane's edge is sharp: there's a crease there, on the faces' parting line.
    assert len([f for f in d.faces().where(lambda f: f["dir"][0] > 0.9)]) == 2


def test_symmetric_draft_needs_the_plane_through_it():
    d = cc.Design("t", show=False)
    d.box("B", 40, 40, 40)   # z 0..40
    side = d.faces().normal("+X").first
    d.plane("P", base="XY", offset=20)
    d.draft("D", [side], "P", "3 deg", symmetric=True)
    assert not d.errors, d.errors
    assert d.bodies[0]["volume"] != pytest.approx(64000, abs=1)
    plain = cc.Design("p", show=False)
    plain.box("B", 40, 40, 40)
    plain.plane("P", base="XY", offset=20)
    plain.draft("D", [plain.faces().normal("+X").first], "P", "3 deg")
    assert not plain.errors
    # One way only, unlike the symmetric one: top bigger, bottom smaller.
    tops = sorted(f["size"] for f in plain.faces().type("plane") if abs(f["dir"][2]) > 0.99)
    assert tops[0] != pytest.approx(tops[1], rel=1e-6)


# ---- Spline points and handles can be dimensioned like any others

def test_dimensions_on_spline_points_and_handles():
    d = cc.Design("t", show=False)
    s = d.sketch("sk", "XY")
    sp = s.fit_spline((0, 0), (20, 10), (40, 0), start_handle=(5, 8), end_handle=(35, 8))
    points = list(sp.points)
    assert len(points) >= 3
    s.distance("O", points[1], "25 mm", orient="horizontal")
    assert s.points[str(points[1])][0] == pytest.approx(25, abs=1e-6), "a fit point"
    handles = [k for k in s.points if k != "O" and str(k) not in [str(p) for p in points]]
    assert handles, "its handles are points too"
    s.distance("O", handles[0], "12 mm", orient="vertical")
    assert s.points[handles[0]][1] == pytest.approx(12, abs=1e-6), "a handle"
    assert s.status()["solved"]


# ---- Text on a path

def test_text_along_a_line_runs_with_it():
    d = cc.Design("t", show=False)
    s = d.sketch("sk", "XY")
    line = s.line((0, 0), (100, 100), construction=True)
    t = s.text("LINE", (0, 0), height="10 mm", path=line)
    regions = s.profiles()
    assert len(regions) >= 4, regions
    # Along the 45 degree line: its letters' middle is on or just to the left of it.
    for r in regions:
        u, v = r["at"]
        assert -2 < v - u < 15, r["at"]
    assert max(r["at"][0] + r["at"][1] for r in regions) > 20


def test_text_round_a_circle():
    d = cc.Design("t", show=False)
    s = d.sketch("sk", "XY")
    c = s.circle((0, 0), r=40, construction=True)
    s.text("ROUND", (40, 0), height="8 mm", path=c)
    regions = [r for r in s.profiles() if r.get("text")]
    assert len(regions) >= 5, s.profiles()
    # Letters sit outside the circle, within a letter's height of it, and spread round it.
    angles = []
    for r in regions:
        u, v = r["at"]
        assert 35 < math.hypot(u, v) < 52, r["at"]    # (a straight letter on a round line dips inside it)
        angles.append(math.atan2(v, u))
    assert max(angles) - min(angles) > 0.3
    d.extrude("E", s, 2, profiles="all")
    assert not d.errors, d.errors
    assert d.bodies, "they extrude"


def test_text_flipped_runs_the_other_way_on_the_other_side():
    d = cc.Design("t", show=False)
    s = d.sketch("sk", "XY")
    line = s.line((0, 0), (100, 0), construction=True)
    s.text("AB", (100, 0), height="10 mm", path=line, flip=True)
    regions = s.profiles()
    assert regions, s.profiles()
    assert all(r["at"][1] < 0 for r in regions), "below the line: upside down to it"
    assert all(r["at"][0] < 100 for r in regions)


def test_text_too_long_says_so_and_a_bad_path_too():
    d = cc.Design("t", show=False)
    s = d.sketch("sk", "XY")
    line = s.line((0, 0), (10, 0), construction=True)
    s.text("MUCH TOO LONG FOR THIS LINE", (0, 0), height="10 mm", path=line)
    assert "longer" in str(d.errors), d.errors
    e = cc.Design("u", show=False)
    q = e.sketch("sk", "XY")
    q.text("X", (0, 0), path="nope")
    assert "no curve" in str(e.errors), e.errors

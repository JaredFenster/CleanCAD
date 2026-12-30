"""SolidCraft's constraint policy and profile rule, through the Python API (headless): a redundant
constraint that holds is kept (and said to be), a conflicting one is refused naming what it
conflicts with, a dimension the sketch already determines becomes a driven one, inferred
constraints are dropped one at a time; every closed loop is a profile less the loops inside it."""

import pytest

import cleancad as cc


def new(name="pol"):
    d = cc.Design(name, show=False)
    return d, d.sketch("sk", "XY")


def ids(s, key="constraints"):
    return [k["id"] for k in s._data().get(key, [])]


def test_redundant_constraint_is_kept_and_says_what_implies_it():
    d, s = new()
    bottom, right, top, left = s.rect((0, 0), (30, 20))
    before = s.status()
    s.parallel(bottom, top)          # already parallel through the horizontals: kept, not refused
    par = ids(s)[-1]
    st = s.status()
    assert st["solved"] and st["dof"] == before["dof"]
    assert par in st["redundant"], st
    implied = st["implied_by"][par]
    hv = {k["id"] for k in s._data()["constraints"] if k["type"] in ("horizontal", "vertical")}
    assert implied and set(implied) <= hv, implied


def test_conflicting_constraint_is_refused_naming_the_conflict():
    d, s = new()
    l1 = s.line((0, 0), (20, 0))
    l2 = s.line((0, 10), (20, 14))
    s.horizontal(l1)
    s.distance(l1, value=20)
    s.distance(l2, value=20)         # (so neither can shrink to nothing to get out of it)
    s.parallel(l1, l2)
    par = ids(s)[-1]
    n = len(ids(s))
    with pytest.raises(cc.OpError, match="conflicts with") as e:
        s.perpendicular(l1, l2)
    assert par in str(e.value), str(e.value)
    assert len(ids(s)) == n          # nothing added, the sketch as it was
    assert s.status()["solved"]


def test_dimension_already_determined_becomes_driven():
    d, s = new()
    bottom, right, top, left = s.rect((0, 0), (30, 20))
    s.distance(bottom, value=30)
    got = s.distance(top, value=30)  # the top is as long as the bottom already
    dims = {x["id"]: x for x in s.dimensions}
    assert got in dims and dims[got]["driven"], dims
    assert dims[got]["value"] == pytest.approx(30)
    assert s.status()["solved"]


def test_conflicting_dimension_is_refused():
    d, s = new()
    bottom, right, top, left = s.rect((0, 0), (30, 20))
    first = s.distance(bottom, value=30)
    kept = [x["id"] for x in s.dimensions]
    with pytest.raises(cc.OpError, match="conflicts with"):
        s.distance(top, value=40)
    assert [x["id"] for x in s.dimensions] == kept
    assert d.params[first] == pytest.approx(30)


def test_inferred_constraints_are_dropped_one_at_a_time():
    d, s = new()
    bottom, right, top, left = s.rect((0, 0), (30, 20))
    pts = s._data()["points"]
    # A line onto two corners, sent as a drawing tool sends what it inferred: horizontal (redundant:
    # the corners are level already), and parallel to the bottom (redundant too). Both go, the line stays.
    a, b = top.p0, top.p1
    r = s._edit("Line", add={"curves": [{"id": "$c", "type": "line", "p0": a, "p1": b}],
                             "constraints": [{"type": "parallel", "refs": ["$c", str(bottom)], "infer": True},
                                             {"type": "horizontal", "refs": ["$c"], "infer": True}]})
    assert len(r["dropped"]) == 2, r
    line = r["ids"]["$c"]
    assert any(c["id"] == line for c in s.curves)
    assert not any("infer" in k for k in s._data()["constraints"])
    # One that would conflict (vertical on a level line between level corners) is dropped too.
    r = s._edit("Line", add={"curves": [{"id": "$c", "type": "line", "p0": a, "p1": b}],
                             "constraints": [{"type": "vertical", "refs": ["$c"], "infer": True}]})
    assert len(r["dropped"]) == 1, r
    assert s.status()["solved"]
    assert s.points[a] == pytest.approx(tuple(pts[a]))   # nothing moved for it


def test_inferred_one_that_holds_and_adds_is_kept():
    d, s = new()
    l1 = s.line((0, 0), (20, 3))
    r = s._edit("Line", add={"points": {"$p": [30, 10]},
                             "curves": [{"id": "$c", "type": "line", "p0": l1.p1, "p1": "$p"}],
                             "constraints": [{"type": "perpendicular", "refs": ["$c", str(l1)], "infer": True}]})
    assert r["dropped"] == []
    assert any(k["type"] == "perpendicular" for k in s._data()["constraints"])


def test_a_point_constrained_to_itself_is_refused():
    d, s = new()
    l = s.line((0, 0), (10, 0))
    with pytest.raises(cc.OpError):
        s.coincident(l.p0, l.p0)


def test_profiles_every_loop_less_its_children():
    d, s = new()
    s.rect((-20, -20), (20, 20))
    s.circle((0, 0), r=8)
    profs = s.profiles()
    assert len(profs) == 2           # the ring and the disc
    by_depth = sorted(profs, key=lambda p: p["depth"])
    assert by_depth[0]["depth"] == 0 and by_depth[1]["depth"] == 1
    assert by_depth[0]["area"] == pytest.approx(40 * 40 - 3.141592653589793 * 64, rel=1e-3)
    # auto takes the even depths: the plate with its hole.
    d.extrude("plate", s, "5 mm")
    assert d.volume() == pytest.approx(by_depth[0]["area"] * 5, rel=1e-3)


def test_profiles_an_island_in_a_hole():
    d, s = new()
    s.rect((-30, -30), (30, 30))
    s.circle((0, 0), r=20)
    s.circle((0, 0), r=5)
    depths = sorted(p["depth"] for p in s.profiles())
    assert depths == [0, 1, 2]


def test_profiles_crossing_curves_are_one_level():
    # Two overlapping circles: all three regions are side by side (SolidCraft's), so "auto" takes
    # them all (the two discs together), where the old rule left the lens out as a hole.
    d, s = new()
    s.circle((0, 0), r=10)
    s.circle((12, 0), r=10)
    profs = s.profiles()
    assert len(profs) == 3
    assert all(p["depth"] == 0 for p in profs), profs
    d.extrude("pair", s, "2 mm")
    assert d.volume() == pytest.approx(sum(p["area"] for p in profs) * 2, rel=1e-3)


def test_a_click_takes_the_innermost_profile():
    d, s = new()
    s.rect((-20, -20), (20, 20))
    s.circle((0, 0), r=8)
    d.extrude("disc", s, "3 mm", profiles=[(0, 0)])
    assert d.volume() == pytest.approx(3.141592653589793 * 64 * 3, rel=1e-3)


def test_old_unfixed_auto_keeps_the_old_depths(tmp_path):
    # A file from before profiles were fixed when a feature was added: "select": "auto" stored as
    # it is. It takes what it took then (the lens of two overlapping circles left out), so it
    # rebuilds the same.
    import json
    import zipfile

    d, s = new()
    s.circle((0, 0), r=10)
    s.circle((12, 0), r=10)
    profs = s.profiles()
    total = sum(p["area"] for p in profs)
    lens = min(p["area"] for p in profs)
    d.extrude("pair", s, "2 mm")
    path = tmp_path / "new.ccd"
    d.save(str(path))
    with zipfile.ZipFile(path) as z:
        files = {n: z.read(n) for n in z.namelist()}
    design = json.loads(files["design.json"])
    unfixed = 0
    for f in design["features"]:
        if f.get("name") == "pair":
            assert "regions" in f["data"]["profiles"]
            f["data"]["profiles"] = {"sketch": f["data"]["profiles"]["sketch"], "select": "auto"}
            unfixed += 1
    assert unfixed == 1
    files["design.json"] = json.dumps(design).encode()
    old = tmp_path / "old.ccd"
    with zipfile.ZipFile(old, "w") as z:
        for n, b in files.items():
            z.writestr(n, b)
    o = cc.open(str(old), show=False)
    assert o.volume() == pytest.approx((total - lens) * 2, rel=1e-3)
    assert d.volume() == pytest.approx(total * 2, rel=1e-3)


def test_repeating_relations_reuses_the_same_pair_but_keeps_other_contacts():
    d, s = new()
    arc = s.arc((-17, 12), (-21, 15), (-17, 7))
    left = s.line(arc.start, (-15, 23))
    base = s.line(arc.end, (1, 7))
    s.tangent(arc, left)
    s.tangent(arc, base)
    original = ids(s)
    for _ in range(15):
        s.tangent(left, arc)
        s.tangent(arc, left)
    assert ids(s) == original
    assert len(original) == 2
    assert s.status()["solved"]
    s.horizontal(base)
    s.horizontal(base)
    assert len(ids(s)) == 3


def test_duplicate_relations_with_fresh_ids_in_one_edit():
    d, s = new()
    r = s._edit(add={"points": {"$a": [1, 1], "$b": [4, 1]},
                     "constraints": [{"id": "$first", "type": "horizontal", "refs": ["$a", "$b"]},
                                     {"id": "$again", "type": "horizontal", "refs": ["$b", "$a"]}]})
    assert ids(s) == [r["ids"]["$first"]]
    assert r["ids"]["$again"] == r["ids"]["$first"]

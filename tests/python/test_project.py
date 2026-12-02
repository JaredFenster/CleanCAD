"""Designs in designs: insert, out of date, update down a chain, pin, break, derive; project folders and versions."""
import math
import os
import time

import cleancad as cc
import pytest


def write_part(path, w=20, name="part"):
    d = cc.Design(name, show=False)
    d.param("w", f"{w} mm")
    d.box("B", "w", 10, 5)
    d.save(str(path))
    return d


def touch_later(path):
    """Files can land in the same clock tick: the hash tells them apart, but the size and time cache needs moving on."""
    st = os.stat(path)
    os.utime(path, (st.st_atime, st.st_mtime + 2))


def edit_part(path, **params):
    d = cc.open(str(path), show=False)
    d.set(**params)
    d.save(str(path))
    touch_later(path)


def volume(d):
    return sum(b["volume"] for b in d.bodies)


def test_insert_makes_a_component_with_the_bodies(tmp_path):
    part = tmp_path / "part.ccd"
    write_part(part)
    d = cc.Design("top", show=False)
    q = d.insert_design(part)
    assert not d.errors, d.errors
    assert volume(d) == pytest.approx(1000)
    assert q.name.startswith("part")
    refs = d.references
    assert len(refs) == 1
    assert refs[0]["state"] == "current"
    assert refs[0]["name"] == "part"
    assert [c["name"] for c in d.components if c["id"]] == ["part"]
    assert d.active_component == ""


def test_insert_needs_a_file(tmp_path):
    d = cc.Design("top", show=False)
    with pytest.raises(Exception):
        d.insert_design(tmp_path / "nope.ccd")


def test_inserted_twice_shares_a_component(tmp_path):
    part = tmp_path / "part.ccd"
    write_part(part)
    d = cc.Design("top", show=False)
    a = d.insert_design(part)
    b = d.insert_design(part, transform=(50, 0, 0))
    assert a.component == b.component
    assert len(d.references) == 1
    assert d.world_point(b, (0, 0, 0))[0] == pytest.approx(50)
    # Two placements, one body.
    assert len(d.occurrences) == 2


def test_joints_work_on_it(tmp_path):
    part = tmp_path / "part.ccd"
    write_part(part)
    d = cc.Design("top", show=False)
    a = d.insert_design(part, grounded=True)
    b = d.insert_design(part, transform=(0, 100, 0))
    d.joint("J", "slider", a=(a, d.origin(point=(0, 0, 0))), b=(b, d.origin(point=(0, 0, 0))), axis="x")
    assert not d.errors, d.errors
    r = d.drive("J", 40)
    assert d.world_point(b, (0, 0, 0))[0] == pytest.approx(40)


def test_it_opens_without_the_source(tmp_path):
    part = tmp_path / "part.ccd"
    write_part(part)
    d = cc.Design("top", show=False)
    d.insert_design(part)
    top = tmp_path / "top.ccd"
    d.save(top)
    os.remove(part)
    again = cc.open(top, show=False)
    assert not again.errors
    assert volume(again) == pytest.approx(1000)
    assert again.references[0]["state"] == "missing"
    # Update all reports what it couldn't find; asked by name it refuses.
    assert again.update_references()["missing"] == ["part"]
    with pytest.raises(Exception):
        again.update_references(again.references[0]["id"])


def test_out_of_date_and_update(tmp_path):
    part = tmp_path / "part.ccd"
    write_part(part)
    d = cc.Design("top", show=False)
    d.insert_design(part)
    assert d.references[0]["state"] == "current"
    edit_part(part, w="40 mm")
    assert d.references[0]["state"] == "out_of_date"
    assert volume(d) == pytest.approx(1000)     # nothing moves until asked
    r = d.update_references()
    assert r["updated"] == ["part"]
    assert volume(d) == pytest.approx(2000)
    assert d.references[0]["state"] == "current"
    d.undo()
    assert volume(d) == pytest.approx(1000)
    assert d.references[0]["state"] == "out_of_date"


def test_faces_picked_on_it_survive_an_update(tmp_path):
    part = tmp_path / "part.ccd"
    write_part(part)
    d = cc.Design("top", show=False)
    q = d.insert_design(part, grounded=True)
    r = d.insert_design(part, transform=(0, 100, 0))
    body = d.bodies[0]["name"]
    top = d.faces(body, occurrence=q).normal("+Z").first
    bottom = d.faces(body, occurrence=r).normal("-Z").first
    d.joint("J", "rigid", a=top, b=bottom)
    assert not d.errors, d.errors
    assert d.world_point(r, (0, 0, 0))[2] == pytest.approx(5)
    edit_part(part, w="40 mm")
    d.update_references()
    assert not d.errors, d.errors
    assert d.world_point(r, (0, 0, 0))[2] == pytest.approx(5)


def test_the_chain_part_sub_top_comes_right_from_the_top(tmp_path):
    part = tmp_path / "part.ccd"
    write_part(part)
    sub = cc.Design("sub", show=False)
    sub.insert_design(part)
    sub.insert_design(part, transform=(0, 50, 0))
    sub_path = tmp_path / "sub.ccd"
    sub.save(sub_path)
    top = cc.Design("top", show=False)
    top.insert_design(sub_path)
    top.insert_design(sub_path, transform=(200, 0, 0))
    top_path = tmp_path / "top.ccd"
    top.save(top_path)
    # The top holds a rigid snapshot: two bodies, placed twice over.
    assert len(top.bodies) == 2
    assert sum(b["volume"] for b in top.bodies) == pytest.approx(2000)
    assert top.references[0]["state"] == "current"
    # Edit the part: the sub-assembly's file hasn't changed, but the top must still know.
    edit_part(part, w="40 mm")
    assert top.references[0]["state"] == "out_of_date"
    top.update_references()
    assert sum(b["volume"] for b in top.bodies) == pytest.approx(4000)
    assert top.references[0]["state"] == "current"
    # The sub-assembly's file was brought up to date and saved on the way.
    s = cc.open(sub_path, show=False)
    assert s.references[0]["state"] == "current"
    assert volume(s) == pytest.approx(2000)
    # Opened fresh, the top is right too.
    top.save(top_path)
    fresh = cc.open(top_path, show=False)
    assert fresh.references[0]["state"] == "current"
    assert sum(b["volume"] for b in fresh.bodies) == pytest.approx(4000)


def test_a_design_cant_go_inside_itself(tmp_path):
    a_path = tmp_path / "a.ccd"
    a = write_part(a_path)
    with pytest.raises(Exception, match="inside itself"):
        a.insert_design(a_path)
    b = cc.Design("b", show=False)
    b.insert_design(a_path)
    b_path = tmp_path / "b.ccd"
    b.save(b_path)
    a = cc.open(a_path, show=False)
    with pytest.raises(Exception, match="inside itself"):
        a.insert_design(b_path)


def test_pin_and_unpin(tmp_path):
    part = tmp_path / "part.ccd"
    write_part(part)
    d = cc.Design("top", show=False)
    d.insert_design(part)
    ref = d.references[0]["id"]
    d.pin_reference(ref)
    edit_part(part, w="40 mm")
    assert d.references[0]["state"] == "pinned"
    assert d.update_references()["updated"] == []
    assert volume(d) == pytest.approx(1000)
    with pytest.raises(Exception, match="pinned"):
        d.update_references(ref)
    d.pin_reference(ref, False)
    assert d.references[0]["state"] == "out_of_date"
    d.update_references(ref)
    assert volume(d) == pytest.approx(2000)


def test_break_link_keeps_the_geometry(tmp_path):
    part = tmp_path / "part.ccd"
    write_part(part)
    d = cc.Design("top", show=False)
    d.insert_design(part)
    d.break_reference(d.references[0]["id"])
    assert d.references == []
    assert volume(d) == pytest.approx(1000)
    edit_part(part, w="40 mm")
    assert d.update_references()["updated"] == []
    assert volume(d) == pytest.approx(1000)


def test_the_source_edited_and_saved_comes_in_on_update(tmp_path):
    part = tmp_path / "part.ccd"
    write_part(part)
    d = cc.Design("top", show=False)
    d.insert_design(part)
    p = cc.open(d.references[0]["path"], show=False)
    p.set(w="60 mm")
    p.save(part)
    assert d.references[0]["state"] == "out_of_date"
    d.update_references()
    assert volume(d) == pytest.approx(3000)
    assert d.references[0]["state"] == "current"
    assert volume(cc.open(part, show=False)) == pytest.approx(3000)


def test_moved_together_it_still_finds_the_source(tmp_path):
    (tmp_path / "x").mkdir()
    part = tmp_path / "x" / "part.ccd"
    write_part(part)
    d = cc.Design("top", show=False)
    d.insert_design(part)
    top = tmp_path / "x" / "top.ccd"
    d.save(top)
    # Now saved, its relative path counts; rename the folder.
    d.update_references()
    d.save(top)
    os.rename(tmp_path / "x", tmp_path / "y")
    again = cc.open(tmp_path / "y" / "top.ccd", show=False)
    assert again.references[0]["state"] != "missing"
    assert "y" in again.references[0]["path"]


def test_derive_bodies_params_and_sketches(tmp_path):
    src = cc.Design("src", show=False)
    src.param("w", "30 mm")
    src.param("a", "15 deg")
    s = src.sketch("Outline", "XZ")
    s.rect_center((0, 0), "w", "w / 2")
    src.box("B", "w", 10, 5)
    src.box("C", 5, 5, 5, center=(100, 0))
    path = tmp_path / "src.ccd"
    src.save(path)
    d = cc.Design("d", show=False)
    r = d.derive(path, bodies=["Body1"], params=["w", "a"], sketches=["Outline"])
    assert not d.errors, d.errors
    assert len(d.bodies) == 1
    assert d.bodies[0]["volume"] == pytest.approx(1500)
    assert d.params["w"] == pytest.approx(30)
    assert d.params["a"] == pytest.approx(math.radians(15))
    assert d.components == [c for c in d.components if not c["id"]]    # no component: into the active one
    # The sketch came too, where it was, as ordinary geometry to build on.
    sk = d.sketch_of("Outline")
    assert len(sk.profiles()) == 1
    assert sk.profiles()[0]["area"] == pytest.approx(30 * 15)
    d.extrude("E", sk, 3)
    assert not d.errors, d.errors
    bb = d.bodies[-1]["bbox"]
    assert bb[1][1] - bb[0][1] == pytest.approx(3, abs=1e-3)   # along XZ's normal


def test_derive_updates(tmp_path):
    src = cc.Design("src", show=False)
    src.param("w", "30 mm")
    src.box("B", "w", 10, 5)
    path = tmp_path / "src.ccd"
    src.save(path)
    d = cc.Design("d", show=False)
    d.derive(path, params=["w"], name="From src")
    assert d.references[0]["type"] == "derive"
    edit_part(path, w="60 mm")
    assert d.references[0]["state"] == "out_of_date"
    d.update_references()
    assert d.params["w"] == pytest.approx(60)
    assert d.bodies[0]["volume"] == pytest.approx(3000)


def test_derive_refuses_what_isnt_there(tmp_path):
    path = tmp_path / "p.ccd"
    write_part(path)
    d = cc.Design("d", show=False)
    with pytest.raises(Exception, match="no parameter"):
        d.derive(path, params=["nope"])
    with pytest.raises(Exception, match="no body"):
        d.derive(path, bodies=["nope"])
    with pytest.raises(Exception, match="no sketch"):
        d.derive(path, sketches=["nope"])


def test_describe_a_source(tmp_path):
    path = tmp_path / "p.ccd"
    write_part(path)
    info = cc.describe_design(path)
    assert info["bodies"] == ["Body1"]
    assert "w" in [p["name"] for p in info["params"]]


def test_project_versions(tmp_path):
    p = cc.Project(tmp_path / "proj")
    d = cc.Design("thing", show=False)
    d.param("w", "20 mm")
    d.box("B", "w", 10, 5)
    assert p.save(d, "thing", comment="first") == 1
    d.set(w="40 mm")
    assert p.save(d, "thing") == 2
    entries = p.designs
    assert [e["name"] for e in entries] == ["thing"]
    vs = entries[0]["versions"]
    assert [v["n"] for v in vs] == [2, 1]
    assert vs[1]["comment"] == "first"
    old = p.open("thing", version=1, show=False)
    assert volume(old) == pytest.approx(1000)
    now = p.open("thing", show=False)
    assert volume(now) == pytest.approx(2000)


def test_project_rejects_a_bad_name_and_folder(tmp_path):
    p = cc.Project(tmp_path / "proj")
    d = cc.Design("thing", show=False)
    with pytest.raises(Exception):
        p.save(d, "a/b")
    with pytest.raises(Exception):
        cc.Project(tmp_path / "none").designs


def test_pin_a_version(tmp_path):
    p = cc.Project(tmp_path / "proj")
    d = cc.Design("thing", show=False)
    d.param("w", "20 mm")
    d.box("B", "w", 10, 5)
    p.save(d, "thing")
    d.set(w="40 mm")
    p.save(d, "thing")
    top = cc.Design("top", show=False)
    top.insert_design(p.path_of("thing"))
    assert volume(top) == pytest.approx(2000)
    ref = top.references[0]["id"]
    top.pin_reference(ref, version=1)
    assert volume(top) == pytest.approx(1000)
    r = top.references[0]
    assert r["pinned"] and r["pinned_version"] == 1 and r["state"] == "pinned"
    top.pin_reference(ref, False)
    top.update_references(ref)
    assert volume(top) == pytest.approx(2000)


def _plate(name="plate", w=40):
    d = cc.Design(name, show=False)
    s = d.sketch("sk", "XY")
    s.rect_center((0, 0), w, 30)
    d.extrude("E", s, 8)
    return d


def test_a_project_dates_things_now_not_in_another_century(tmp_path):
    import time
    p = cc.Project(tmp_path)
    p.save(_plate(), "a")
    entry = p.designs[0]
    assert abs(entry["modified"] - time.time()) < 120, entry["modified"]
    assert abs(entry["versions"][0]["modified"] - time.time()) < 120


def test_rename_and_delete_take_the_versions_with_them(tmp_path):
    p = cc.Project(tmp_path)
    d = _plate()
    p.save(d, "a")
    p.save(d, "a")
    p.save(d, "b")
    p.rename("a", "c")
    assert sorted(x["name"] for x in p.designs) == ["b", "c"]
    assert [v["n"] for v in [x for x in p.designs if x["name"] == "c"][0]["versions"]] == [2, 1]
    with pytest.raises(cc.OpError, match="already"):
        p.rename("c", "b")
    with pytest.raises(cc.OpError, match="file name"):
        p.rename("c", "no/way")
    with pytest.raises(cc.OpError, match="no design"):
        p.rename("nope", "x")
    p.delete("c")
    assert [x["name"] for x in p.designs] == ["b"]
    assert not (tmp_path / ".versions" / "c").exists()
    with pytest.raises(cc.OpError, match="no design"):
        p.delete("c")


def test_promote_loses_nothing(tmp_path):
    p = cc.Project(tmp_path)
    d = _plate()
    p.save(d, "a")
    d.edit("E", distance="20 mm")
    p.save(d, "a")
    assert p.promote("a", 1) == 3
    assert [v["n"] for v in p.designs[0]["versions"]] == [3, 2, 1]
    assert p.open("a", show=False).volume() == pytest.approx(40 * 30 * 8)
    assert p.open("a", version=2, show=False).volume() == pytest.approx(40 * 30 * 20)
    with pytest.raises(cc.OpError, match="no version"):
        p.promote("a", 9)


def test_renaming_a_design_takes_what_uses_it_along(tmp_path):
    p = cc.Project(tmp_path)
    part = _plate("part")
    p.save(part, "part")
    (tmp_path / "sub").mkdir()
    a = cc.Design("assy", show=False)
    a.insert_design(str(tmp_path / "part.ccd"))
    p.save(a, "assy")
    b = cc.Design("nested", show=False)
    b.insert_design(str(tmp_path / "part.ccd"))
    b.save(str(tmp_path / "sub" / "nested.ccd"))
    changed = p.rename("part", "bracket")
    assert sorted(os.path.basename(c) for c in changed) == ["assy.ccd", "nested.ccd"]
    for path in (tmp_path / "assy.ccd", tmp_path / "sub" / "nested.ccd"):
        d = cc.open(str(path))
        assert [r["state"] for r in d.references] == ["current"], d.references
        assert d.references[0]["path"].endswith("bracket.ccd")
    # An old version keeps what it was saved with.
    assert p.open("assy", version=1, show=False).references[0]["path"].endswith("part.ccd")


def test_relinking_an_open_design_is_one_undo_step(tmp_path):
    import shutil
    _plate("part").save(str(tmp_path / "part.ccd"))
    a = cc.Design("assy", show=False)
    a.insert_design(str(tmp_path / "part.ccd"))
    a.save(str(tmp_path / "assy.ccd"))
    shutil.move(str(tmp_path / "part.ccd"), str(tmp_path / "moved.ccd"))
    assert a.references[0]["state"] == "missing"
    assert a._doc.relink_references(str(tmp_path / "part.ccd"), str(tmp_path / "moved.ccd")) == 1
    assert a.references[0]["state"] == "current"
    a.undo()
    assert a.references[0]["state"] == "missing"


# rebuild when i open the file"), and what's there is what a rebuild gives: the same bodies, names and records; a feature
# added after it builds on it as it would on the rebuilt one; an edit of an earlier feature builds the history then.
import os
import tempfile

import cleancad as cc


def model(d):
    d.param("w", "60 mm")
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), "w", 40)
    s.circle((15, 0), d="8 mm")
    d.extrude("Plate", s, 10)
    top = d.faces().normal("+Z").max("Z").first
    k = d.sketch("bosses", top)
    k.circle(k.to_sketch((-15, 10, 10)), d="6 mm")
    d.extrude("Boss", k, 6, op="join")
    d.fillet("Round", d.edges().parallel("Z"), "3 mm")
    d.rectangular_pattern("Row", "X", 2, "12 mm", features=["Boss"])
    d.plane("Mid", base="YZ", offset=0)
    d.mirror("Twin", "XZ", features=["Boss"])
    d.chamfer("Edge", d.edges().normal("+Z").max("Z"), "0.5 mm")


def snapshot(d):
    bodies = sorted((b["id"], b["name"], round(b["volume"], 4), b["faces"], b["edges"]) for b in d.bodies)
    names = {}
    for b in d.bodies:
        names[b["id"]] = [f.get("names") for f in d.topology(b["id"])["faces"]]
    tl = [(r["name"], r["status"], r["messages"]) for r in d.info()["timeline"]]
    return bodies, names, tl


def test_opened_it_builds_nothing_and_is_what_a_rebuild_gives():
    d = cc.Design("kept", show=False)
    model(d)
    before = snapshot(d)
    path = os.path.join(tempfile.mkdtemp(), "kept.ccd")
    d.save(path)
    o = cc.open(path)
    info = o.info()
    assert info["built"] == 0, info["built"]   # (nothing built: started from the file's state)
    assert snapshot(o) == before

    # A feature added after builds on it as on the rebuilt one.
    a = o.fillet("More", o.edges().parallel("X").min("Z"), "0.3 mm")
    b = d.fillet("More", d.edges().parallel("X").min("Z"), "0.3 mm")
    assert a.status == b.status == "ok", (a, b)
    assert snapshot(o) == snapshot(d)


def test_a_feature_previewed_then_added_after_opening_builds_only_itself():
    
    # cache, and the rebuild, finding the last feature there, stopped looking for the file's state and started from nothing.
    d = cc.Design("kept preview", show=False)
    model(d)
    path = os.path.join(tempfile.mkdtemp(), "kept_preview.ccd")
    d.save(path)
    o = cc.open(path)
    assert o.info()["built"] == 0
    edges = o.edges().parallel("X").min("Z")
    o.fillet("More", edges, "0.3 mm", preview=True)
    a = o.fillet("More", edges, "0.3 mm")
    info = o.info()
    assert info["built"] == 0, info["built"]   # (the fillet itself from the preview's build, nothing before it)
    assert a.status == "ok", a
    d.fillet("More", d.edges().parallel("X").min("Z"), "0.3 mm")
    assert snapshot(o) == snapshot(d)


def test_an_earlier_feature_edited_after_opening_builds_its_history():
    d = cc.Design("kept edit", show=False)
    model(d)
    path = os.path.join(tempfile.mkdtemp(), "kept_edit.ccd")
    d.save(path)
    o = cc.open(path)
    assert o.info()["built"] == 0
    r1 = o.edit("Boss", distance="9 mm")
    r2 = d.edit("Boss", distance="9 mm")
    assert r1.status == r2.status, (r1, r2)
    assert snapshot(o) == snapshot(d)
    # And a sketch drawn on a face from before the end binds to it (references against the state there).
    face = o.faces().normal("+Z").max("Z").first
    s = o.sketch("late", face)
    s.circle(s.to_sketch(face), d="3 mm")
    assert o.extrude("Pin", s, 2, op="join").status == "ok"


def test_a_changed_parameter_after_opening_rebuilds_what_it_changes():
    d = cc.Design("kept param", show=False)
    model(d)
    path = os.path.join(tempfile.mkdtemp(), "kept_param.ccd")
    d.save(path)
    o = cc.open(path)
    o.set(w="70 mm")
    d.set(w="70 mm")
    assert snapshot(o) == snapshot(d)


def test_what_builds_on_the_kept_tools_and_bodies_after_opening():
    # A pattern of an earlier feature copies its tool (kept in the state), a projection reads the bodies and their names.
    d = cc.Design("kept tools", show=False)
    model(d)
    path = os.path.join(tempfile.mkdtemp(), "kept_tools.ccd")
    d.save(path)
    o = cc.open(path)
    assert o.info()["built"] == 0
    for x in (o, d):
        x.rectangular_pattern("Col", "Y", 2, "-14 mm", features=["Boss"])
        s = x.sketch("shadow", "XY")
        s.project(x.bodies[0]["id"], outline=True)
    assert [r for r in o.info()["timeline"] if r["name"] == "Col"][0]["status"] == "ok"
    assert snapshot(o) == snapshot(d)
    assert len(o.sketch_of("shadow").curves) == len(d.sketch_of("shadow").curves) > 0


def test_an_assembly_opened_builds_nothing_and_still_moves():
    # An assembly keeps its built state as a part does: its inserted parts' bodies, their names and facts, so opening it
    
    folder = tempfile.mkdtemp()
    p = cc.Design("plate part", show=False)
    model(p)
    p.save(os.path.join(folder, "plate.ccd"))
    q = cc.Design("pin part", show=False)
    s = q.sketch("c", "XY")
    s.circle((0, 0), d="6 mm")
    q.extrude("Pin", s, 20)
    q.save(os.path.join(folder, "pin.ccd"))
    a = cc.Design("rig", kind="assembly", show=False)
    base = a.insert_design(os.path.join(folder, "plate.ccd"), grounded=True)
    pin = a.insert_design(os.path.join(folder, "pin.ccd"), transform=(15, 0, 10))
    a.joint("Turn", "revolute", a=a.origin(point=(15, 0, 10)), b=pin, angle="30 deg")
    a.plane("Mid", base="XY", offset="5 mm")
    a.drive("Turn", 45)
    before = snapshot(a)
    where = {o["path"]: [round(x, 6) for x in o["transform"]] for o in a.assembly()["occurrences"]}
    path = os.path.join(folder, "rig.cca")
    a.save(path)
    o = cc.open(path)
    info = o.info()
    assert info["built"] == 0, info["built"]
    assert snapshot(o) == before
    assert {x["path"]: [round(v, 6) for v in x["transform"]] for x in o.assembly()["occurrences"]} == where
    # It drives as it did, and takes another part.
    assert o.drive("Turn", 90)["ok"] and a.drive("Turn", 90)["ok"]
    assert {x["path"]: [round(v, 6) for v in x["transform"]] for x in o.assembly()["occurrences"]} ==         {x["path"]: [round(v, 6) for v in x["transform"]] for x in a.assembly()["occurrences"]}
    o.insert_design(os.path.join(folder, "pin.ccd"), transform=(-15, 0, 10))
    assert len(o.occurrences) == len(a.occurrences) + 1 and o.bodies == a.bodies   # (the same part: one more occurrence)


def test_a_design_with_a_mesh_body_keeps_it_too():
    # A scan (a mesh body: triangles, no surfaces) is kept with its triangles, so a design or an assembly holding one opens
    
    folder = tempfile.mkdtemp()
    src = cc.Design("solid", show=False)
    s = src.sketch("c", "XY")
    s.circle((0, 0), d="30 mm")
    src.extrude("Disc", s, 8)
    stl = os.path.join(folder, "scan.stl")
    src.export(stl, deflection=0.05)
    d = cc.Design("with scan", show=False)
    d.import_file(stl)
    k = d.sketch("b", "XY")
    k.rect_center((40, 0), 20, 10)
    d.extrude("Block", k, 5)
    before = snapshot(d)
    path = os.path.join(folder, "with_scan.ccd")
    d.save(path)
    o = cc.open(path)
    assert o.info()["built"] == 0
    assert snapshot(o) == before
    assert o.mesh_info(o.bodies[0]["id"])["triangles"] == d.mesh_info(d.bodies[0]["id"])["triangles"]

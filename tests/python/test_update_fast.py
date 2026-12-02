# Update takes what a changed part's file already holds (its built bodies, names and colours: Project.cpp prepareExternal), and
# nothing else: no feature of the part is built, nothing else in the assembly is built, the bodies that didn't change keep their
# very shapes (BaseFeature.cpp storedShape) so nothing is meshed again but what changed, and a sub-assembly under it is brought


# 2,586 bodies meshed, saved, then every body read from its blob and meshed again in the top level.
import json
import os
import tempfile
import time
import zipfile

import cleancad as cc


def built():
    return cc._native.features_built_ever()


def meshed():
    return cc._native.meshes_made_ever()


def part(folder, name="plate", w=60, fillet=None):
    p = cc.Design(name, show=False)
    s = p.sketch("s", "XY")
    s.rect_center((0, 0), w, 40)
    p.extrude("Plate", s, 10)
    if fillet:
        p.fillet("Round", p.edges().parallel("Z"), fillet)
    s2 = p.sketch("s2", "XY")
    s2.circle((w, 0), d="8 mm")   # (a second body: a part of several)
    p.extrude("Peg", s2, 12)
    _ = p.bodies
    path = os.path.join(folder, name + ".ccd")
    p.save(path)
    return p, path


def block(folder, name="block"):
    b = cc.Design(name, show=False)
    s = b.sketch("s", "XY")
    s.rect((0, 0), (10, 10))
    b.extrude("Block", s, 10)
    _ = b.bodies
    path = os.path.join(folder, name + ".ccd")
    b.save(path)
    return path


def assembly(folder, name, inserts, flexible=()):
    a = cc.Design(name, kind="assembly", show=False)
    a._doc.set_tessellate(True)   # (meshed as it's built, as a window's design is: what an update meshes again is counted)
    for i, path in enumerate(inserts):
        a.insert_design(path, transform=(0, 80 * i, 0), grounded=True, flexible=path in flexible)
    _ = a.bodies
    out = os.path.join(folder, name + ".cca")
    a.save(out)
    return a, out


def face_colours(d):
    """The face colours the inserted designs brought (each stored body's "faces")."""
    out = []
    for f in d._definition()["features"]:
        if f["type"] == "external_design":
            for b in f["data"].get("bodies", []):
                out += [x["color"] for x in b.get("faces", [])]
    return out


def states(d):
    return {r["name"]: r["state"] for r in d.references}


def recolour(path):
    p = cc.open(path, show=False)
    f = p.faces(p.bodies[0]["id"]).normal("+Z").max("Z").first
    p.appearance(f, "#d02020")
    _ = p.bodies
    p.save(path)


def test_a_colour_change_is_a_colour_swap(tmp_path):
    folder = str(tmp_path)
    _, plate = part(folder)
    others = [block(folder, "block%d" % i) for i in range(6)]
    a, _ = assembly(folder, "asm", [plate] + others)
    recolour(plate)
    assert states(a)["plate"] == "out_of_date"
    n, m = built(), meshed()
    t0 = time.time()
    r = a.update_references()
    took = time.time() - t0
    info = a.info()
    assert r["updated"] == ["plate"], r
    # The insert's own feature reads its stored bodies again (1); nothing of the part is built, nor any other insert.
    assert built() - n == 1, built() - n
    assert info["carried"] == 6, info["carried"]
    assert meshed() - m == 0, "a colour change meshed %d bodies" % (meshed() - m)
    assert took < 1.0, took
    assert "#d02020" in face_colours(a), face_colours(a)
    assert states(a)["plate"] == "current"


def test_a_fillet_change_meshes_only_what_changed(tmp_path):
    folder = str(tmp_path)
    p, plate = part(folder, fillet="2 mm")
    others = [block(folder, "block%d" % i) for i in range(4)]
    a, _ = assembly(folder, "asm", [plate] + others)
    vol0 = sum(b["volume"] for b in a.bodies)
    p.edit("Round", radius="4 mm")
    _ = p.bodies
    p.save(plate)
    n, m = built(), meshed()
    t0 = time.time()
    r = a.update_references()
    took = time.time() - t0
    assert r["updated"] == ["plate"], r
    assert built() - n == 1, built() - n
    assert meshed() - m == 1, "%d bodies meshed (the plate alone changed shape)" % (meshed() - m)
    assert took < 1.0, took
    assert sum(b["volume"] for b in a.bodies) < vol0 - 1
    # Its faces keep their names: a fillet face is found by name as before.
    assert states(a)["plate"] == "current"


def test_three_levels_skipping_the_middle(tmp_path):
    folder = str(tmp_path)
    _, plate = part(folder)
    sub, sub_path = assembly(folder, "sub", [plate, block(folder)])
    top, top_path = assembly(folder, "top", [sub_path, block(folder, "block2")])
    recolour(plate)
    # The top says it's out of date through the sub-assembly, which nobody opened.
    assert states(top)["sub"] == "out_of_date", top.references
    n, m = built(), meshed()
    r = top.update_references()
    assert r["updated"] == ["sub"], r
    levels = {l["name"]: l for l in r["levels"]}
    assert levels["sub"]["updated"] == ["plate"] and levels["sub"]["saved"], r["levels"]
    # Nothing of the plate built; in the sub-assembly its insert (1) and in the top the sub's (1).
    assert built() - n == 2, built() - n
    assert meshed() - m == 0, meshed() - m
    # The sub-assembly's own file is current now: opened, it builds nothing and says nothing's out of date.
    n = built()
    again = cc.open(sub_path, show=False)
    assert states(again) == {"plate": "current", "block": "current"}, again.references
    _ = again.bodies
    assert built() == n, "the saved sub-assembly was built on open"
    assert "#d02020" in face_colours(again)
    assert states(top)["sub"] == "current"


def test_updating_the_middle_first_then_the_top(tmp_path):
    folder = str(tmp_path)
    _, plate = part(folder)
    sub, sub_path = assembly(folder, "sub", [plate])
    top, _ = assembly(folder, "top", [sub_path])
    recolour(plate)
    sub.update_references()
    sub.save(sub_path)
    assert states(top)["sub"] == "out_of_date"
    n = built()
    r = top.update_references()
    assert r["updated"] == ["sub"] and built() - n == 1, (r, built() - n)


def test_a_rigid_and_a_flexible_sub_assembly(tmp_path):
    folder = str(tmp_path)
    _, plate = part(folder)
    _, rigid = assembly(folder, "rigid", [plate, block(folder)])
    _, flex = assembly(folder, "flex", [plate, block(folder, "block2")])
    top, _ = assembly(folder, "top", [rigid, flex], flexible=(flex,))
    recolour(plate)
    r = top.update_references()
    names = sorted(r["updated"])
    assert "rigid" in names and "plate" in names, r   # (the flexible one's plate is this design's own)
    # Both sub-assemblies' own files are current: the flexible one's too, though the top took its plate straight from the part.
    for path in (rigid, flex):
        d = cc.open(path, show=False)
        assert set(states(d).values()) == {"current"}, (path, d.references)
    assert set(states(top).values()) == {"current"}, top.references
    levels = {l["name"]: l for l in r["levels"]}
    assert levels["flex"]["saved"] and levels["rigid"]["saved"], r["levels"]


def test_a_pinned_sub_assembly_is_left_alone(tmp_path):
    folder = str(tmp_path)
    _, plate = part(folder)
    _, sub_path = assembly(folder, "sub", [plate])
    top, _ = assembly(folder, "top", [sub_path, block(folder)])
    top.pin_reference("sub")
    before = os.path.getmtime(sub_path)
    recolour(plate)
    r = top.update_references()
    assert r["updated"] == [], r
    assert states(top)["sub"] == "pinned"
    assert os.path.getmtime(sub_path) == before, "a pinned sub-assembly's file was written"


def strip_built(path):
    """The file as one saved before built state existed: design.json alone."""
    with zipfile.ZipFile(path) as z:
        design = z.read("design.json")
    with zipfile.ZipFile(path, "w") as z:
        z.writestr("design.json", design)


def test_a_source_without_built_state_is_built_once_and_said(tmp_path):
    folder = str(tmp_path)
    p, plate = part(folder)
    a, _ = assembly(folder, "asm", [plate, block(folder)])
    p.edit("Plate", distance="14 mm")
    _ = p.bodies
    p.save(plate)
    strip_built(plate)
    n = built()
    r = a.update_references()
    assert r["updated"] == ["plate"], r
    assert r.get("built_sources") == ["plate"], r   # (said: it had to be built)
    assert built() - n > 1   # (its features, once)
    assert any(abs((b["bbox"][1][2] - b["bbox"][0][2]) - 14) < 1e-6 for b in a.bodies)


def test_the_sub_assembly_is_handed_up_in_memory(tmp_path):
    # The sub-assembly brought up to date is saved in the background (Document::saveInBackground: written to a temporary file
    # and renamed over it, so a crash mid-write leaves the old file whole); its built bodies go up to the top in memory, and the
    # top's op carries only the bodies that changed ("bodies_patch"), not the sub-assembly's every body.
    folder = str(tmp_path)
    _, plate = part(folder)
    blocks = [block(folder, "block%d" % i) for i in range(5)]
    sub, sub_path = assembly(folder, "sub", [plate] + blocks)
    top, top_path = assembly(folder, "top", [sub_path, block(folder, "other")])
    recolour(plate)
    r = top.update_references()
    assert r["updated"] == ["sub"], r
    assert r["in_memory"] == ["sub"], r          # (not read back from its file)
    assert r["patched"].get("sub") == 1, r       # (one body of the sub-assembly's seven sent to the top)
    assert "#d02020" in face_colours(top)
    # Whatever asks meanwhile is answered as the file will be: current, nothing to wait for.
    assert states(top)["sub"] == "current", top.references
    cc._native.wait_for_writes()
    assert cc._native.pending_writes() == 0
    assert not [f for f in os.listdir(folder) if ".tmp" in f], os.listdir(folder)
    n = built()
    again = cc.open(sub_path, show=False)
    assert set(states(again).values()) == {"current"}, again.references
    _ = again.bodies
    assert built() == n, "the background-written sub-assembly was built on open"
    assert "#d02020" in face_colours(again)
    # A second change goes the same way, the file written last time read back as the starting point.
    p = cc.open(plate, show=False)
    p.appearance(p.faces(p.bodies[0]["id"]).normal("-Z").min("Z").first, "#20d020")
    _ = p.bodies
    p.save(plate)
    r = top.update_references()
    assert r["updated"] == ["sub"] and r["in_memory"] == ["sub"], r
    assert "#20d020" in face_colours(top)
    cc._native.wait_for_writes()
    assert "#20d020" in face_colours(cc.open(sub_path, show=False))


def test_opening_a_file_being_written_waits_for_it(tmp_path):
    # Read right after the update (open, insert, derive): the background write is waited for, never half read.
    folder = str(tmp_path)
    _, plate = part(folder)
    _, sub_path = assembly(folder, "sub", [plate, block(folder)])
    top, _ = assembly(folder, "top", [sub_path])
    recolour(plate)
    top.update_references()
    other = cc.Design("other", kind="assembly", show=False)
    other.insert_design(sub_path, grounded=True)   # (at once: the write may still be going)
    assert "#d02020" in face_colours(other)
    assert set(states(other).values()) == {"current"}, other.references


def test_bodies_patch_as_journaled(tmp_path):
    # The op as the journal has it (and a recovery replays it): only [index, body] of what changed, the rest kept; undone whole.
    folder = str(tmp_path)
    _, plate = part(folder)
    a, _ = assembly(folder, "asm", [plate])
    f = next(x for x in a._definition()["features"] if x["type"] == "external_design")
    before = f["data"]["bodies"]
    assert len(before) == 2
    changed = json.loads(json.dumps(before[1]))
    changed["name"] = before[1]["name"]
    changed["color"] = "#123456"
    a._op("feature.edit", feature=f["id"], data={"bodies_patch": [[1, changed]]})
    after = next(x for x in a._definition()["features"] if x["id"] == f["id"])["data"]["bodies"]
    assert after[0] == before[0] and after[1]["color"] == "#123456", after[1].get("color")
    for bad in ([[5, changed]], [[1]], "x"):
        try:
            a._op("feature.edit", feature=f["id"], data={"bodies_patch": bad})
            assert False, bad
        except cc.OpError:
            pass
    a.undo()
    again = next(x for x in a._definition()["features"] if x["id"] == f["id"])["data"]["bodies"]
    assert again == before


def test_a_design_no_window_shows_meshes_on_demand(tmp_path):
    
    # a d.info()); what wants meshes (a zonal section's zones, contact sets, a selection set's mesh indices) makes them then.
    folder = str(tmp_path)
    _, plate = part(folder)
    a, path = assembly(folder, "asm", [plate, block(folder)])
    m = meshed()
    d = cc.open(path, show=False)
    d.info()
    _ = d.bodies
    assert meshed() == m, "a headless open meshed %d bodies" % (meshed() - m)
    sid = d.section("S", ["XZ", "YZ"], offset=[0, 0], zones=["++"])
    zones = d.section_zones(sid)
    assert zones and meshed() > m, (zones, meshed() - m)
    n = meshed()
    d.section_zones(sid)
    assert meshed() == n   # (kept on the result: asked again, nothing made)

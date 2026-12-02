# A reference's version is its design's definition (Project.cpp fileVersion): a part saved again with nothing changed (the

# Update All rebuilt all of Mounts, which derives from it, for nothing. A reference from before (its version the file's bytes)
# that no longer matches is updated without a rebuild when what it brings is what it holds.
import json
import os
import tempfile

import cleancad as cc


def part(folder):
    p = cc.Design("bar", show=False)
    s = p.sketch("s", "XY")
    s.rect_center((0, 0), 40, 10)
    p.extrude("Bar", s, 5)
    path = os.path.join(folder, "bar.ccd")
    p.save(path)
    return p, path


def test_a_part_saved_again_unchanged_leaves_its_users_current():
    folder = tempfile.mkdtemp()
    p, path = part(folder)
    a = cc.Design("user", show=False)
    a.derive(path, bodies=["Body1"])
    s = a.sketch("more", "XY")
    s.circle((40, 0), d="6 mm")
    a.extrude("Peg", s, 8)
    assert [r["state"] for r in a.references] == ["current"]
    again = cc.open(path)
    again.bodies
    again.save(path)   # (nothing changed)
    assert [r["state"] for r in a.references] == ["current"], a.references
    # Changed, it's out of date as ever, and Update brings it.
    again.edit("Bar", distance="7 mm")
    again.bodies
    again.save(path)
    assert [r["state"] for r in a.references] == ["out_of_date"], a.references
    a.update_references()
    assert [r["state"] for r in a.references] == ["current"]
    assert any(abs(b["bbox"][1][2] - b["bbox"][0][2] - 7) < 1e-6 for b in a.bodies)


def test_an_older_reference_that_brings_the_same_updates_without_a_rebuild():
    folder = tempfile.mkdtemp()
    p, path = part(folder)
    a = cc.Design("older user", show=False)
    a.derive(path, bodies=["Body1"])
    s = a.sketch("more", "XY")
    s.circle((40, 0), d="6 mm")
    a.extrude("Peg", s, 8)
    a.bodies
    # As references were before: the version the file's bytes then (not these bytes).
    fid = [f for f in json.loads(a._doc.definition_json())["features"] if f["type"] == "derive"][0]["id"]
    a._doc.apply("feature.edit", json.dumps({"feature": fid, "data": {"version": "0123456789abcdef"}}))
    a.bodies
    assert [r["state"] for r in a.references] == ["out_of_date"]
    before = a.info()
    a.update_references()
    after = a.info()
    assert [r["state"] for r in a.references] == ["current"], a.references
    assert after["built"] == 0, after["built"]   # (nothing rebuilt: the feature as it was)
    assert [f["data"] for f in json.loads(a._doc.definition_json())["features"] if f["id"] == fid][0]["version"] == "0123456789abcdef"
    assert sorted(round(b["volume"], 6) for b in after["bodies"]) == sorted(round(b["volume"], 6) for b in before["bodies"])


def test_update_all_clears_an_older_reference_under_a_part():
    
    # saved again unchanged. Update All found Straps the same and noted it, but in Mounts unsaved, so the assembly still said
    # Mounts was out of date under it, every time.
    folder = tempfile.mkdtemp()
    p, path = part(folder)
    a = cc.Design("mounts", show=False)
    a.derive(path, bodies=["Body1"])
    s = a.sketch("more", "XY")
    s.circle((40, 0), d="6 mm")
    a.extrude("Peg", s, 8)
    a.bodies
    fid = [f for f in json.loads(a._doc.definition_json())["features"] if f["type"] == "derive"][0]["id"]
    a._doc.apply("feature.edit", json.dumps({"feature": fid, "data": {"version": "0123456789abcdef"}}))
    a.bodies
    mounts = os.path.join(folder, "mounts.ccd")
    a.save(mounts)
    asm = cc.Design("rig", kind="assembly", show=False)
    asm.insert_design(mounts)
    asm.bodies
    assert [r["state"] for r in asm.references] == ["out_of_date"], asm.references
    asm.update_references()
    asm.bodies
    assert [r["state"] for r in asm.references] == ["current"], asm.references
    assert [r["state"] for r in cc.open(mounts).references] == ["current"]
    asm.update_references()   # (again: nothing to do, nothing saved)
    assert [r["state"] for r in asm.references] == ["current"], asm.references

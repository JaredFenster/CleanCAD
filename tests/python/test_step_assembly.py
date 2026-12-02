# A STEP's product tree, kept (import_file(as_assembly=True)): a component per product, an occurrence per instance, a product
# used several times one component placed again. Into a part its parts' bodies are base features in their components; into an
# assembly (.cca, no bodies of its own) each part is written as a part file beside it and inserted. export(as_assembly=True)
# writes a design's components as products, so a design goes out and back.
import os

import pytest

import cleancad as cc


def box(d, s_name, w, h, t):
    s = d.sketch(s_name, "XY")
    s.rect((0, 0), (w, h))
    d.extrude(s_name + " E", s, t)


def rig():
    """Rig: a base plate in the root; Bracket placed twice; Wheelset (a sub-assembly) holding Wheel twice, itself placed twice."""
    d = cc.Design("Rig", show=False)
    box(d, "Base", 100, 60, 4)
    br = d.component("Bracket", transform=(10, 10, 4))
    box(d, "B", 10, 20, 15)
    d.appearance(d.bodies[-1]["id"], "#c03030")
    d.activate()
    d.occurrence(br, transform={"x": 80, "y": 10, "z": 4, "rz": 90}, name="Bracket:2")
    ws = d.component("Wheelset", transform=(30, 40, 4))
    wh = d.component("Wheel", parent=ws.component, transform=(0, 0, 0))
    s = d.sketch("W", "XY")
    s.circle((0, 0), r=5)
    d.extrude("W E", s, 3)
    d.activate()
    d.occurrence(wh, parent=ws, transform=(20, 0, 0), name="Wheel:2")
    d.occurrence(ws, transform=(30, 10, 4), name="Wheelset:2")
    assert not d.errors
    return d


def world(d):
    """(occurrence name, its world transform) for every placement."""
    return [(o["name"], o["transform"]) for o in d.occurrences]


def same_places(got, want):
    """Every placement of `want` is in `got` (by name, where it is in the world)."""
    left = list(got)
    for name, t in want:
        hit = [g for g in left if g[0] == name and all(abs(a - b) < 1e-6 for a, b in zip(g[1], t))]
        assert hit, (name, t, [g for g in got if g[0] == name])
        left.remove(hit[0])


def test_a_design_out_as_a_step_assembly_and_back_into_a_part(tmp_path):
    d = rig()
    step = str(tmp_path / "rig.step")
    d.export(step, as_assembly=True)
    e = cc.Design("Back", show=False)
    g0 = e._doc.generation
    r = e.import_file(step, as_assembly=True)
    names = sorted(c["name"] for c in e.components if c["id"])
    # Rig (the file's top product), its own bodies as a part, Bracket, Wheelset, Wheel: each once.
    assert names == sorted(["Rig", "Rig bodies", "Bracket", "Wheelset", "Wheel"]), names
    assert r["products"] == 5
    # Shared geometry: one Wheel component, four placements of it (two in each Wheelset).
    wheel = [c for c in e.components if c["name"] == "Wheel"][0]
    assert len(wheel["occurrences"]) == 4, wheel
    # Everything where it was: each occurrence's world placement as in the design it came from (under Rig, at the origin).
    same_places(world(e), world(d))
    # Bodies once per product, and the volume placed: as before.
    assert len(e.bodies) == len(d.bodies)
    assert abs(e.mass_properties()["volume"] - d.mass_properties()["volume"]) < 1e-3
    assert "#c03030" in {b.get("color") for b in e.bodies}
    # One undo step.
    e.undo()
    assert [c for c in e.components if c["id"]] == []
    assert e._doc.generation > g0


def test_a_step_assembly_into_an_assembly_writes_a_part_file_per_product(tmp_path):
    d = rig()
    step = str(tmp_path / "rig.step")
    d.export(step, as_assembly=True)
    a = cc.Design("Asm", kind="assembly", show=False)
    with pytest.raises(cc.OpError, match="save it first"):
        a.import_file(step, as_assembly=True)
    a.save(str(tmp_path / "Asm.cca"))
    r = a.import_file(step, as_assembly=True, grounded=True)
    files = sorted(os.path.basename(f) for f in r["files"])
    assert files == ["Bracket.ccd", "Rig bodies.ccd", "Wheel.ccd"], files
    for f in r["files"]:
        assert os.path.exists(f)
    # Each part file inserted once, its other instances occurrences of that insert.
    refs = sorted(x["name"] for x in a.references)
    assert len(refs) == 3, refs
    same_places(world(a), world(d))
    assert abs(a.mass_properties()["volume"] - d.mass_properties()["volume"]) < 1e-3
    top = [o for o in a.occurrences if o["path"] == r["path"]][0]
    assert top["grounded"]
    # A second import doesn't overwrite the first's files.
    r2 = a.import_file(step, as_assembly=True, folder=str(tmp_path / "again"))
    assert all(os.path.dirname(f).endswith("again") for f in r2["files"])





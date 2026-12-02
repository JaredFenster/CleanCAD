"""Parts and assemblies: a part (.ccd) can do anything, assembling included; an assembly (.cca) only assembles."""
import json
import os

import pytest

import cleancad as cc


def make_part(folder, name="Plate", w=40):
    p = cc.Design(name)
    s = p.sketch("sk", "XY")
    s.rect_center((0, 0), w, 20)
    p.extrude("E", s, 5)
    path = os.path.join(folder, name + ".ccd")
    p.save(path)
    return path


def refuses(fn, *words):
    with pytest.raises(ValueError) as e:
        fn()
    text = str(e.value)
    assert "only assembles" in text or "component of its own" in text, text
    for w in words:
        assert w in text, text
    return text


def test_a_new_design_is_a_part_and_an_assembly_says_so(tmp_path):
    d = cc.Design("P")
    assert d.kind == "part" and not d.is_assembly and d.extension == ".ccd"
    a = cc.Design("A", kind="assembly")
    assert a.kind == "assembly" and a.is_assembly and a.extension == ".cca"
    with pytest.raises(ValueError):
        cc.Design("X", kind="drawing")


def test_an_assembly_places_joins_and_moves(tmp_path):
    part = make_part(str(tmp_path))
    a = cc.Design("Box", kind="assembly")
    q1 = a.insert_design(part, grounded=True)
    q2 = a.insert_design(part, transform=(0, 0, 30))
    assert len(a.occurrences) == 2
    a.plane("Mid", base="XY", offset=15)
    a.joint_origin("JO", a.faces(occurrence=q1).normal("+Z").max("Z").first)
    a.joint("Slide", "slider", a=q1, b=q2, axis="z")
    a.drive("Slide", 12)
    a.standard_part("Bolt", "hex_bolt", "M6", length=20)   # a component of its own, as Toolbox's
    a.move_occurrence(q2, x=5)
    a.appearance(a.bodies[0]["id"], "#c9a44c")   # how it looks here is the assembly's to say
    assert not a.errors, a.errors
    kinds = {t[1] for t in a.timeline()}
    assert {"external_design", "joint", "joint_origin", "plane", "standard_part"} <= kinds, kinds


def test_an_assembly_refuses_what_models(tmp_path):
    part = make_part(str(tmp_path))
    a = cc.Design("Box", kind="assembly")
    q = a.insert_design(part, grounded=True)
    body = a.bodies[0]["id"]
    refuses(lambda: a.sketch("sk", "XY", reference=False), "Sketch", "part")   # (a reference sketch it takes: to lay parts out by)
    refuses(lambda: a.cylinder("C", diameter=8, height=25))
    refuses(lambda: a.fillet("F", a.edges(occurrence=q).parallel("Z"), "1 mm"), "Fillet")
    refuses(lambda: a.move_body("M", [body], x=5))
    refuses(lambda: a.standard_part("Bolt", "hex_bolt", "M6", length=20, op="new"))
    refuses(lambda: a.material([body], "Steel"), "material")
    refuses(lambda: a.flatten())
    # Nothing it refused left a trace.
    assert [t[1] for t in a.timeline()] == ["external_design"]
    # And a component in it is only somewhere to put what's inserted.
    sub = a.component("Sub")
    refuses(lambda: a.cylinder("C", diameter=8, height=25))
    a.insert_design(part, parent=sub.component)
    a.activate()
    assert not a.errors


def test_a_part_can_do_all_of_it(tmp_path):
    part = make_part(str(tmp_path))
    d = cc.Design("Everything")
    s = d.sketch("sk", "XY")
    s.circle((0, 0), d="10 mm")
    d.extrude("Boss", s, 8)
    q1 = d.insert_design(part, grounded=True)
    q2 = d.insert_design(part, transform=(0, 0, 30))
    d.joint("Slide", "slider", a=q1, b=q2, axis="z")
    d.drive("Slide", 5)
    assert not d.errors, d.errors


def test_files_say_which_they_are(tmp_path):
    part = make_part(str(tmp_path))
    a = cc.Design("Box", kind="assembly")
    a.insert_design(part, grounded=True)
    with pytest.raises(ValueError, match=r"\.cca"):
        a.save(os.path.join(str(tmp_path), "Box.ccd"))
    path = os.path.join(str(tmp_path), "Box.cca")
    a.save(path)
    b = cc.open(path)
    assert b.kind == "assembly"
    refuses(lambda: b.sketch("sk", "XY", reference=False))
    p = cc.open(part)
    assert p.kind == "part"
    with pytest.raises(ValueError, match=r"\.ccd"):
        p.save(os.path.join(str(tmp_path), "Plate.cca"))
    # A part takes an assembly in whole, as a sub-assembly.
    top = cc.Design("Top")
    top.insert_design(path)
    assert not top.errors and top.references and top.references[0]["state"] == "current"
    # An assembly takes one too.
    top2 = cc.Design("Top2", kind="assembly")
    top2.insert_design(path, grounded=True)
    assert not top2.errors


def test_a_project_holds_both(tmp_path):
    folder = str(tmp_path / "proj")
    pr = cc.Project(folder)
    part = cc.Design("Plate")
    s = part.sketch("sk", "XY")
    s.rect_center((0, 0), 40, 20)
    part.extrude("E", s, 5)
    assert pr.save(part, "Plate") == 1
    a = cc.Design("Box", kind="assembly")
    a.insert_design(pr.path_of("Plate"), grounded=True)
    assert pr.save(a, "Box") == 1
    assert pr.save(a, "Box") == 2
    kinds = {x["name"]: (x["kind"], os.path.splitext(x["path"])[1], len(x["versions"])) for x in pr.designs}
    assert kinds == {"Plate": ("part", ".ccd", 1), "Box": ("assembly", ".cca", 2)}, kinds
    assert pr.path_of("Box").endswith("Box.cca")
    assert pr.path_of("Box", 1).endswith("v1.cca")
    assert pr.open("Box", 1, show=False).kind == "assembly"
    # One name, one design.
    with pytest.raises(ValueError, match="already"):
        pr.save(part, "Box")
    with pytest.raises(ValueError, match="already"):
        pr.save(a, "Plate")
    # Rename, promote and delete find the assembly's file.
    pr.rename("Box", "Crate")
    assert os.path.exists(os.path.join(folder, "Crate.cca"))
    assert pr.promote("Crate", 1) == 3
    pr.delete("Crate")
    assert [x["name"] for x in pr.designs] == ["Plate"]


def test_an_assembly_edits_its_parts_in_their_own_files(tmp_path):
    part = make_part(str(tmp_path), w=40)
    a = cc.Design("Box", kind="assembly")
    a.insert_design(part, grounded=True)
    v0 = a.bodies[0]["volume"]
    p = cc.open(part, show=False)
    assert p.kind == "part"
    p.edit("E", distance=10)
    p.save(part)
    a.update_references()
    assert a.bodies[0]["volume"] == pytest.approx(2 * v0, rel=1e-6)


def test_an_inserted_part_looks_as_it_does_in_its_file(tmp_path):
    """Appearances show in an assembly: a body's colour, a face's, and a material's colour come with the part."""
    p = cc.Design("Look", show=False)
    s = p.sketch("sk", "XY")
    s.rect_center((0, 0), 20, 10)
    p.extrude("E", s, 5)
    p.extrude("E2", s, 5)   # (a second body, for the material)
    p.appearance("Body1", "#c9a44c", name="Brass")
    top = p.faces("Body1").normal("+Z").first
    p.appearance(top, "#a3262a")
    p.material("Body2", "Copper")
    path = str(tmp_path / "look.ccd")
    p.save(path)
    a = cc.Design("Box", kind="assembly", show=False)
    a.insert_design(path)
    looks = {b["name"]: b["display_color"] for b in a.bodies}
    assert looks.get("Body1") == "#c9a44c", looks
    assert looks.get("Body2"), looks
    data = [f for f in json.loads(a._doc.definition_json())["features"] if f["type"] == "external_design"][0]["data"]
    body1 = [b for b in data["bodies"] if b["name"] == "Body1"][0]
    assert body1.get("faces") and body1["faces"][0]["color"] == "#a3262a", body1.get("faces")


def test_an_update_says_what_it_did_to_the_mates(tmp_path):
    # SolidWorks' mate errors after a part changes: update_references says which parts moved (and which mates hold them), and
    # which mates lost or only weakly found what they were on, or fail now.
    plate = make_part(str(tmp_path), "Plate", w=60)
    b = cc.Design("Block")
    s = b.sketch("s", "XY")
    s.rect((0, 0), (10, 10))
    b.extrude("Block", s, 10)
    block = os.path.join(str(tmp_path), "Block.ccd")
    b.save(block)
    a = cc.Design("Asm", kind="assembly")
    qp = a.insert_design(plate, grounded=True)
    qb = a.insert_design(block, transform=(0, 50, 0))
    P = lambda n: a.faces(a.bodies[0]["id"], occurrence=qp).normal(n).first
    B = lambda n: a.faces(a.bodies[1]["id"], occurrence=qb).normal(n).first
    a.mate("Seat", "coincident", a=P("+Z"), b=B("-Z"))
    a.mate("Flush", "coincident", a=P("+X"), b=B("+X"), flip=True)
    assert a.errors == {}
    nothing = a.update_references()
    assert nothing["joints"] == [] and nothing["moved"] == []
    make_part(str(tmp_path), "Plate", w=80)   # 10 mm further out at +X: the block follows
    r = a.update_references()
    assert r["joints"] == []
    assert len(r["moved"]) == 1 and r["moved"][0]["name"] == "Block:1"
    assert r["moved"][0]["distance"] == pytest.approx(10, abs=1e-6) and r["moved"][0]["angle"] < 1e-6
    names = {f["id"]: f["name"] for f in json.loads(a._doc.definition_json())["features"]}
    assert sorted(names[j] for j in r["moved"][0]["joints"]) == ["Flush", "Seat"]
    b.delete("Block")
    s2 = b.sketch("s2", "XY")
    s2.circle((5, 5), d="10 mm")
    b.extrude("Round", s2, 10)
    b.save(block)
    r = a.update_references()
    said = {j["name"]: [c["what"] for c in j["changes"]] for j in r["joints"]}
    assert said.get("Flush") == ["lost"]   # (its flat face is gone: a cylinder now)
    assert "weak" in said.get("Seat", []) and "warning" not in said.get("Seat", [])


def test_a_part_takes_in_an_assemblys_reference_sketch_where_it_stands(tmp_path):
    # An assembly's reference sketch, taken into a part (Insert Sketch from Assembly): where it stands relative to the part
    # there, its curves fixed and not deletable, the part's own drawing beside them; updated when the assembly's changes.
    folder = str(tmp_path)
    plate = make_part(folder, "Plate", w=40)
    asm = cc.Design("Rig", kind="assembly")
    q = asm.insert_design(plate, transform={"x": 100, "y": 20, "rz": 90})
    lay = asm.sketch("Layout", "XY")
    assert json.loads(asm._doc.definition_json())["features"][-1]["data"]["reference"] is True
    c = lay.circle((100, 30), d="6 mm")
    lay.line((90, 20), (110, 20))
    rig = os.path.join(folder, "Rig.cca")
    asm.save(rig)

    p = cc.open(plate, show=False)
    found = p.assemblies_using()
    assert [f["name"] for f in found] == ["Rig"]
    assert found[0]["occurrences"][0]["path"] == q
    assert [s["name"] for s in found[0]["sketches"] if s["reference"]] == ["Layout"]
    s = p.sketch_from_assembly(found[0], "Layout")
    assert p.errors == {}
    # In the part's space: x' = y - 20, y' = -(x - 100) (the plate turned 90 deg about Z at (100, 20)).
    def placed(design, sk, uv):
        f = [x for x in json.loads(design._doc.definition_json())["features"] if x["id"] == sk.id][0]["data"]["plane"]["frame"]
        o, x, n = f["origin"], f["x"], f["normal"]
        y = [n[1] * x[2] - n[2] * x[1], n[2] * x[0] - n[0] * x[2], n[0] * x[1] - n[1] * x[0]]
        return [o[k] + uv[0] * x[k] + uv[1] * y[k] for k in range(3)]

    def asm_points(sk):
        return {k: v for k, v in sk.points.items() if k.startswith("asm.")}

    pts = asm_points(s)
    centre = [v for k, v in pts.items() if k.endswith(".c")]
    assert len(centre) == 1 and placed(p, s, centre[0]) == pytest.approx([10, 0, 0], abs=1e-6)
    ends = sorted(tuple(round(c, 6) + 0.0 for c in placed(p, s, v)) for k, v in pts.items() if k[-2:] in (".0", ".1"))
    assert ends == [(0, -10, 0), (0, 10, 0)]
    # Its own line beside them; the assembly's can't be deleted.
    s.line((0, 0), (5, 5))
    with pytest.raises(Exception, match="assembly"):
        s.delete("asm")
    p.save(plate)
    assert [r["state"] for r in p.references if r["type"] == "assembly_sketch"] == ["linked"]

    # The layout changes in the assembly: nothing flagged here (linked, never out of date); Update from Assembly brings it
    # (the part's own line stays).
    asm.sketch_of("Layout").move(c.center, (100, 40))
    asm.save(rig)
    assert [r["state"] for r in p.references if r["type"] == "assembly_sketch"] == ["linked"]
    assert p.update_references()["updated"] == []
    r = p.update_assembly_sketch("Layout")
    assert r["updated"] == ["Layout"]
    s = p.sketch_of("Layout")
    centre = [v for k, v in asm_points(s).items() if k.endswith(".c")]
    assert placed(p, s, centre[0]) == pytest.approx([20, 0, 0], abs=1e-6)
    assert len([k for k in s.points if not k.startswith("asm.")]) >= 2   # (its own line's ends, kept)
    assert [x["state"] for x in p.references if x["type"] == "assembly_sketch"] == ["linked"]
    # Saved, the part changes the assembly's reference to it as any change would; no loop back.
    p.save(plate)
    asm.update_references()
    asm.save(rig)
    assert [x["state"] for x in p.references if x["type"] == "assembly_sketch"] == ["linked"]
    assert p.update_assembly_sketch("Layout")["updated"] == []   # (no loop back: as the assembly's already)


def test_an_assembly_only_has_reference_sketches():
    a = cc.Design("A", kind="assembly")
    with pytest.raises(Exception, match="only assembles"):
        a.sketch("Plain", "XY", reference=False)
    s = a.sketch("Ref", "XY")
    s.line((0, 0), (10, 0))
    assert a.errors == {}


def test_mates_hold_when_the_part_gets_a_chamfer_or_a_hole(tmp_path):
    # An inserted part's faces carry the names they have in its own file: a chamfer or a hole added there renumbers its
    # faces, not their names, so the mates on them find the same faces after Update (they found others, and fought).
    folder = str(tmp_path)
    plate = make_part(folder, "Plate", w=60)
    b = cc.Design("Block")
    s = b.sketch("s", "XY")
    s.rect((0, 0), (10, 10))
    b.extrude("Block", s, 10)
    block = os.path.join(folder, "Block.ccd")
    b.save(block)
    a = cc.Design("Asm", kind="assembly")
    qp = a.insert_design(plate, grounded=True)
    qb = a.insert_design(block, transform=(0, 50, 0))
    P = lambda n: a.faces(a.bodies[0]["id"], occurrence=qp).normal(n).first
    B = lambda n: a.faces(a.bodies[1]["id"], occurrence=qb).normal(n).first
    a.mate("Seat", "coincident", a=P("+Z"), b=B("-Z"), more=[("coincident", P("+X"), B("+X"), {"flip": True}),
                                                              ("coincident", P("-Y"), B("-Y"), {"flip": True})])
    assert a.errors == {}
    w = a.world(qb)
    # The block gets a chamfer on a top edge and a hole through it: its faces renumber.
    b.chamfer("C", b.edges().parallel("Y").max("Z").max("X"), "2 mm")
    h = b.sketch("h", b.faces().normal("+Z").max("Z").first)
    h.circle((3, 5), d="3 mm")
    b.extrude("Hole", h, 10, op="cut", flip=True)
    assert b.errors == {}
    b.save(block)
    a.update_references()
    assert a.errors == {}
    assert {r["how"] for r in a.refs("Seat")} == {"name"}
    assert a.world(qb) == pytest.approx(w, abs=1e-6)
    # The plate too.
    make_part(folder, "Plate", w=80)
    p = cc.open(plate, show=False)
    p.chamfer("C", p.edges().parallel("X").max("Z").min("Y"), "1 mm")
    p.save(plate)
    r = a.update_references()
    assert a.errors == {}, a.errors
    assert {x["how"] for x in a.refs("Seat")} == {"name"}
    assert r["joints"] == []


def test_update_restores_mates_made_on_face_numbers_by_name(tmp_path):
    # A mate made before inserted faces kept their own names stored a face by its number ("<insert>:face<n>"): found by shape
    # after an update, with a warning. Update stores it again by the face's names when the shape is the same exactly.
    folder = str(tmp_path)
    plate = make_part(folder, "Plate", w=60)
    a = cc.Design("Asm", kind="assembly")
    qp = a.insert_design(plate, grounded=True)
    qb = a.insert_design(plate, transform=(0, 50, 0))
    P = lambda q, n: a.faces(a.bodies[0]["id"], occurrence=q).normal(n).first
    a.mate("Seat", "coincident", a=P(qp, "+Z"), b=P(qb, "-Z"))
    seat = [f for f in json.loads(a._doc.definition_json())["features"] if f["name"] == "Seat"][0]
    data = json.loads(json.dumps(seat["data"]).replace('"names": ["', '"names": ["OLD:'))   # (names nothing has now)
    a._doc.apply("feature.edit", json.dumps({"feature": seat["id"], "data": data}))
    assert {r["how"] for r in a.refs("Seat")} == {"geometry"} and "Seat" in a.errors
    a.update_references()
    assert a.errors == {}
    assert {r["how"] for r in a.refs("Seat")} == {"name"}


def test_a_joint_on_an_edge_the_part_chamfers_stays_put(tmp_path):
    # A joint on a hub's round edge (its centre), the part then chamfers that edge in its own file: the edge is gone, the faces
    # it was between aren't. The joint takes the round edge on the same face with the same centre (the chamfer's on the end
    # face), not the nearest round edge anywhere (one lower down, or the far side of a symmetric part: it moved, or flipped).
    folder = str(tmp_path)

    def horn(chamfer):
        h = cc.Design("Horn")
        s = h.sketch("s", "XY")
        s.circle((0, 0), r=8)
        h.extrude("Hub", s, 3)
        arm = h.sketch("a", "XY")
        arm.rect((-30, -3), (-6, 3))
        h.extrude("Arm", arm, 2, op="join")
        h.mirror("M", "YZ", features=["Arm"], op="join")
        if chamfer:
            h.chamfer("C", h.edges().type("circle").max("Z"), "0.5 mm")
        assert h.errors == {}
        h.save(os.path.join(folder, "Horn.ccd"))

    horn(False)
    base = make_part(folder, "Base", w=40)
    a = cc.Design("Asm", kind="assembly")
    qb = a.insert_design(base, grounded=True)
    qh = a.insert_design(os.path.join(folder, "Horn.ccd"), transform=(0, 0, 30))
    a.joint("J", "revolute", a=a.edges(a.bodies[0]["id"], occurrence=qb).type("line").max("Z").first,
            b=a.edges(a.bodies[1]["id"], occurrence=qh).type("circle").max("Z").first)
    before = a.world(qh)
    horn(True)
    r = a.update_references()
    assert a.errors == {}
    assert a.world(qh) == pytest.approx(before, abs=1e-6)
    assert r["joints"] == [] and r["moved"] == []

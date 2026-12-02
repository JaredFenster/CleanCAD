"""An assembly's sketch projecting a part's edges follows the part when it moves; a part that took the sketch in isn't
flagged out of date by it, and takes it again only when asked (Update from Assembly)."""
import json
import os

import pytest

import cleancad as cc


def make_part(folder, name, w):
    p = cc.Design(name)
    s = p.sketch("sk", "XY")
    s.rect_center((0, 0), w, 20)   # x -w/2..w/2, y -10..10, z 0..5
    p.extrude("E", s, 5)
    path = os.path.join(folder, name + ".ccd")
    p.save(path)
    return path


def top_edge(asm, q):
    """The part's +Y top edge (component y = 10, z = 5), as the Project tool takes it in that occurrence."""
    body = next(b["id"] for b in asm.bodies if b.get("owner") == q.component)
    e = asm.edges(body, occurrence=q).parallel("X").max("Y").max("Z").first
    return e["body"] + "@" + str(q), e


def projected_ends(s, j):
    """The projected line's ends, lower x first."""
    (c,) = [c for c in s.curves if c.get("projected") and c["id"].startswith(j + ".")]
    a, b = s.points[c["p0"]], s.points[c["p1"]]
    return (c["p0"], a, c["p1"], b) if a[0] <= b[0] else (c["p1"], b, c["p0"], a)


def test_an_assembly_sketchs_projection_follows_the_part(tmp_path):
    folder = str(tmp_path)
    plate = make_part(folder, "Plate", 40)
    asm = cc.Design("Rig", kind="assembly")
    qa = asm.insert_design(plate, transform={"x": 100})
    lay = asm.sketch("Layout", "XY")
    body, edge = top_edge(asm, qa)
    j = lay.project(body, edges=[edge])
    assert asm.errors == {}
    p0, a, p1, b = projected_ends(lay, j)
    assert a == pytest.approx([80, 10], abs=1e-6) and b == pytest.approx([120, 10], abs=1e-6)
    # A circle held to the projected corner by two dimensions.
    c = lay.circle((90, 30), r=3)
    lay.distance(p0, c.center, "10 mm", orient="horizontal")
    lay.distance(p0, c.center, "20 mm", orient="vertical")
    assert lay.points[c.center] == pytest.approx([90, 30], abs=1e-6)
    ids = sorted(x["id"] for x in lay.curves if x.get("projected"))

    # Moved: the projection is where the part is now, the same ids, and the dimensions still hold.
    asm.move_occurrence(qa, x=150, y=5)
    assert asm.errors == {}
    p0, a, p1, b = projected_ends(lay, j)
    assert a == pytest.approx([130, 15], abs=1e-6) and b == pytest.approx([170, 15], abs=1e-6)
    assert sorted(x["id"] for x in lay.curves if x.get("projected")) == ids
    assert lay.points[c.center] == pytest.approx([140, 35], abs=1e-6)
    assert lay.status()["solved"]

    # Turned about Z too: the edge turns with it.
    asm.move_occurrence(qa, x=0, y=0, rz=90)
    p0, a, p1, b = projected_ends(lay, j)
    assert sorted([tuple(round(v, 6) + 0.0 for v in a), tuple(round(v, 6) + 0.0 for v in b)]) == [(-10, -20), (-10, 20)]

    # Undo puts it back where it was.
    asm.undo()
    p0, a, p1, b = projected_ends(lay, j)
    assert a == pytest.approx([130, 15], abs=1e-6)

    # Saved and opened again: where the part stands, from the file's kept state (the followed projection in its key): nothing
    # built.
    path = os.path.join(folder, "Rig.cca")
    _ = asm.bodies
    asm.save(path)
    again = cc.open(path, show=False)
    assert again.info()["built"] == 0, again.info()["built"]
    p0, a, p1, b = projected_ends(again.sketch_of("Layout"), j)
    assert a == pytest.approx([130, 15], abs=1e-6) and b == pytest.approx([170, 15], abs=1e-6)


def test_a_joint_moving_the_part_moves_the_projection(tmp_path):
    folder = str(tmp_path)
    plate = make_part(folder, "Plate", 40)
    bar = make_part(folder, "Bar", 10)
    asm = cc.Design("Rig", kind="assembly")
    qb = asm.insert_design(bar, grounded=True)
    qa = asm.insert_design(plate, transform={"x": 100, "y": 40})
    lay = asm.sketch("Layout", "XY")
    body, edge = top_edge(asm, qa)
    j = lay.project(body, edges=[edge])
    asm.joint("S", "slider", a=qb, b=qa, axis="x")   # (qa onto the bar's origin, sliding along X)
    assert asm.errors == {}, asm.errors

    def expected():
        lo = asm.world_point(qa, (-20, 10, 5))
        hi = asm.world_point(qa, (20, 10, 5))
        return [v for q in sorted([[lo[0], lo[1]], [hi[0], hi[1]]]) for v in q]

    p0, a, p1, b = projected_ends(lay, j)
    assert [v for q in sorted([a, b]) for v in q] == pytest.approx(expected(), abs=1e-6)
    asm.drive("S", 25)
    p0, a, p1, b = projected_ends(lay, j)
    assert [v for q in sorted([a, b]) for v in q] == pytest.approx(expected(), abs=1e-6)
    assert a[0] == pytest.approx(5, abs=1e-6)   # (-20 + 25: slid along X)


def test_a_projection_within_one_component_is_as_it_was(tmp_path):
    d = cc.Design("P")
    s = d.sketch("sk", "XY")
    s.rect((0, 0), (10, 10))
    d.extrude("E", s, 5)
    t = d.sketch("top", "XY")
    j = t.project(d.bodies[0]["id"], edges=[d.edges().parallel("X").max("Y").max("Z").first])
    assert d.errors == {}
    p0, a, p1, b = projected_ends(t, j)
    assert a == pytest.approx([0, 10], abs=1e-6) and b == pytest.approx([10, 10], abs=1e-6)


def placed(design, sk, uv):
    f = [x for x in json.loads(design._doc.definition_json())["features"] if x["id"] == sk.id][0]["data"]["plane"]["frame"]
    o, x, n = f["origin"], f["x"], f["normal"]
    y = [n[1] * x[2] - n[2] * x[1], n[2] * x[0] - n[0] * x[2], n[0] * x[1] - n[1] * x[0]]
    return [o[k] + uv[0] * x[k] + uv[1] * y[k] for k in range(3)]


def asm_line_ends(p, s):
    """The ends of the assembly's lines in the part's sketch, in the part's space, sorted."""
    out = []
    for c in s.curves:
        if c["id"].startswith("asm.") and c["type"] == "line":
            out.append(sorted(tuple(round(v, 6) + 0.0 for v in placed(p, s, s.points[q])) for q in (c["p0"], c["p1"])))
    return sorted(out)


def test_a_part_takes_the_assembly_sketch_only_when_asked(tmp_path):
    folder = str(tmp_path)
    plate = make_part(folder, "Plate", 40)
    bar = make_part(folder, "Bar", 10)
    asm = cc.Design("Rig", kind="assembly")
    qa = asm.insert_design(plate, transform={"x": 100}, grounded=True)
    qb = asm.insert_design(bar, transform={"y": 60})
    lay = asm.sketch("Layout", "XY")
    body, edge = top_edge(asm, qb)
    j = lay.project(body, edges=[edge])   # the bar's top edge: x -5..5, y 70
    rig = os.path.join(folder, "Rig.cca")
    asm.save(rig)

    p = cc.open(plate, show=False)
    s = p.sketch_from_assembly(rig, "Layout")
    assert p.errors == {}
    # In the plate's space (it sits at x = 100 there).
    assert asm_line_ends(p, s) == [[(-105, 70, 0), (-95, 70, 0)]]
    s.line((0, 0), (5, 5))   # the part's own
    p.save(plate)
    (ref,) = [r for r in p.references if r["type"] == "assembly_sketch"]
    assert ref["state"] == "linked"

    # The bar moves in the assembly: its projection with it, there; here nothing's flagged and nothing changes on its own.
    asm.move_occurrence(qb, x=30, y=60)
    p0, a, p1, b = projected_ends(asm.sketch_of("Layout"), j)
    assert a == pytest.approx([25, 70], abs=1e-6) and b == pytest.approx([35, 70], abs=1e-6)
    asm.save(rig)
    (ref,) = [r for r in p.references if r["type"] == "assembly_sketch"]
    assert ref["state"] == "linked"
    assert all(r["state"] != "out_of_date" for r in p.references)
    assert p.update_references()["updated"] == []
    assert asm_line_ends(p, p.sketch_of("Layout")) == [[(-105, 70, 0), (-95, 70, 0)]]

    # Asked: the sketch as it is in the assembly now (the bar's edge where the bar is), the part's own line kept.
    r = p.update_assembly_sketch("Layout")
    assert r["updated"] == ["Layout"]
    s = p.sketch_of("Layout")
    assert asm_line_ends(p, s) == [[(-75, 70, 0), (-65, 70, 0)]]
    assert len([k for k in s.points if not k.startswith("asm.")]) >= 2
    assert [x["state"] for x in p.references if x["type"] == "assembly_sketch"] == ["linked"]
    assert p.update_assembly_sketch(s)["updated"] == []   # (as it is there already)

    # update_references(include_sketches=True) takes it too.
    asm.move_occurrence(qb, x=50, y=60)
    asm.save(rig)
    assert p.update_references()["updated"] == []
    assert p.update_references(include_sketches=True)["updated"] == ["Layout"]
    assert asm_line_ends(p, p.sketch_of("Layout")) == [[(-55, 70, 0), (-45, 70, 0)]]
    # One undo step: back to before.
    p.undo()
    assert asm_line_ends(p, p.sketch_of("Layout")) == [[(-75, 70, 0), (-65, 70, 0)]]
    with pytest.raises(ValueError, match="isn't a sketch from an assembly"):
        p.update_assembly_sketch("sk")

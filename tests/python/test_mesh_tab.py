"""The Mesh tab: tessellate, repair, reduce, remesh, face groups, plane cut, convert; what real surfaces refuse."""
import math
import struct

import cleancad as cc
import pytest


def write_stl(path, tris):
    with open(path, "wb") as f:
        f.write(b"\0" * 80)
        f.write(struct.pack("<I", len(tris)))
        for t in tris:
            f.write(struct.pack("<3f", 0, 0, 0))
            for p in t:
                f.write(struct.pack("<3f", *p))
            f.write(struct.pack("<H", 0))


def box_tris(s=10.0, skip=None, flip=None):
    v = [(0, 0, 0), (s, 0, 0), (s, s, 0), (0, s, 0), (0, 0, s), (s, 0, s), (s, s, s), (0, s, s)]
    q = [(0, 3, 2), (0, 2, 1), (4, 5, 6), (4, 6, 7), (0, 1, 5), (0, 5, 4), (1, 2, 6), (1, 6, 5), (2, 3, 7), (2, 7, 6), (3, 0, 4), (3, 4, 7)]
    out = []
    for i, t in enumerate(q):
        if skip and i in skip:
            continue
        a, b, c = v[t[0]], v[t[1]], v[t[2]]
        if flip and i in flip:
            b, c = c, b
        out.append((a, b, c))
    return out


def mesh_design(tmp_path, tris, name="m"):
    p = tmp_path / (name + ".stl")
    write_stl(p, tris)
    d = cc.Design(name, show=False)
    d.import_file(str(p))
    assert not d.errors, d.errors
    d.rename_body(d.bodies[0]["id"], "Body1")
    return d


def sphere_mesh():
    """A smooth closed mesh: a sphere of 20 mm made as B-rep, tessellated."""
    d = cc.Design("s", show=False)
    d.sphere("S", 20)
    d.tessellate("T", deflection=0.05)
    assert not d.errors, d.errors
    return d


TRUE_SPHERE = 4 / 3 * math.pi * 10 ** 3


def test_tessellate_a_solid():
    d = cc.Design("t", show=False)
    d.box("B", 10, 20, 30)
    d.tessellate("T")
    assert not d.errors, d.errors
    info = d.mesh_info("Body1")
    assert info["closed"] and info["triangles"] == 12
    assert info["volume"] == pytest.approx(6000)
    assert d.bodies[0]["volume"] == pytest.approx(6000)


def test_tessellate_finer_makes_more():
    d = cc.Design("t", show=False)
    d.sphere("S", 20)
    d.tessellate("T", deflection=0.5)
    coarse = d.mesh_info("Body1")["triangles"]
    d.edit("T", deflection=0.02)
    fine = d.mesh_info("Body1")["triangles"]
    assert fine > 3 * coarse
    assert d.mesh_info("Body1")["volume"] == pytest.approx(TRUE_SPHERE, rel=0.01)


def test_tessellate_refuses_a_mesh():
    d = sphere_mesh()
    d.tessellate("Again", bodies=["Body1"])
    assert "Again" in d.errors


def test_repair_fills_holes_and_winds(tmp_path):
    d = mesh_design(tmp_path, box_tris(skip={2, 3}, flip={5, 8}))
    before = d.mesh_info("Body1")
    assert not before["closed"] and before["holes"] == 1 and not before["consistent"]
    d.mesh_repair("R")
    assert not d.errors, d.errors
    after = d.mesh_info("Body1")
    assert after["closed"] and after["consistent"]
    assert after["volume"] == pytest.approx(1000)


def test_repair_turns_an_inside_out_mesh_outwards(tmp_path):
    d = mesh_design(tmp_path, box_tris(flip=set(range(12))))
    assert d.mesh_info("Body1")["volume"] == pytest.approx(-1000)
    d.mesh_repair("R")
    assert d.mesh_info("Body1")["volume"] == pytest.approx(1000)


def test_repair_drops_duplicates_and_small_pieces(tmp_path):
    tris = box_tris() + box_tris()[:2]
    # A speck a long way off.
    tris += [((100, 0, 0), (101, 0, 0), (100, 1, 0))]
    d = mesh_design(tmp_path, tris)
    d.mesh_repair("R", remove_small=4, fill_holes=False)
    info = d.mesh_info("Body1")
    assert info["triangles"] == 12 and info["components"] == 1 and info["closed"]


def test_reduce_keeps_the_shape():
    d = sphere_mesh()
    start = d.mesh_info("Body1")["triangles"]
    assert start > 800
    d.mesh_reduce("R", ratio=0.25)
    assert not d.errors, d.errors
    after = d.mesh_info("Body1")
    assert after["triangles"] <= start * 0.27
    assert after["closed"]
    assert after["volume"] == pytest.approx(TRUE_SPHERE, rel=0.04)


def test_reduce_to_a_count_and_edit():
    d = sphere_mesh()
    d.mesh_reduce("R", triangles=200)
    assert d.mesh_info("Body1")["triangles"] <= 202
    d.edit("R", triangles=100)
    assert d.mesh_info("Body1")["triangles"] <= 102
    assert d.mesh_info("Body1")["closed"]


def test_reduce_keeps_a_box_a_box():
    d = cc.Design("t", show=False)
    d.box("B", 40, 30, 20)
    d.tessellate("T")
    d.mesh_remesh("Fine", edge_length=4)
    many = d.mesh_info("Body1")["triangles"]
    assert many > 300
    d.mesh_reduce("R", ratio=0.1)
    info = d.mesh_info("Body1")
    assert info["closed"]
    assert info["volume"] == pytest.approx(24000, rel=0.01)
    bb = d.bodies[0]["bbox"]
    assert bb[1][0] - bb[0][0] == pytest.approx(40, abs=0.01)


def test_reduce_refuses_nonsense():
    d = sphere_mesh()
    d.mesh_reduce("R", ratio=1.5)
    assert "R" in d.errors


def test_remesh_evens_out_the_triangles():
    d = sphere_mesh()
    d.mesh_remesh("R", edge_length=2)
    assert not d.errors, d.errors
    info = d.mesh_info("Body1")
    assert info["closed"] and info["consistent"]
    assert info["volume"] == pytest.approx(TRUE_SPHERE, rel=0.03)
    # About the area of equilateral triangles of side 2.
    expected = 4 * math.pi * 100 / (0.433 * 4)
    assert expected * 0.6 < info["triangles"] < expected * 1.6


def test_remesh_keeps_sharp_corners():
    d = cc.Design("t", show=False)
    d.box("B", 20, 20, 20)
    d.tessellate("T")
    d.mesh_remesh("R", edge_length=3)
    assert not d.errors, d.errors
    info = d.mesh_info("Body1")
    assert info["closed"]
    assert info["volume"] == pytest.approx(8000, rel=0.002)
    bb = d.bodies[0]["bbox"]
    assert bb[1][2] == pytest.approx(20, abs=1e-3)


def test_face_groups_become_faces():
    d = cc.Design("t", show=False)
    d.box("B", 10, 20, 30)
    d.tessellate("T")
    assert len(d.faces("Body1")) == 1
    d.mesh_face_groups("G")
    assert not d.errors, d.errors
    assert len(d.faces("Body1")) == 6
    assert d.bodies[0]["volume"] == pytest.approx(6000)


def test_face_groups_keep_a_cylinder_side_whole():
    d = cc.Design("t", show=False)
    d.cylinder("C", 20, 30)
    d.tessellate("T", deflection=0.02)
    d.mesh_face_groups("G", angle="25 deg")
    assert len(d.faces("Body1")) == 3


def test_plane_cut_trims_and_caps():
    d = sphere_mesh()
    d.mesh_plane_cut("P", "XY")
    assert not d.errors, d.errors
    info = d.mesh_info("Body1")
    assert info["closed"]
    assert info["volume"] == pytest.approx(TRUE_SPHERE / 2, rel=0.02)
    bb = d.bodies[0]["bbox"]
    assert bb[0][2] == pytest.approx(0, abs=1e-3)


def test_a_flat_mesh_face_is_a_plane():
    # Face groups give a mesh flat faces: one of them is a plane to cut with, as a construction plane is.
    d = cc.Design("t", show=False)
    d.box("B", 10, 20, 30)
    d.tessellate("T")
    d.mesh_plane_cut("P", d.faces("Body1").first, offset=-10)
    assert "isn't flat" in str(d.errors.get("P")), d.errors
    d.delete("P")
    d.mesh_face_groups("G")
    top = d.faces("Body1").max("Z").first   # (a mesh face has no surface to have a normal: the highest)
    d.mesh_plane_cut("P", top, offset=-10)
    assert not d.errors, d.errors
    bb = d.bodies[0]["bbox"]
    assert bb[1][2] - bb[0][2] == pytest.approx(10, abs=1e-3)


def test_plane_cut_flip_offset_and_no_cap():
    d = sphere_mesh()
    d.mesh_plane_cut("P", "XY", offset="5 mm", flip=True, cap=False)
    assert not d.errors, d.errors
    info = d.mesh_info("Body1")
    assert not info["closed"] and info["holes"] == 1
    bb = d.bodies[0]["bbox"]
    assert bb[1][2] == pytest.approx(5, abs=1e-3)


def test_plane_cut_split_makes_two():
    d = sphere_mesh()
    d.mesh_plane_cut("P", "XZ", mode="split")
    assert not d.errors, d.errors
    assert len(d.bodies) == 2
    assert sum(b["volume"] for b in d.bodies) == pytest.approx(TRUE_SPHERE, rel=0.02)


def test_plane_cut_of_a_hollow_section():
    d = cc.Design("t", show=False)
    # A hollow tube, cut across: the cap has a hole.
    s = d.sketch("s", "XY")
    s.circle((0, 0), d="20 mm")
    s.circle((0, 0), d="10 mm")
    d.extrude("E", s, 20)
    d.tessellate("T", deflection=0.02)
    d.mesh_plane_cut("P", "XY", offset="10 mm")
    assert not d.errors, d.errors
    info = d.mesh_info("Body1")
    assert info["closed"]
    true = math.pi * (100 - 25) * 10
    assert info["volume"] == pytest.approx(true, rel=0.02)


def test_plane_cut_of_a_straight_sided_part_closes():
    """Points in a line along the cut's edges mustn't be left out of the cap."""
    d = cc.Design("t", show=False)
    d.box("B", 40, 30, 20)
    d.tessellate("T")
    d.mesh_remesh("R", edge_length=3)
    d.mesh_plane_cut("P", "XY", offset="10 mm")
    assert not d.errors, d.errors
    info = d.mesh_info("Body1")
    assert info["closed"], info
    assert info["volume"] == pytest.approx(12000, rel=0.002)


def test_a_parameter_drives_a_mesh_feature():
    d = sphere_mesh()
    d.param("h", "2 mm")
    d.mesh_plane_cut("P", "XY", offset="h")
    assert d.bodies[0]["bbox"][0][2] == pytest.approx(2, abs=1e-3)
    d.set(h="5 mm")
    assert d.bodies[0]["bbox"][0][2] == pytest.approx(5, abs=1e-3)
    d.edit("P", offset="7 mm")
    assert d.bodies[0]["bbox"][0][2] == pytest.approx(7, abs=1e-3)


def test_plane_that_misses_says_so():
    d = sphere_mesh()
    d.mesh_plane_cut("P", "XY", offset="50 mm")
    assert "P" in d.errors
    d.edit("P", offset="-50 mm")
    assert "P" in d.errors and "doesn't cut" in str(d.errors["P"])
    assert d.mesh_info("Body1")["volume"] == pytest.approx(TRUE_SPHERE, rel=0.02)


def test_convert_makes_a_real_solid():
    d = cc.Design("t", show=False)
    d.box("B", 10, 20, 30)
    d.tessellate("T")
    d.mesh_convert("C", mode="faceted")
    assert not d.errors, d.errors
    assert d.bodies[0]["faces"] == 12
    assert d.bodies[0]["volume"] == pytest.approx(6000)
    d.edit("C", mode="prismatic")
    assert d.bodies[0]["faces"] == 6
    # And it is real: a hole goes through it.
    d.fillet("F", d.edges("Body1").parallel("Z").max("X").first, "1 mm")
    assert not d.errors, d.errors
    assert d.bodies[0]["faces"] == 7


def test_convert_an_inside_out_mesh_after_repair(tmp_path):
    d = mesh_design(tmp_path, box_tris(flip=set(range(12))))
    d.mesh_repair("R")
    d.mesh_convert("C")
    assert not d.errors, d.errors
    assert d.bodies[0]["volume"] == pytest.approx(1000)


def test_convert_open_mesh_warns_and_gives_a_surface(tmp_path):
    d = mesh_design(tmp_path, box_tris(skip={2, 3}))
    d.mesh_convert("C")
    assert "C" in d.errors and "surface" in str(d.errors["C"])
    assert d.bodies[0]["faces"] == 5


def test_convert_inconsistent_says_repair(tmp_path):
    d = mesh_design(tmp_path, box_tris(flip={5}))
    d.mesh_convert("C")
    assert "Repair" in str(d.errors["C"])


def test_convert_refuses_too_many():
    d = cc.Design("t", show=False)
    d.sphere("S", 200)
    d.tessellate("T", deflection=0.002, angle="2 deg")
    n = d.mesh_info("Body1")["triangles"]
    if n <= 100000:
        pytest.skip("not enough triangles")
    d.mesh_convert("C")
    assert "Reduce" in str(d.errors["C"])


@pytest.mark.parametrize("op", ["fillet", "chamfer", "shell", "combine", "cut"])
def test_what_needs_real_surfaces_refuses_clearly(op):
    d = cc.Design("t", show=False)
    d.box("B", 10, 10, 10)
    d.tessellate("T")
    d.box("Other", 5, 5, 20, center=(5, 5))
    mesh = d.bodies[0]["name"]
    other = d.bodies[1]["name"]
    if op == "fillet":
        d.fillet("X", d.edges(mesh) or d.faces(mesh), "1 mm")
    elif op == "chamfer":
        d.chamfer("X", d.edges(mesh) or d.faces(mesh), "1 mm")
    elif op == "shell":
        d.shell("X", bodies=[mesh], thickness="1 mm")
    elif op == "combine":
        d.combine("X", other, [mesh])
    else:
        s = d.sketch("s", "XY")
        s.circle((5, 5), d="3 mm")
        d.extrude("X", s, 10, op="cut", bodies=[mesh])
    assert "X" in d.errors, (op, d.errors)
    assert "mesh" in str(d.errors["X"]).lower(), (op, d.errors)
    assert d.bodies[0]["volume"] == pytest.approx(1000)


def test_a_mesh_moves_with_the_timeline_and_saves(tmp_path):
    d = sphere_mesh()
    d.mesh_reduce("R", ratio=0.5)
    n = d.mesh_info("Body1")["triangles"]
    d.move_body("M", ["Body1"], x=100)
    assert not d.errors, d.errors
    assert d.bodies[0]["bbox"][0][0] == pytest.approx(90, abs=0.1)
    f = tmp_path / "m.ccd"
    d.save(f)
    again = cc.open(f)
    assert again.mesh_info("Body1")["triangles"] == n
    d.undo()
    assert d.bodies[0]["bbox"][0][0] == pytest.approx(-10, abs=0.1)


def test_mesh_export_after_ops(tmp_path):
    d = sphere_mesh()
    d.mesh_reduce("R", ratio=0.5)
    n = d.mesh_info("Body1")["triangles"]
    p = tmp_path / "o.stl"
    d.export(str(p))
    e = cc.Design("e", show=False)
    e.import_file(str(p))
    assert e.mesh_info(e.bodies[0]["name"])["triangles"] == n


def test_mirror_and_pattern_a_mesh():
    d = cc.Design("t", show=False)
    d.box("B", 10, 10, 10, center=(20, 0))
    d.tessellate("T")
    d.mirror("M", "YZ", bodies=["Body1"])
    assert not d.errors, d.errors
    assert len(d.bodies) == 2
    other = d.bodies[1]
    assert other["bbox"][1][0] == pytest.approx(-15, abs=0.01)
    assert d.mesh_info(other["name"])["volume"] == pytest.approx(1000)


def test_scale_a_mesh():
    d = cc.Design("t", show=False)
    d.box("B", 10, 10, 10)
    d.tessellate("T")
    d.scale("S", ["Body1"], factors=(2, 1, 1))
    assert not d.errors, d.errors
    assert d.mesh_info("Body1")["volume"] == pytest.approx(2000)


def test_face_groups_fold_specks_in_but_keep_small_real_faces():
    # A remeshed, cut sphere: a triangle the remesh left folded is part of the sphere's group, not a group of its own.
    d = cc.Design("specks", show=False)
    d.sphere("S", 40)
    d.tessellate("T", deflection=0.05)
    d.mesh_reduce("R", ratio=0.25)
    d.mesh_reduce("R2", triangles=200)
    d.mesh_remesh("M", edge_length=4)
    d.plane("Cutter", base="XY", offset=0)
    d.mesh_plane_cut("C", "Cutter", offset=5)
    d.mesh_repair("Rp")
    d.mesh_face_groups("G", angle="30 deg")
    assert len(d.faces("Body1")) == 2
    # A thin plate: its edge strips are tiny and two triangles each, but each meets several faces: all six kept.
    p = cc.Design("thin", show=False)
    s = p.sketch("s", "XY")
    s.rect_center((0, 0), 100, 100)
    p.extrude("E", s, "0.2 mm")
    p.tessellate("T")
    p.mesh_face_groups("G", angle="30 deg")
    assert len(p.faces("Body1")) == 6

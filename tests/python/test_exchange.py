"""Files in and out: every format both ways, what comes back being what went, and failures that say why."""
import math
import os
import struct

import cleancad as cc
import pytest


@pytest.fixture
def part():
    d = cc.Design("part", show=False)
    s = d.sketch("base", "XY")
    s.rect((0, 0), (40, 30))
    s.circle((20, 15), d="10 mm")
    d.extrude("plate", s, "10 mm")
    d.fillet("F", d.edges().parallel("Z").max("X"), "2 mm")
    assert not d.errors
    return d


@pytest.mark.parametrize("ext", ["step", "stp", "iges", "igs", "brep"])
def test_brep_formats_round_trip(part, tmp_path, ext):
    path = tmp_path / ("out." + ext)
    part.export(path)
    assert path.stat().st_size > 100
    assert not list(tmp_path.glob("*.tmp*"))  # nothing left behind
    d = cc.Design("back", show=False)
    r = d.import_file(path)
    assert r["feature"] == "out"
    assert not d.errors
    b = d.bodies[0]
    if ext in ("iges", "igs"):
        # IGES carries surfaces: it comes back as faces to stitch, each a body of its own.
        assert sum(x["area"] for x in d.bodies) == pytest.approx(part.bodies[0]["area"], rel=1e-3)
    else:
        assert len(d.bodies) == 1
        assert b["volume"] == pytest.approx(part.bodies[0]["volume"], rel=1e-4)
        assert b["faces"] == part.bodies[0]["faces"]


@pytest.mark.parametrize("ext", ["stl", "obj", "3mf"])
def test_mesh_formats_round_trip(part, tmp_path, ext):
    path = tmp_path / ("out." + ext)
    part.export(path, deflection=0.01, angle=0.1)
    d = cc.Design("back", show=False)
    d.import_file(path)
    assert not d.errors
    assert len(d.bodies) == 1
    assert d.bodies[0]["volume"] == pytest.approx(part.bodies[0]["volume"], rel=2e-3)
    lo, hi = d.bodies[0]["bbox"]
    assert hi[0] - lo[0] == pytest.approx(40, abs=1e-3)
    assert hi[2] - lo[2] == pytest.approx(10, abs=1e-3)


def test_stl_binary_and_ascii_read_the_same(part, tmp_path):
    a, b = tmp_path / "a.stl", tmp_path / "b.stl"
    part.export(a, deflection=0.05, binary=True)
    part.export(b, deflection=0.05, binary=False)
    assert open(b, "rb").read(5) == b"solid"
    n = struct.unpack("<I", open(a, "rb").read()[80:84])[0]
    assert os.path.getsize(a) == 84 + n * 50
    va, vb = [], []
    for p, out in ((a, va), (b, vb)):
        d = cc.Design("x", show=False)
        d.import_file(p)
        out.append(d.bodies[0]["volume"])
    assert va[0] == pytest.approx(vb[0], rel=1e-5)


def test_mesh_scale_for_files_without_units(part, tmp_path):
    path = tmp_path / "m.stl"
    part.export(path, deflection=0.05, scale=1 / 25.4)  # written in inches
    d = cc.Design("x", show=False)
    d.import_file(path, scale=25.4)
    assert d.bodies[0]["volume"] == pytest.approx(part.bodies[0]["volume"], rel=5e-3)


def test_names_and_colours_survive_step(part, tmp_path):
    part.rename_body(part.bodies[0]["name"], "Bracket") if hasattr(part, "rename_body") else part._op(
        "body.rename", body=part.bodies[0]["id"], name="Bracket")
    part.appearance(part.bodies[0]["id"], "#c9a44c")
    path = tmp_path / "named.step"
    part.export(path)
    d = cc.Design("back", show=False)
    d.import_file(path)
    assert d.bodies[0]["name"] == "Bracket"
    assert d.bodies[0]["color"].lower() == "#c9a44c"


def test_only_some_bodies(tmp_path):
    d = cc.Design("two", show=False)
    s = d.sketch("a", "XY")
    s.rect((0, 0), (10, 10))
    d.extrude("A", s, "10 mm")
    s = d.sketch("b", "XY")
    s.rect((20, 0), (30, 10))
    d.extrude("B", s, "10 mm", op="new")
    path = tmp_path / "one.step"
    d.export(path, bodies=[d.bodies[1]["name"]])
    back = cc.Design("x", show=False)
    back.import_file(path)
    assert len(back.bodies) == 1
    assert back.bodies[0]["bbox"][0][0] == pytest.approx(20, abs=1e-6)


def test_placed_occurrences_export_where_they_are(tmp_path):
    d = cc.Design("asm", show=False)
    p = d.component("Part")
    s = d.sketch("a", "XY")
    s.rect((0, 0), (10, 10))
    d.extrude("A", s, "10 mm")
    d.activate()
    d.occurrence(p, transform=(100, 0, 0))
    path = tmp_path / "asm.step"
    d.export(path)
    back = cc.Design("x", show=False)
    back.import_file(path)
    assert len(back.bodies) == 2
    assert sorted(round(b["bbox"][0][0]) for b in back.bodies) == [0, 100]


def test_import_is_one_undo_step_and_survives_a_save(part, tmp_path):
    path = tmp_path / "s.step"
    part.export(path)
    d = cc.Design("x", show=False)
    d.import_file(path, name="Bought part")
    assert [t[1] for t in d.timeline()] == ["base_feature"]
    assert d.timeline()[0][0] == "Bought part"
    d.undo()
    assert d.timeline() == [] and d.bodies == []
    d.redo()
    v = d.bodies[0]["volume"]
    f = tmp_path / "keep.ccd"
    d.save(f)
    os.remove(path)  # the design needs nothing but itself
    again = cc.open(f)
    assert again.bodies[0]["volume"] == pytest.approx(v)


def test_imported_solid_takes_features(part, tmp_path):
    path = tmp_path / "s.step"
    part.export(path)
    d = cc.Design("x", show=False)
    d.import_file(path)
    v = d.bodies[0]["volume"]
    d.fillet("F2", d.edges().parallel("Z").min("X"), "1 mm")
    s = d.sketch("t", d.faces().normal("+Z").max("Z").first)
    s.circle((5, 5), d="3 mm")
    d.extrude("pin", s, "4 mm")
    assert not d.errors
    assert d.bodies[0]["volume"] > v - 5


def test_mesh_body_refuses_what_it_cant_do_and_says_so(part, tmp_path):
    path = tmp_path / "m.stl"
    part.export(path)
    d = cc.Design("x", show=False)
    d.import_file(path)
    with pytest.raises(Exception) as e:
        d.export(tmp_path / "back.step")
    assert "mesh" in str(e.value)
    assert not (tmp_path / "back.step").exists()


@pytest.mark.parametrize("text,ext", [("this is no model", "step"), ("nor this", "iges"), ("solid nothing\nendsolid\n", "stl"),
                                      ("v 0 0 0\n", "obj"), ("not a zip", "3mf"), ("rubbish", "brep")])
def test_bad_files_say_so(tmp_path, text, ext):
    path = tmp_path / ("bad." + ext)
    path.write_text(text)
    d = cc.Design("x", show=False)
    with pytest.raises(Exception) as e:
        d.import_file(path)
    assert "bad." + ext in str(e.value)
    assert d.timeline() == []


def test_missing_and_unknown(tmp_path):
    d = cc.Design("x", show=False)
    with pytest.raises(Exception):
        d.import_file(tmp_path / "nothing.step")
    p = tmp_path / "x.dwg"
    p.write_text("x")
    with pytest.raises(Exception) as e:
        d.import_file(p)
    assert "dwg" in str(e.value)


def test_obj_polygons_and_relative_indices(tmp_path):
    p = tmp_path / "quad.obj"
    p.write_text("""o box
v 0 0 0
v 10 0 0
v 10 10 0
v 0 10 0
v 0 0 10
v 10 0 10
v 10 10 10
v 0 10 10
f 4 3 2 1
f 5/1 6/2 7/3 8/4
f 1//1 2//1 6//1 5//1
f -7 -6 -2 -3
f 3 4 8 7
f 4 1 5 8
""")
    d = cc.Design("x", show=False)
    d.import_file(p)
    assert d.bodies[0]["volume"] == pytest.approx(1000, rel=1e-6)
    assert d.bodies[0]["area"] == pytest.approx(600, rel=1e-6)


def test_extensions_listed():
    from cleancad import _native

    assert {"step", "iges", "stl", "obj", "3mf"} <= set(_native.import_extensions())
    assert {"step", "iges", "stl", "obj", "3mf"} <= set(_native.export_extensions())

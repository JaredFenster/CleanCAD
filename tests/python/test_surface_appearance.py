"""Native appearance, embedded assets and complete UV-skin round trips."""
import json
import struct
import zlib
from pathlib import Path

import cleancad as cc
import pytest


def png(path, width=64, height=64, pixel=None):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    pixel = pixel or (lambda x, y: (230, 30, 20, 255) if (x // 8 + y // 8) % 2 else (20, 70, 230, 255))
    raw = b"".join(b"\0" + bytes(c for x in range(width) for c in pixel(x, y)) for y in range(height))
    Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))
    return path


def block():
    d = cc.Design("appearance", show=False)
    d.box("Block", 40, 30, 20)
    return d, d.bodies[0]["id"]


def test_finish_presets_and_physical_materials():
    d, body = block()
    d.appearance(body, preset="polished_steel")
    assert d.bodies[0]["surface"] == {"roughness": .08, "metallic": 1.0}
    d.appearance(body, preset="carbon_fiber", texture_scale=(8, 12))
    assert d.bodies[0]["surface"]["scale"] == [8, 12]
    d.material(body, "Carbon Fiber")
    assert d.bodies[0]["surface"]["pattern"] == "carbon_fiber"
    assert d.mass_properties()["mass"] == pytest.approx(38.4)
    d.material(body, "Steel, Polished")
    assert d.bodies[0]["surface"]["roughness"] == .08


def test_texture_material_is_embedded_and_undoable(tmp_path):
    d, body = block()
    texture = png(tmp_path / "woven.png")
    d.define_material("Woven", 1.6, "#ffffff", texture=texture, roughness=.2, metallic=.3, texture_scale=(7, 11), rotation=35)
    d.material(body, "Woven")
    before = d.bodies[0]["surface"]
    assert before["scale"] == [7, 11] and before["rotation"] == 35
    d.save(tmp_path / "material.ccd")
    texture.unlink()
    reopened = cc.open(tmp_path / "material.ccd", show=False)
    assert reopened.bodies[0]["surface"] == before
    d.define_material("Woven", 1.6, roughness=.9)
    assert d.bodies[0]["surface"]["roughness"] == .9
    d.undo()
    assert d.bodies[0]["surface"] == before


def test_face_finish_follows_reference(tmp_path):
    d, body = block()
    top = d.faces(body).normal("+Z").first
    d.appearance(top, "#ffffff", texture=png(tmp_path / "tile.png"), roughness=.1)
    before = d.appearances["faces"][0]
    d.edit("Block", height=30)
    assert d.resolve(before["face"])["topo"]
    assert d.appearances["faces"][0]["surface"]["roughness"] == .1
    d.appearance(top, None)
    assert d.appearances["faces"] == []


@pytest.mark.parametrize("options", [{"roughness": -1}, {"roughness": 1.01}, {"metallic": -1}, {"metallic": 2},
                                    {"roughness": float("inf")}, {"texture": "carbon_fiber", "texture_scale": 0},
                                    {"texture": "carbon_fiber", "texture_scale": (1,)}, {"preset": "unknown"}])
def test_invalid_finish_is_atomic(options):
    d, body = block()
    before = d.appearances
    with pytest.raises(Exception):
        d.appearance(body, **options)
    assert d.appearances == before


@pytest.mark.parametrize("shape", ["box", "cylinder", "sphere"])
def test_export_all_faces_without_changing_geometry(tmp_path, shape):
    d = cc.Design("skin", show=False)
    if shape == "box": d.box("Shape", 30, 20, 10)
    elif shape == "cylinder": d.cylinder("Shape", diameter=20, height=30)
    else: d.sphere("Shape", diameter=24)
    body = d.bodies[0]
    before = d._definition()
    output = d.export_skin(body, tmp_path / "paint.png", resolution=256)
    assert d._definition() == before
    assert all(Path(output[k]).is_file() for k in ("image", "wire", "obj", "atlas"))
    atlas = json.loads(Path(output["atlas"]).read_text())
    assert len(atlas["charts"]) == body["faces"]
    uv = [list(map(float, line.split()[1:])) for line in Path(output["obj"]).read_text().splitlines() if line.startswith("vt ")]
    assert uv and all(0 <= v <= 1 for p in uv for v in p)
    assert max(p[0] for p in uv) - min(p[0] for p in uv) > .2
    d.import_skin(body, output["image"], atlas=output["atlas"])
    assert d.bodies[0]["volume"] == pytest.approx(body["volume"])
    assert d.bodies[0]["surface"]["skin"] == atlas


def test_skin_replaces_face_paint_and_roundtrips_without_assets(tmp_path):
    d, body = block()
    face = d.faces(body).first
    d.appearance(face, "#aa0022")
    painted = d.appearances
    out = d.export_skin(body, tmp_path / "skin.png", 128)
    png(out["image"], 128, 128)
    d.import_skin(body, out["image"])
    assert not d.appearances["faces"]
    skin = d.bodies[0]["surface"]
    d.undo()
    assert d.appearances == painted
    d.redo()
    d.save(tmp_path / "skin.ccd")
    for key in ("image", "wire", "atlas", "obj"): Path(out[key]).unlink()
    again = cc.open(tmp_path / "skin.ccd", show=False)
    assert again.bodies[0]["surface"] == skin


def test_skin_refuses_stale_or_corrupt_mapping(tmp_path):
    d, body = block()
    out = d.export_skin(body, tmp_path / "paint.png", 128)
    atlas = json.loads(Path(out["atlas"]).read_text())
    broken = json.loads(json.dumps(atlas)); broken["charts"][0]["face"] = 10000
    with pytest.raises(Exception, match="skin face"):
        d.import_skin(body, out["image"], broken)
    d.edit("Block", height=25)
    with pytest.raises(Exception, match="geometry changed"):
        d.import_skin(body, out["image"], atlas)
    d.undo()
    d.import_skin(body, out["image"], atlas)
    png(tmp_path / "wrong.png", 64, 64)
    with pytest.raises(ValueError, match="dimensions"):
        d.import_skin(body, tmp_path / "wrong.png", atlas)


def test_finish_survives_linked_part_update(tmp_path):
    d, body = block()
    d.appearance(body, preset="carbon_fiber")
    d.save(tmp_path / "part.ccd")
    assembly = cc.Design("Assembly", show=False)
    assembly.insert_design(tmp_path / "part.ccd")
    assert assembly.bodies[0]["surface"]["pattern"] == "carbon_fiber"
    d.appearance(body, preset="polished_steel")
    d.save(tmp_path / "part.ccd")
    assembly.update_references()
    assert assembly.bodies[0]["surface"]["metallic"] == 1


def test_curved_decal_is_editable_saved_and_undoable(tmp_path):
    d = cc.Design("Sticker", show=False)
    d.cylinder("Motor", diameter=40, height=40)
    face = d.faces().type("cylinder").first
    decal = d.decal("Label", png(tmp_path / "label.png"), face, width=80, center=(10, 0), rotation=15, mapping="surface")
    assert not d.errors
    assert d._feature(decal)["data"]["mapping"] == "surface"
    d.edit(decal, mapping="planar")
    assert d._feature(decal)["data"]["mapping"] == "planar"
    d.undo()
    d.save(tmp_path / "decal.ccd")
    again = cc.open(tmp_path / "decal.ccd", show=False)
    assert again._feature("Label")["data"]["mapping"] == "surface"


def test_skin_survives_placed_nested_assembly(tmp_path):
    part, body = block()
    out = part.export_skin(body, tmp_path / "paint.png", 128)
    part.import_skin(body, out["image"])
    part.save(tmp_path / "skin_part.ccd")
    assembly = cc.Design("Skinned assembly", show=False)
    instance = assembly.insert_design(tmp_path / "skin_part.ccd", transform=(60, 20, 10))
    assembly.move_occurrence(instance, x=80, y=30, z=10, rz=30)
    assembly.save(tmp_path / "skin_assembly.ccd")
    nested = cc.Design("Nested", show=False)
    nested.insert_design(tmp_path / "skin_assembly.ccd")
    # Its embedded UV layout stays the same, with a geometry signature for the
    # now-baked occurrence transform. Native validation must accept it.
    embedded = nested.bodies[0]["surface"]["skin"]
    nested.import_skin(nested.bodies[0], out["image"], embedded)
    assert embedded["charts"] == json.loads(Path(out["atlas"]).read_text())["charts"]
    assert not nested.errors


def test_linked_decal_roundtrip_and_reference_update(tmp_path):
    part, body = block()
    part.decal("Label", png(tmp_path / "label.png"), part.faces(body).normal("+Z").first, width=20, flip=True)
    part.save(tmp_path / "label_part.ccd")
    assembly = cc.Design("Label assembly", show=False)
    assembly.insert_design(tmp_path / "label_part.ccd")
    def decals(design):
        return next(f for f in design._definition()["features"] if f["type"] == "external_design")["data"]["bodies"][0]["decals"]
    before = decals(assembly)
    assert len(before) == 1 and before[0]["width"] == 20 and before[0]["frame"]["direct"] is False
    part.edit("Label", width=25, rotation=30)
    part.save(tmp_path / "label_part.ccd")
    assembly.update_references()
    assert decals(assembly)[0]["width"] == 25
    assembly.save(tmp_path / "label_assembly.ccd")
    reopened = cc.open(tmp_path / "label_assembly.ccd", show=False)
    assert decals(reopened) == decals(assembly)

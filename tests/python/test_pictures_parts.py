"""Canvas and Decal (pictures in the model), and the standard parts library."""
import base64
import math
import struct
import zlib

import cleancad as cc
import pytest


def png(path, w=8, h=4, rgba=(200, 30, 30, 255)):
    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)
    rows = b"".join(b"\0" + bytes(rgba) * w for _ in range(h))
    data = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(data)
    return path


def test_canvas_keeps_the_pictures_shape(tmp_path):
    d = cc.Design("c", show=False)
    d.canvas("C", png(tmp_path / "a.png"), "XY", width=100, opacity=0.5)
    assert not d.errors, d.errors
    p = d.pictures[0]
    assert p["width"] == pytest.approx(100) and p["height"] == pytest.approx(50)
    assert p["opacity"] == pytest.approx(0.5)
    assert p["kind"] == "canvas"
    assert d.bodies == []


def test_canvas_moves_turns_and_follows_a_parameter(tmp_path):
    d = cc.Design("c", show=False)
    d.param("w", "60 mm")
    d.canvas("C", png(tmp_path / "a.png"), "XZ", width="w", center=(10, 20), rotation="90 deg")
    p = d.pictures[0]
    assert p["origin"] == pytest.approx([10, 0, 20], abs=1e-6)
    assert p["width"] == pytest.approx(60)
    d.set(w="30 mm")
    assert d.pictures[0]["width"] == pytest.approx(30)
    d.edit("C", opacity=0.25)
    assert d.pictures[0]["opacity"] == pytest.approx(0.25)


def test_canvas_saves_and_undoes(tmp_path):
    d = cc.Design("c", show=False)
    d.canvas("C", png(tmp_path / "a.png"), "XY", width=100)
    f = tmp_path / "c.ccd"
    d.save(f)
    assert cc.open(f, show=False).pictures[0]["width"] == pytest.approx(100)
    d.undo()
    assert d.pictures == []


def test_canvas_refuses_nonsense(tmp_path):
    d = cc.Design("c", show=False)
    with pytest.raises(Exception):
        d.canvas("C", tmp_path / "missing.png", "XY", width=100)
    (tmp_path / "bad.png").write_bytes(b"not a picture")
    with pytest.raises(Exception):
        d.canvas("C", tmp_path / "bad.png", "XY", width=100)
    d.canvas("C", png(tmp_path / "a.png"), "XY", width=100, opacity=3)
    assert "C" in d.errors
    d.edit("C", opacity=1, width="-1 mm")
    assert "C" in d.errors


def test_decal_on_a_face_stays_on_it_through_an_edit(tmp_path):
    d = cc.Design("c", show=False)
    d.param("h", "10 mm")
    d.box("B", 40, 40, "h")
    top = d.faces().normal("+Z").first
    d.decal("D", png(tmp_path / "a.png"), top, width=20)
    assert not d.errors, d.errors
    p = d.pictures[0]
    assert p["kind"] == "decal"
    assert p["origin"][2] == pytest.approx(10)
    assert p["normal"] == pytest.approx([0, 0, 1])
    d.set(h="25 mm")
    assert d.pictures[0]["origin"][2] == pytest.approx(25)
    # It changes no geometry.
    assert d.bodies[0]["faces"] == 6


def test_decal_on_a_round_face(tmp_path):
    d = cc.Design("c", show=False)
    d.cylinder("C", 20, 40)
    side = d.faces().type("cylinder").first
    d.decal("D", png(tmp_path / "a.png"), side, width=10)
    assert not d.errors, d.errors
    p = d.pictures[0]
    assert math.hypot(p["origin"][0], p["origin"][1]) == pytest.approx(10, abs=1e-3)
    assert p["normal"][2] == pytest.approx(0, abs=1e-6)


@pytest.mark.parametrize("family,size,length,volume", [
    ("socket_head_screw", "M6", 20, None),
    ("hex_bolt", "M8", 30, None),
    ("hex_nut", "M6", None, None),
    ("washer", "M6", None, math.pi / 4 * (12 ** 2 - 6.4 ** 2) * 1.6),
    ("ball_bearing", "608", None, None),
    ("dowel_pin", "4", 16, math.pi / 4 * 16 * 16),
])
def test_standard_parts(family, size, length, volume):
    d = cc.Design("p", show=False)
    d.standard_part("P", family, size, length=length, op="new")
    assert not d.errors, d.errors
    b = d.bodies[0]
    assert b["solids"] == 1
    assert b["volume"] > 0
    if volume:
        assert b["volume"] == pytest.approx(volume, rel=1e-3)


def test_screw_proportions():
    d = cc.Design("p", show=False)
    d.standard_part("P", "socket_head_screw", "M6", length=20, op="new")
    lo, hi = d.bodies[0]["bbox"]
    assert hi[2] == pytest.approx(6, abs=1e-3) and lo[2] == pytest.approx(-20, abs=1e-3)
    assert hi[0] - lo[0] == pytest.approx(10, abs=1e-3)


def test_standard_part_becomes_a_component_by_default():
    d = cc.Design("p", show=False)
    q = d.standard_part("P", "hex_nut", "M8")
    assert not d.errors, d.errors
    assert any(c["id"] for c in d.components)
    assert len(d.occurrences) == 1


def test_standard_part_refuses_what_isnt_listed():
    d = cc.Design("p", show=False)
    d.standard_part("P", "hex_nut", "M7", op="new")
    assert "P" in d.errors
    d.edit("P", family="flange", size="M8")
    assert "family" in str(d.errors["P"])
    d.edit("P", family="hex_bolt", size="M8")
    assert "length" in str(d.errors["P"])


def test_standard_part_on_a_plane_and_listed():
    d = cc.Design("p", show=False)
    d.plane("up", base="XY", offset=50)
    d.standard_part("P", "washer", "M8", plane="up", op="new")
    assert d.bodies[0]["bbox"][0][2] == pytest.approx(50, abs=1e-3)
    lib = d.standard_part_sizes()
    assert "M6" in lib["hex_nut"] and "608" in lib["ball_bearing"]

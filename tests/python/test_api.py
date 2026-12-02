"""The Python API, headless. Run with the build's py/ dir on PYTHONPATH:

    PYTHONPATH=~/build/cleancad/linux/py ~/dev/cleancad-py/bin/python -m pytest tests/python -q
"""

import math

import pytest

import cleancad as cc


def plate(w="40 mm", h="24 mm", t="5 mm", hole="8 mm"):
    d = cc.Design("plate", show=False)
    d.param("w", w)
    d.param("h", h)
    d.param("t", t)
    d.param("hd", hole)
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), "w", "h")
    s.circle((0, 0), d="hd")
    d.extrude("plate", s, "t")
    return d


def plate_volume(w, h, t, hd):
    return (w * h - math.pi * hd * hd / 4) * t


def test_plate_and_parameters():
    d = plate()
    assert d.errors == {}
    assert d.volume() == pytest.approx(plate_volume(40, 24, 5, 8))
    d.set(w="60 mm")
    assert d.volume() == pytest.approx(plate_volume(60, 24, 5, 8))
    assert d.params["w"] == pytest.approx(60)


def test_unit_guessing():
    d = cc.Design(show=False)
    d.param("a", "30 deg")
    d.param("n", 4)
    d.param("w", "2 in")
    d.param("half", "w / 2")
    units = {p["name"]: p["unit"] for p in d.parameters(user_only=True)}
    assert units == {"a": "angle", "n": "unitless", "w": "length", "half": "length"}
    assert d.params["half"] == pytest.approx(25.4)


def test_undo_and_transactions():
    d = plate()
    v0 = d.volume()
    d.set(t="10 mm")
    assert d.volume() == pytest.approx(2 * v0)
    assert d.undo()
    assert d.volume() == pytest.approx(v0)
    with pytest.raises(cc.OpError):
        with d.transaction("bad"):
            d.set(w="50 mm")
            d.set(h="nope +")
    assert d.params["w"] == pytest.approx(40)   # the whole transaction was undone


def test_cut_through_all_and_profiles():
    d = plate()
    s = d.sketch("holes", "XY")
    for x in (-15, 15):
        s.circle((x, 0), r=2)
    assert len(s.profiles()) == 2
    d.extrude("drill", s, extent="all", op="cut", direction="symmetric")
    assert d.volume() == pytest.approx(plate_volume(40, 24, 5, 8) - 2 * math.pi * 4 * 5)


def test_profile_by_point():
    d = cc.Design(show=False)
    s = d.sketch(plane="XY")
    s.circle((0, 0), r=10)
    s.circle((10, 0), r=10)
    d.extrude("lens", s, 1, profiles=[(5, 0)])
    lens = 2 * 100 * math.acos(0.5) - 5 * math.sqrt(300)
    assert d.volume() == pytest.approx(lens, rel=1e-4)


def test_planes_and_two_sided():
    d = cc.Design(show=False)
    d.plane("up", base="XY", offset="10 mm")
    s = d.sketch("sq", "up")
    s.rect((0, 0), (10, 10))
    d.extrude("block", s, 3, direction="two", distance2=2)
    b = d.bodies[0]
    assert b["bbox"][0][2] == pytest.approx(8)
    assert b["bbox"][1][2] == pytest.approx(13)


def test_errors_and_warnings():
    d = plate()
    d.set(w="0 mm")                       # zero-length lines: warned (left out), the sketch still edits
    assert "base" in d.errors and any("zero length" in m for m in d.errors["base"])
    d.undo()
    assert d.errors == {}
    with pytest.raises(cc.OpError):
        d.param("mm", 3)                  # reserved
    with pytest.raises(cc.OpError):
        d.extrude("again", "base", "missing_param")


def test_rename_delete_and_rollback():
    d = plate()
    d.rename_param("w", "width")
    assert "width" in d.params
    d.rollback("base")
    assert d.bodies == []
    d.rollback(None)
    assert len(d.bodies) == 1
    d.delete("plate")
    assert d.bodies == []


def test_save_open(tmp_path):
    d = plate()
    path = tmp_path / "plate.ccd"
    d.save(path)
    d2 = cc.open(path, show=False)
    assert d2.volume() == pytest.approx(d.volume())
    assert d2.timeline() == d.timeline()


def test_app_is_absent_headless():
    assert not cc.app.available()
    with pytest.raises(RuntimeError):
        cc.app.design()


def test_body_opacity():
    d = plate()
    body = d.bodies[0]["name"]
    d.opacity(body, 0.4)
    assert d.bodies[0]["opacity"] == pytest.approx(0.4)
    d.undo()
    assert d.bodies[0]["opacity"] == pytest.approx(1.0)
    with pytest.raises(cc.OpError):
        d.opacity(body, 2)

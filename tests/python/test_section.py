import cleancad as cc
import pytest


@pytest.fixture
def plate():
    d = cc.Design("s", show=False)
    s = d.sketch("base", "XY")
    s.rect((-20, -10), (20, 10))
    d.extrude("plate", s, "10 mm")
    return d


def test_kept_undone_saved_and_not_on_the_timeline(plate, tmp_path):
    d = plate
    n = len(d.timeline())
    sid = d.section("S1", "YZ", offset=5)
    assert [s["name"] for s in d.sections] == ["S1"] and len(d.timeline()) == n
    d.edit_section("S1", offset=8, flip=True)
    assert d.sections[0]["offset"] == 8 and d.sections[0]["flip"] is True
    d.undo()
    assert d.sections[0]["offset"] == 5
    path = str(tmp_path / "s.ccd")
    d.save(path)
    assert cc.open(path).sections[0]["id"] == sid
    d.edit_section(sid, name="Mid")
    assert d.sections[0]["name"] == "Mid"
    d.delete_section("Mid")
    assert d.sections == []
    d.undo()
    assert len(d.sections) == 1


def test_planes_it_takes(plate):
    d = plate
    d.plane("P", base="XY", offset="4 mm")
    assert d.sections == []
    d.section("from_plane", "P")
    assert d.sections[-1]["plane"] == d._feature("P")["id"]
    top = d.faces("Body1").normal("+Z").max("Z").first
    d.section("from_face", top)
    assert isinstance(d.sections[-1]["plane"], dict)   # a persistent reference
    with pytest.raises(Exception, match="plane"):
        d._op("section.add", plane="nothing")
    with pytest.raises(Exception, match="plane"):
        d._op("section.add", plane=5)
    with pytest.raises(Exception, match="no section"):
        d.delete_section("nope")


def test_a_round_face_is_refused():
    d = cc.Design("r", show=False)
    s = d.sketch("c", "XY")
    s.circle((0, 0), d="10 mm")
    d.extrude("rod", s, "10 mm")
    with pytest.raises(Exception, match="flat"):
        d.section("x", d.faces("Body1").type("cylinder").first)


def test_a_plane_fixed_in_the_world(plate):
    d = plate
    d._op("section.add", plane={"point": [1, 2, 3], "normal": [0, 0, 2]}, offset=1)
    assert d.sections[-1]["plane"]["normal"] == [0, 0, 2]
    with pytest.raises(Exception, match="plane"):
        d._op("section.add", plane={"point": [0, 0, 0], "normal": [0, 0, 0]})


# ---- Zonal (SolidWorks' Section Method)

def _left(d, sid):
    return sum(z["volume"] for z in d.section_zones(sid) if not z["removed"])


def test_zonal_a_quarter_out(plate):
    d = plate   # 40 x 20 x 10, centred on the origin in X and Y
    whole = d.measure("Body1")["volume"]
    n = len(d.timeline())
    sid = d.section("Z", ["YZ", "XZ"], zones=["++"])
    s = d.sections[-1]
    assert s["method"] == "zonal" and s["removed"] == ["++"] and len(s["planes"]) == 2 and len(d.timeline()) == n
    assert s["plane"] == "YZ"   # (what knows only planar sections sees the first)
    zones = d.section_zones(sid)
    assert sorted(z["signs"] for z in zones) == ["++", "+-", "-+", "--"]
    for z in zones:
        assert z["volume"] == pytest.approx(whole / 4, rel=1e-6)
        # Its callout: in the model, in its quarter (XZ's normal is -Y: '+' past it is y < 0).
        x, y, h = z["at"]
        assert (x > 0) == (z["signs"][0] == "+") and (y < 0) == (z["signs"][1] == "+") and 0 < h < 10
        assert abs(x) == pytest.approx(10, abs=1e-4) and abs(y) == pytest.approx(5, abs=1e-4)
        assert z["removed"] == (z["signs"] == "++")
    assert _left(d, sid) == pytest.approx(whole * 3 / 4, rel=1e-6)
    # Another zone too: half of it left.
    d.edit_section(sid, zones=["++", "+-"])
    assert d.sections[-1]["removed"] == ["++", "+-"]
    assert _left(d, sid) == pytest.approx(whole / 2, rel=1e-6)
    d.undo()
    assert d.sections[-1]["removed"] == ["++"]


def test_zonal_offsets_move_the_planes_not_the_zones(plate, tmp_path):
    d = plate
    whole = d.measure("Body1")["volume"]
    sid = d.section("Z", ["YZ", "XZ"], offset=[10, 0], zones=["-+"])
    zones = {z["signs"]: z for z in d.section_zones(sid)}
    assert zones["-+"]["volume"] == pytest.approx(30 * 10 * 10, rel=1e-6)   # x < 10, y < 0
    d.edit_section(sid, offset=[-10, 0])
    assert [p["offset"] for p in d.sections[-1]["planes"]] == [-10, 0] and d.sections[-1]["removed"] == ["-+"]
    zones = {z["signs"]: z for z in d.section_zones(sid)}
    assert zones["-+"]["volume"] == pytest.approx(10 * 10 * 10, rel=1e-6)
    assert _left(d, sid) == pytest.approx(whole - 1000, rel=1e-6)
    path = str(tmp_path / "z.ccd")
    d.save(path)
    e = cc.open(path)
    assert e.sections[-1]["method"] == "zonal" and e.sections[-1]["removed"] == ["-+"]
    assert [p["offset"] for p in e.sections[-1]["planes"]] == [-10, 0]


def test_zonal_three_planes_an_octant(plate):
    d = plate
    whole = d.measure("Body1")["volume"]
    d.plane("Mid", base="XY", offset="5 mm")
    top = d.faces("Body1").normal("+Z").max("Z").first
    sid = d.section("Oct", ["YZ", "XZ", "Mid"])   # no zones: the one on every normal's side
    assert d.sections[-1]["removed"] == ["+++"]
    assert len(d.section_zones(sid)) == 8
    assert _left(d, sid) == pytest.approx(whole * 7 / 8, rel=1e-6)
    # A face for a plane: kept as a persistent reference, its normal out of the body.
    d.edit_section(sid, plane=["YZ", "XZ", top], offset=[0, 0, -5])
    assert isinstance(d.sections[-1]["planes"][2]["plane"], dict)
    assert d.sections[-1]["removed"] == ["+++"]   # (three planes still: the zones kept)
    assert _left(d, sid) == pytest.approx(whole * 7 / 8, rel=1e-6)
    # Fewer planes: zones that don't fit go, and with none left the default.
    d.edit_section(sid, plane=["YZ", "XZ"])
    assert d.sections[-1]["removed"] == ["++"]


def test_zonal_refusals_and_switching(plate):
    d = plate
    with pytest.raises(Exception, match="zone"):
        d.section("Z", ["YZ", "XZ"], zones=["+"])
    with pytest.raises(Exception, match="zone"):
        d.section("Z", ["YZ", "XZ"], zones=["+x"])
    with pytest.raises(Exception, match="planes"):
        d._op("section.add", method="zonal", planes=[])
    with pytest.raises(Exception, match="method"):
        d._op("section.add", method="spiral", plane="XY")
    with pytest.raises(Exception):
        d.section("Z", ["YZ", "nothing_here_at_all"])
    with pytest.raises(Exception, match=r"planes\[1\]"):
        d._op("section.add", planes=["YZ", "nothing_here_at_all"])
    sid = d.section("P", "YZ")
    with pytest.raises(Exception, match="planar"):
        d.section_zones(sid)
    # Planar to zonal: its plane is the first; and back.
    sid = d.section("S", "XZ", offset=2)
    d.edit_section(sid, method="zonal")
    s = d.sections[-1]
    assert s["method"] == "zonal" and s["planes"] == [{"plane": "XZ", "offset": 2}] and s["removed"] == ["+"]
    d.edit_section(sid, method="planar")
    assert "method" not in d.sections[-1] and d.sections[-1]["plane"] == "XZ"

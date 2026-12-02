import math

import cleancad as cc
import pytest


@pytest.fixture
def plate():
    d = cc.Design("m", show=False)
    s = d.sketch("base", "XY")
    s.rect((-20, -10), (20, 10))
    s.circle((10, 0), d="6 mm")
    d.extrude("plate", s, "10 mm")
    s2 = d.sketch("other", "XY")
    s2.rect((35, -10), (45, 10))
    d.extrude("block", s2, "10 mm", op="new")
    return d


def test_one_thing(plate):
    d = plate
    top = d.faces("Body1").normal("+Z").max("Z").first
    m = d.measure(top)
    assert m["type"] == "plane" and m["area"] == pytest.approx(800 - math.pi * 9)
    m = d.measure(d.faces("Body1").type("cylinder").first)
    assert m["diameter"] == pytest.approx(6)
    m = d.measure("Body1")
    assert m["kind"] == "body" and m["volume"] == pytest.approx((800 - math.pi * 9) * 10)
    assert m["bbox"][1][0] - m["bbox"][0][0] == pytest.approx(40, abs=1e-3)
    m = d.measure(d.edges("Body1").type("circle").first)
    assert m["radius"] == pytest.approx(3) and m["length"] == pytest.approx(6 * math.pi)


def test_two_things(plate):
    d = plate
    m = d.measure("Body1", "Body2")
    assert m["distance"] == pytest.approx(15) and m["dx"] == pytest.approx(15) and m["dy"] == pytest.approx(0)
    top = d.faces("Body1").normal("+Z").max("Z").first
    side = d.faces("Body1").normal("+X").max("X").first
    assert d.measure(top, side)["angle"] == pytest.approx(90)
    assert d.measure(top, d.faces("Body1").normal("-Z").min("Z").first)["distance"] == pytest.approx(10)
    edge = d.edges("Body1").parallel("Z").first
    assert d.measure(edge, top)["angle"] == pytest.approx(90)
    hole = d.faces("Body1").type("cylinder").first
    assert d.measure(hole, side)["angle"] == pytest.approx(0)
    assert d.measure(hole, "Z")["center_distance"] == pytest.approx(10)


def test_references_and_refusals(plate):
    d = plate
    s = d.sketch_of("base")
    line = next(c for c in s.curves if s.curves[c].get("type") == "line") if isinstance(s.curves, dict) else s.curves[0]["id"]
    assert d.measure(s.ref(line))["type"] == "line"
    assert d.measure("O", "XY")["distance"] == pytest.approx(0)
    assert d.measure("Body2", "YZ")["distance"] == pytest.approx(35)
    with pytest.raises(KeyError):
        d.measure("nothing")
    with pytest.raises(Exception, match="no face"):
        d.measure(("Body1", "face", 999))


def test_remove_takes_a_body_out_from_there_on(plate):
    d = plate
    d.remove("gone", ["Body2"])
    assert [b["name"] for b in d.bodies] == ["Body1"]
    assert d.timeline()[-1][1] == "remove"
    d.undo()
    assert len(d.bodies) == 2
    d.remove("none", [])
    assert "none" in d.errors


def test_an_occurrence_is_measured_where_it_is():
    d = cc.Design("o", show=False)
    p = d.component("Part")
    d.activate(p)
    s = d.sketch("sk", "XY")
    s.rect((0, 0), (10, 10))
    d.extrude("e", s, "10 mm")
    d.activate(None)
    q = d.occurrence(p, transform=(100, 0, 0))
    body = d.bodies[0]["name"]
    near = d.faces(body, occurrence=p).normal("+X").max("X").first
    far = d.faces(body, occurrence=q).normal("-X").min("X").first
    # 10 wide, the second 100 along: 90 between the first's far side and the second's near side.
    assert d.measure(near, far)["distance"] == pytest.approx(90)
    d.move_occurrence(q, x=50)
    assert d.measure(near, far)["distance"] == pytest.approx(40)
    assert d.measure(near)["centroid"][0] == pytest.approx(10)
    assert d.measure(far)["centroid"][0] == pytest.approx(50)


def test_interference():
    d = cc.Design("i", show=False)
    for name, x0, x1 in (("a", 0, 20), ("b", 15, 35), ("c", 35, 55)):
        s = d.sketch(name + "_s", "XY")
        s.rect((x0, 0), (x1, 20))
        d.extrude(name, s, "10 mm", op="new")
    hits = d.interference()
    assert len(hits) == 1 and hits[0]["volume"] == pytest.approx(5 * 20 * 10)
    assert d.interference(["Body2", "Body3"]) == []   # they only touch
    with pytest.raises(KeyError):
        d.interference(["nope"])


def test_appearance_is_kept_undone_and_follows_faces(plate, tmp_path):
    d = plate
    d.appearance("Body1", "#c9a44c", name="Brass")
    assert d.body("Body1")["color"] == "#c9a44c" and d.body("Body1")["appearance"] == "Brass"
    assert d.body("Body2")["color"] is None
    top = d.faces("Body1").normal("+Z").max("Z").first
    d.appearance(top, "#a3262a")
    d.appearance(top, "#123456")
    faces = d._definition()["faceAppearance"]
    assert len(faces) == 1 and faces[0]["color"] == "#123456"
    d.edit("plate", distance="20 mm")
    assert d.resolve(faces[0]["face"])["topo"] == [d.faces("Body1").normal("+Z").max("Z").first["topo"]]
    path = str(tmp_path / "a.ccd")
    d.save(path)
    assert cc.open(path).body("Body1")["color"] == "#c9a44c"
    d.appearance("Body1", None)
    assert d.body("Body1")["color"] is None
    d.undo()
    assert d.body("Body1")["color"] == "#c9a44c"
    with pytest.raises(Exception, match="color"):
        d.appearance("Body1", "red")
    with pytest.raises(Exception, match="no body"):
        d._op("appearance.set", bodies=["nope"], color="#000000")

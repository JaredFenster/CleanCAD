"""Persistent naming: edit upstream, every downstream reference still lands on the right edge /
face (docs/phase4/NAMING.md)."""

import math

import pytest

import cleancad as cc


def plate(w="40 mm", h="24 mm", t="5 mm", hd="8 mm"):
    d = cc.Design("plate", show=False)
    d.param("w", w)
    d.param("h", h)
    d.param("t", t)
    d.param("hd", hd)
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), "w", "h")
    s.circle((0, 0), d="hd")
    d.extrude("plate", s, "t")
    return d


def hows(d, feature):
    return [r["how"] for r in d.refs(feature)]


def corners_ok(d, feature, w, h, r):
    """Every vertical fillet face is a quarter cylinder of radius r in one of the four corners."""
    faces = d.faces().created_by(d, feature).type("cylinder")
    assert len(faces) == 4
    seen = set()
    for f in faces:
        assert f["r"] == pytest.approx(r)
        x, y = f["c"][0], f["c"][1]
        sx, sy = (1 if x > 0 else -1), (1 if y > 0 else -1)
        # The arc's centroid: axis at (w/2 - r, h/2 - r), offset outward by 2r/pi on each axis.
        assert abs(x) == pytest.approx(w / 2 - r + 2 * r / math.pi, abs=1e-6)
        assert abs(y) == pytest.approx(h / 2 - r + 2 * r / math.pi, abs=1e-6)
        seen.add((sx, sy))
    assert len(seen) == 4


def test_names_follow_sketch_curves():
    d = plate()
    names = sorted(n for f in d.faces() for n in f["names"])
    fid = d._feature("plate")["id"]
    assert fid + ":start" in names and fid + ":end" in names
    assert sum(1 for n in names if n.startswith(fid + ":side.")) == 5   # 4 sides and the hole
    # Editing values keeps every name.
    d.set(w="70 mm", hd="12 mm")
    assert sorted(n for f in d.faces() for n in f["names"]) == names


def test_fillet_survives_dimension_edits():
    d = plate()
    d.fillet("F1", d.edges().parallel("Z").where(lambda e: abs(e["c"][0]) > 1), "3 mm")
    assert d.errors == {}
    corners_ok(d, "F1", 40, 24, 3)
    for w, h, t in ((60, 24, 5), (60, 40, 5), (30, 20, 12)):
        d.set(w="%d mm" % w, h="%d mm" % h, t="%d mm" % t)
        assert d.errors == {}
        assert hows(d, "F1") == ["name"] * 4
        corners_ok(d, "F1", w, h, 3)


def test_fillet_survives_upstream_features():
    """A pocket inserted before the fillet adds faces and edges (every index shifts)."""
    d = plate()
    corners = d.edges().parallel("Z").where(lambda e: abs(e["c"][0]) > 1)
    d.fillet("F1", corners, "2 mm")
    faces_before = len(d.faces())
    # A pocket and a second hole, inserted after the plate and before the fillet.
    s2 = d.sketch("pocket_sk", "XY", after="plate")
    s2.rect((-15, -6), (-5, 6))
    s2.circle((12, 0), r="2 mm")
    v0 = d.volume()
    d.extrude("pocket", s2, "2 mm", op="cut", after="pocket_sk")
    assert d.errors == {}
    assert d.volume() < v0
    assert hows(d, "F1") == ["name"] * 4
    assert len(d.faces()) > faces_before + 4   # the topology really changed; the names held
    corners_ok(d, "F1", 40, 24, 2)
    # Suppress, unsuppress, edit the pocket: still right.
    d.suppress("pocket")
    corners_ok(d, "F1", 40, 24, 2)
    d.suppress("pocket", False)
    d.set(w="50 mm")
    corners_ok(d, "F1", 50, 24, 2)
    assert hows(d, "F1") == ["name"] * 4


def test_chamfer_on_hole_follows_its_diameter():
    d = plate()
    rim = d.edges().type("circle").max("Z").radius(4)
    assert len(rim) == 1
    d.chamfer("C1", rim, "1 mm")
    for hd in (8, 14, 5):
        d.set(hd="%d mm" % hd)
        assert d.errors == {}
        cones = d.faces().created_by(d, "C1").type("cone")
        assert len(cones) == 1
        # The cone's axis is the hole's (the Z axis through the origin).
        assert cones[0]["c"][0] == pytest.approx(0, abs=1e-6)
        assert cones[0]["c"][1] == pytest.approx(0, abs=1e-6)
        assert hows(d, "C1") == ["name"]


def test_split_edge_takes_every_piece():
    """A slot cut across the front edge splits it: the fillet keeps the whole edge (both pieces)."""
    d = plate()
    front_top = d.edges().parallel("X").min("Y").max("Z")
    assert len(front_top) == 1
    d.fillet("F1", front_top, "1 mm")
    v0 = d.volume()
    s2 = d.sketch("slot_sk", "XY", after="plate")
    s2.rect((-2, -20), (2, 0))
    d.extrude("slot", s2, "10 mm", op="cut", after="slot_sk")
    assert d.errors == {}
    r = d.refs("F1")[0]
    assert r["how"] == "name"
    assert len(r["topo"]) == 2           # both pieces of the split edge
    assert len(d.faces().created_by(d, "F1").type("cylinder")) == 2
    assert d.volume() < v0


def test_lost_reference_warns_then_fails():
    d = plate()
    d.fillet("F1", d.edges().type("circle").radius(4).max("Z"), "1 mm")
    assert d.errors == {}
    # Redraw the hole as a new curve: its name is gone, but a hole of the same size is where it was.
    s = d.sketch_of("base")
    hole = [c for c in s.curves if c["type"] == "circle"][0]
    s.delete(hole["id"])
    s.circle((0, 0), d="hd")
    assert d.timeline()[-1][2] == "warning"
    assert hows(d, "F1") == ["geometry"]
    # Remove the hole entirely: the fillet has nothing left.
    s.delete([c for c in s.curves if c["type"] == "circle"][0]["id"])
    assert d.timeline()[-1][2] == "error"
    assert hows(d, "F1") == ["lost"]


def test_references_survive_save_and_journal(tmp_path):
    d = plate()
    d.fillet("F1", d.edges().parallel("Z").where(lambda e: abs(e["c"][0]) > 1), "2 mm")
    p = tmp_path / "part.ccd"
    d.save(p)
    e = cc.open(p, show=False)
    assert e.errors == {}
    assert e.volume() == pytest.approx(d.volume())
    e.set(w="55 mm")
    corners_ok(e, "F1", 55, 24, 2)


def test_selection_items_and_stored_refs():
    d = plate()
    e = d.edges().parallel("Z").where(lambda e: abs(e["c"][0]) > 1)[0]
    item = {"body": e["body"], "kind": "edge", "index": 3, "topo": e["topo"]}   # cc.app.selection()'s shape
    ref = d.ref(item)
    assert "edge" in ref and ref["edge"]["faces"]
    d.fillet("F1", [ref], "2 mm")
    d.fillet("F2", [(e["body"], "edge", d.edges().parallel("Z").where(lambda e: abs(e["c"][0]) > 1)[1]["topo"])], "1 mm")
    assert d.errors == {}
    assert d.resolve(ref)["how"] in ("name", "context", "geometry", "lost")   # (context: the fillet's edge on the faces it was between)


def test_preview_does_not_commit():
    d = plate()
    n = len(d.timeline())
    info = d.fillet("F1", d.edges().parallel("Z").where(lambda e: abs(e["c"][0]) > 1), "2 mm", preview=True)
    assert info["timeline"][-1]["name"] == "F1"
    assert info["timeline"][-1]["status"] == "ok"
    assert len(d.timeline()) == n
    assert info["bodies"][0]["volume"] < d.volume()


def test_sketch_projection_follows_its_edge():
    d = plate()
    front = d.edges().parallel("X").min("Y").max("Z").first
    s = d.sketch("proj", "XY")
    j = s.project(front["body"], edges=[front["topo"]])
    data = d._feature("proj")["data"]["projections"][0]
    assert isinstance(data["edges"][0], dict)   # stored as a persistent reference

    def projected_length():
        lines = [c for c in s.curves if c.get("projected")]
        assert len(lines) == 1
        p0, p1 = (s.points[lines[0][k]] for k in ("p0", "p1"))
        return math.dist(p0, p1)

    assert projected_length() == pytest.approx(40)
    # A pocket inserted upstream (every index moves), then a wider plate.
    s2 = d.sketch("pocket_sk", "XY", after="plate")
    s2.rect((-15, -6), (-5, 6))
    d.extrude("pocket", s2, "2 mm", op="cut", after="pocket_sk")
    d.set(w="64 mm")
    assert d.errors == {}
    assert projected_length() == pytest.approx(64)
    del j

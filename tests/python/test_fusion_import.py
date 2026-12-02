"""cc.fusion: a Fusion timeline rebuilt here. A hand-written export for the importer, and the exporter itself run against a stand-in for Fusion's API
(fake_adsk.py). Neither says anything about Fusion itself: this is everything that can be checked without it."""
import importlib
import json
import os
import socket
import sys
import threading

import pytest

import cleancad as cc

sys.path.insert(0, os.path.dirname(__file__))
import fake_adsk as fa  # noqa: E402


def write(folder, data):
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(str(folder), "export.json"), "w", encoding="utf-8") as f:
        json.dump(data, f)
    return str(folder)


def export(timeline, parameters=(), bodies=None, **more):
    return dict({"format": "cleancad-fusion-export", "version": 1, "name": "Part", "units": "mm", "parameters": list(parameters), "timeline": timeline,
                 "occurrences": [], "final": {"bodies": bodies or []}}, **more)


def plate_sketch(name="Sketch1", w=80, h=40):
    x, y = w / 2, h / 2
    return {"index": 0, "name": name, "type": "sketch", "fusion_type": "Sketch", "sketch": {
        "frame": {"origin": [0, 0, 0], "x": [1, 0, 0], "y": [0, 1, 0], "normal": [0, 0, 1]},
        "points": {"p1": {"at": [-x, -y]}, "p2": {"at": [x, -y]}, "p3": {"at": [x, y]}, "p4": {"at": [-x, y]}, "p5": {"at": [0, 0]}},
        "curves": [{"id": "c1", "type": "line", "p0": "p1", "p1": "p2"}, {"id": "c2", "type": "line", "p0": "p2", "p1": "p3"},
                   {"id": "c3", "type": "line", "p0": "p3", "p1": "p4"}, {"id": "c4", "type": "line", "p0": "p4", "p1": "p1"},
                   {"id": "c5", "type": "circle", "center": "p5", "radius": 8.0}],
        "loose": [], "texts": [], "dropped": [],
        "constraints": [{"type": "horizontal", "refs": ["c1"]}, {"type": "vertical", "refs": ["c2"]}, {"type": "horizontal", "refs": ["c3"]},
                        {"type": "vertical", "refs": ["c4"]}, {"type": "coincident", "refs": ["p5", "p5"]}],
        "dimensions": [{"type": "distance", "refs": ["c1", None], "value": w, "param": "d1", "expression": "width", "unit": "mm"},
                       {"type": "distance", "refs": ["c2", None], "value": h, "param": "d2", "expression": "width / 2", "unit": "mm"},
                       {"type": "diameter", "refs": ["c5"], "value": 16.0, "param": "d3", "expression": "16 mm", "unit": "mm"}]}}


def extrude_item(name="Extrude1", sketch="Sketch1", area=80 * 40 - 3.14159265 * 64, centroid=(-20, 0), depth=10.0, expression="thick", param="d4", volume=None, direction="one", op="new"):
    row = {"index": 1, "name": name, "type": "extrude", "fusion_type": "ExtrudeFeature", "data": {
        "profiles": [{"sketch": sketch, "area": area, "centroid": list(centroid)}], "op": op, "direction": direction,
        "side1": {"kind": "distance", "value": depth, "param": param, "expression": expression, "unit": "mm"}}}
    if volume is not None:
        row["after"] = [{"name": "Body1", "volume": volume, "area": 0, "component": "Part"}]
    return row


PARAMS = [{"name": "width", "expression": "80 mm", "value": 80.0, "unit": "mm", "comment": "across", "favorite": True},
          {"name": "thick", "expression": "10 mm", "value": 10.0, "unit": "mm", "comment": "", "favorite": False}]
PLATE_VOLUME = (80 * 40 - 3.14159265358979 * 64) * 10


def test_a_sketch_and_an_extrude_stay_parametric(tmp_path):
    folder = write(tmp_path, export([plate_sketch(), extrude_item(volume=PLATE_VOLUME)], PARAMS, [{"name": "Body1", "volume": PLATE_VOLUME, "area": 0, "component": "Part"}]))
    d, report = cc.fusion.load(folder)
    assert report["counts"] == {"rebuilt": 2}, report
    assert report["volume"]["ok"], report["volume"]
    assert d.params["width"] == pytest.approx(80)
    names = {p["name"]: p for p in d.parameters()}
    assert "d1" in names and "d4" in names, list(names)
    s = d.sketch_of("Sketch1")
    assert len(s.curves) == 5
    assert report["items"][0]["detail"]["curves"] == 5
    # Fusion's parameters drive it: change one, the model follows, through Fusion's own expressions.
    d.set(width="100 mm")
    assert not d.errors, d.errors
    b = d.bodies[0]
    assert b["bbox"][1][0] - b["bbox"][0][0] == pytest.approx(100, abs=1e-3)
    assert b["bbox"][1][1] - b["bbox"][0][1] == pytest.approx(50, abs=1e-3), "h = width / 2 came across"
    d.set(thick="4 mm")
    assert d.bodies[0]["bbox"][1][2] - d.bodies[0]["bbox"][0][2] == pytest.approx(4, abs=1e-3)


def test_a_sketch_on_a_plane_of_its_own(tmp_path):
    item = plate_sketch()
    item["sketch"]["frame"] = {"origin": [0, 0, 25], "x": [1, 0, 0], "y": [0, 1, 0], "normal": [0, 0, 1]}
    folder = write(tmp_path, export([item, extrude_item(volume=PLATE_VOLUME)], PARAMS))
    d, report = cc.fusion.load(folder)
    assert report["counts"] == {"rebuilt": 2}, report
    lo, hi = d.bodies[0]["bbox"]
    assert lo[2] == pytest.approx(25, abs=1e-3) and hi[2] == pytest.approx(35, abs=1e-3)


def test_the_volume_after_it_settles_which_way_an_extrude_goes(tmp_path):
    # With a real solid below the plane, a cut only removes anything going down: positive in Fusion's sense, wrong in ours.
    base = plate_sketch("Base")
    base["sketch"]["curves"] = base["sketch"]["curves"][:4]
    base["sketch"]["dimensions"] = []
    block = extrude_item("Block", "Base", area=3200, centroid=(0, 0), depth=10, param="", expression="", volume=32000)
    block["data"]["side1"]["value"] = -10.0
    pocket = plate_sketch("Pocket", 20, 20)
    pocket["sketch"]["curves"] = pocket["sketch"]["curves"][:4]
    pocket["sketch"]["dimensions"] = []
    cut = extrude_item("Cut", "Pocket", area=400, centroid=(0, 0), depth=3, param="", expression="", op="cut", volume=32000 - 1200)
    d, report = cc.fusion.load(write(tmp_path, export([base, block, pocket, cut])))
    assert report["counts"] == {"rebuilt": 4}, report
    assert d.bodies[0]["volume"] == pytest.approx(30800, rel=1e-6)
    assert report["items"][3].get("detail", {}).get("flipped"), report["items"][3]


def test_arcs_keep_their_ends_whichever_way_they_run(tmp_path):
    item = plate_sketch()
    # A plate 40 wide with a rounded end: two lines, an arc, and a line back.
    item["sketch"].update(points={"p1": {"at": [0, -10]}, "p2": {"at": [30, -10]}, "p3": {"at": [30, 10]}, "p4": {"at": [0, 10]}, "p5": {"at": [30, 0]}},
                          curves=[{"id": "c1", "type": "line", "p0": "p1", "p1": "p2"},
                                  {"id": "c2", "type": "arc", "center": "p5", "start": "p3", "end": "p2", "mid": [40, 0], "radius": 10.0},
                                  {"id": "c3", "type": "line", "p0": "p3", "p1": "p4"}, {"id": "c4", "type": "line", "p0": "p4", "p1": "p1"}],
                          constraints=[{"type": "tangent", "refs": ["c1", "c2"]}, {"type": "horizontal", "refs": ["c1"]}],
                          dimensions=[{"type": "radius", "refs": ["c2"], "value": 10.0, "param": "d1", "expression": "10 mm", "unit": "mm"}])
    area = 600 + 3.14159265 * 50
    d, report = cc.fusion.load(write(tmp_path, export([item, extrude_item(area=area, centroid=(18, 0), depth=5, param="d2", expression="5 mm")])))
    assert report["counts"] == {"rebuilt": 2}, report
    assert "dropped" not in report["items"][0]["detail"], report["items"][0]
    assert d.bodies[0]["volume"] == pytest.approx(area * 5, rel=1e-3)


def test_edges_are_found_where_fusion_had_them(tmp_path):
    fillet = {"index": 2, "name": "Fillet1", "type": "fillet", "fusion_type": "FilletFeature", "data": {"sets": [
        {"param": "d5", "expression": "2 mm * 2", "value": 4.0, "unit": "mm", "edges": [
            {"kind": "line", "length": 10.0, "ends": [[40, 20, 0], [40, 20, 10]], "mid": [40, 20, 5]},
            {"kind": "line", "length": 10.0, "ends": [[-40, 20, 10], [-40, 20, 0]], "mid": [-40, 20, 5]}]}]}}
    chamfer = {"index": 3, "name": "Chamfer1", "type": "chamfer", "fusion_type": "ChamferFeature", "data": {"sets": [
        {"param": "d6", "expression": "1 mm", "value": 1.0, "unit": "mm", "edges": [{"kind": "circle", "length": 50.3, "center": [0, 0, 10], "radius": 8.0, "mid": [8, 0, 10]}]}]}}
    d, report = cc.fusion.load(write(tmp_path, export([plate_sketch(), extrude_item(volume=PLATE_VOLUME), fillet, chamfer], PARAMS)))
    assert report["counts"] == {"rebuilt": 4}, report
    assert not d.errors
    assert d.params["d5"] == pytest.approx(4), "an expression from Fusion"
    arcs = [e for e in d.edges() if e.get("type") == "circle" and e.get("r") == pytest.approx(4)]
    assert len(arcs) >= 4


def test_an_edge_thats_not_there_fails_that_item_only(tmp_path):
    fillet = {"index": 2, "name": "Fillet1", "type": "fillet", "fusion_type": "FilletFeature", "data": {"sets": [
        {"param": "d5", "expression": "2 mm", "value": 2.0, "unit": "mm", "edges": [{"kind": "line", "length": 10.0, "ends": [[400, 20, 0], [400, 20, 10]], "mid": [400, 20, 5]}]}]}}
    later = plate_sketch("Later", 10, 10)
    later["sketch"]["curves"] = later["sketch"]["curves"][:4]
    later["sketch"]["dimensions"] = []
    d, report = cc.fusion.load(write(tmp_path, export([plate_sketch(), extrude_item(), fillet, later], PARAMS)))
    assert report["counts"] == {"rebuilt": 3, "failed": 1}, report
    failed = [r for r in report["items"] if r["status"] == "failed"][0]
    assert failed["name"] == "Fillet1" and "edge" in failed["detail"]
    assert d.bodies, "what's before and after it stands"


def test_a_constraint_that_wont_hold_is_dropped_and_said(tmp_path):
    item = plate_sketch()
    item["sketch"]["constraints"].append({"type": "vertical", "refs": ["c1"]})      # c1 is horizontal
    d, report = cc.fusion.load(write(tmp_path, export([item], PARAMS)))
    assert report["counts"] == {"rebuilt": 1}, report
    assert any("vertical" in x for x in report["items"][0]["detail"]["dropped"]), report["items"][0]


def test_a_snapshot_stands_in_for_what_couldnt_be_read(tmp_path):
    # The STEP of what Fusion's model is after the unknown feature.
    src = cc.Design("src", show=False)
    src.box("B", 30, 30, 30)
    src.export(str(tmp_path / "003_Emboss1.step"))
    snap = {"index": 2, "name": "Emboss1", "type": "snapshot", "fusion_type": "EmbossFeature", "why": "ValueError: no reader for EmbossFeature", "step": "003_Emboss1.step"}
    after = plate_sketch("After", 10, 10)
    after["sketch"]["curves"] = after["sketch"]["curves"][:4]
    after["sketch"]["dimensions"] = []
    after["sketch"]["frame"]["origin"] = [0, 0, 30]     # (on top of the snapshot's block, which rises from 0 to 30)
    top = extrude_item("Top", "After", area=100, centroid=(0, 0), depth=5, param="", expression="", op="join", volume=27000 + 500)
    d, report = cc.fusion.load(write(tmp_path, export([plate_sketch(), extrude_item(volume=PLATE_VOLUME), snap, after, top], PARAMS)))
    assert report["counts"] == {"rebuilt": 4, "snapshot": 1}, report
    live = [b for b in d.bodies if b.get("volume")]
    assert sum(b["volume"] for b in live) == pytest.approx(27000 + 500, rel=1e-3), "the snapshot replaced what was before it, and the feature after it built on it"
    assert "no reader" in report["items"][2]["detail"]["why"]


def test_suppressed_is_left_out_and_said(tmp_path):
    d, report = cc.fusion.load(write(tmp_path, export([plate_sketch(), {"name": "Old", "type": "suppressed", "fusion_type": "FilletFeature"}], PARAMS)))
    assert report["counts"] == {"rebuilt": 1, "skipped": 1}


def test_a_direct_design_comes_in_as_one_solid(tmp_path):
    src = cc.Design("src", show=False)
    src.box("B", 10, 20, 30)
    src.export(str(tmp_path / "final.step"))
    data = export([], bodies=[{"name": "B", "volume": 6000, "area": 2200, "component": "Part"}], direct=True)
    data["final"]["step"] = "final.step"
    d, report = cc.fusion.load(write(tmp_path, data))
    assert d.bodies[0]["volume"] == pytest.approx(6000, rel=1e-6)
    assert report["volume"]["ok"]


def test_the_report_says_when_the_whole_doesnt_add_up(tmp_path):
    d, report = cc.fusion.load(write(tmp_path, export([plate_sketch(), extrude_item()], PARAMS, [{"name": "Body1", "volume": 999999, "area": 0, "component": "Part"}])))
    assert report["volume"]["ok"] is False


def test_it_refuses_what_isnt_one(tmp_path):
    (tmp_path / "export.json").write_text(json.dumps({"format": "something else"}))
    with pytest.raises(ValueError):
        cc.fusion.load(tmp_path)
    (tmp_path / "export.json").write_text(json.dumps({"format": "cleancad-fusion-export", "version": 99, "timeline": []}))
    with pytest.raises(ValueError):
        cc.fusion.load(tmp_path)


def test_components_and_occurrences(tmp_path):
    occ = {"index": 0, "name": "Arm:1", "type": "component", "fusion_type": "Occurrence", "occurrence": {
        "component": "Arm", "name": "Arm:1", "transform": [1, 0, 0, 50, 0, 1, 0, 0, 0, 0, 1, 0], "grounded": False}}
    sk = plate_sketch()
    sk["component"] = "Arm"
    sk["sketch"]["curves"] = sk["sketch"]["curves"][:4]
    sk["sketch"]["dimensions"] = []
    ex = extrude_item(area=3200, centroid=(0, 0), depth=5, param="", expression="")
    ex["component"] = "Arm"
    d, report = cc.fusion.load(write(tmp_path, export([occ, sk, ex])))
    assert report["counts"] == {"rebuilt": 3}, report
    assert len(d.components) >= 2
    placed = [o for o in d.occurrences if o["name"].startswith("Arm")]
    assert placed


# ---- The exporter, against the stand-in

@pytest.fixture
def exporter():
    fa.install()
    sys.modules.pop("cleancad.fusion_exporter", None)
    module = importlib.import_module("cleancad.fusion_exporter")
    yield module
    for name in ("adsk", "adsk.core", "adsk.fusion", "cleancad.fusion_exporter"):
        sys.modules.pop(name, None)


def fake_design(tmp_path):
    """In Fusion's units (cm): a plate 8 x 4 with a 1.6 hole, 1 thick, its corners filleted, then a feature nobody reads."""
    source = cc.Design("src", show=False)

    def write_step(path):
        source.export(path)

    width = fa.param("width", "80 mm", 8.0)
    d = fa.Design("Part", [width, fa.param("thick", "10 mm", 1.0)], write_step)
    p = [fa.sketch_point(-4, -2), fa.sketch_point(4, -2), fa.sketch_point(4, 2), fa.sketch_point(-4, 2), fa.sketch_point(0, 0)]
    lines = [fa.line(p[0], p[1]), fa.line(p[1], p[2]), fa.line(p[2], p[3]), fa.line(p[3], p[0])]
    hole = fa.circle(p[4], 0.8)
    constraints = [fa.of("HorizontalConstraint", line=lines[0]), fa.of("VerticalConstraint", line=lines[1]), fa.of("HorizontalConstraint", line=lines[2]),
                   fa.of("VerticalConstraint", line=lines[3]), fa.of("SomeNewConstraint")]
    dims = [fa.of("SketchLinearDimension", parameter=fa.param("d1", "width", 8.0), entityOne=lines[0].startSketchPoint, entityTwo=lines[0].endSketchPoint, orientation=1, isDriving=True),
            fa.of("SketchLinearDimension", parameter=fa.param("d2", "width / 2", 4.0), entityOne=lines[1].startSketchPoint, entityTwo=lines[1].endSketchPoint, orientation=2, isDriving=True),
            fa.of("SketchDiameterDimension", parameter=fa.param("d3", "16 mm", 1.6), entity=hole, isDriving=True)]
    sketch = fa.make_sketch("Sketch1", p, lines, [hole], constraints=constraints, dimensions=dims)
    d.add(sketch, "Sketch1")
    extrude = fa.of("ExtrudeFeature", profile=fa.profile(sketch, 32 - 3.14159265358979 * 0.64, -2.0, 0.0), operation=3, extentType=0,
                    extentOne=fa.of("DistanceExtentDefinition", distance=fa.param("d4", "thick", 1.0)), startExtent=fa.of("ProfilePlaneStartDefinition"),
                    bodies=fa.Coll([fa.body("Body1", 32 - 3.14159265358979 * 0.64)]), parentComponent=fa.Thing(name="Part"))
    d.add(extrude, "Extrude1")
    fillet = fa.of("FilletFeature", edgeSets=fa.Coll([fa.of("ConstantRadiusFilletEdgeSet", radius=fa.param("d5", "4 mm", 0.4), edges=fa.Coll([
        fa.edge("Line3D", (4, 2, 0), (4, 2, 1), length=1.0, mid=(4, 2, 0.5))]))]), bodies=fa.Coll(), parentComponent=fa.Thing(name="Part"))
    d.add(fillet, "Fillet1")
    d.add(fa.of("EmbossFeature", parentComponent=fa.Thing(name="Part")), "Emboss1")
    return d, source


def test_the_exporter_converts_and_walks(exporter, tmp_path):
    d, source = fake_design(tmp_path)
    source.box("B", 10, 10, 10)
    marker = d.timeline.markerPosition
    summary = exporter.export(str(tmp_path / "out"), d)
    assert summary["items"] == 4
    data = json.load(open(summary["path"], encoding="utf-8"))
    assert data["format"] == "cleancad-fusion-export"
    assert d.timeline.markerPosition == marker, "the marker goes back where it was"
    sketch, extrude, fillet, emboss = data["timeline"]
    assert sketch["type"] == "sketch"
    assert sketch["sketch"]["points"]["p1"]["at"] == pytest.approx([-40, -20]), "cm to mm"
    circle = [c for c in sketch["sketch"]["curves"] if c["type"] == "circle"][0]
    assert circle["radius"] == pytest.approx(8)
    assert [k["value"] for k in sketch["sketch"]["dimensions"]] == pytest.approx([80, 40, 16])
    assert "SomeNewConstraint" in sketch["sketch"]["dropped"], "one it doesn't know is said, and the sketch still comes"
    assert extrude["type"] == "extrude"
    assert extrude["data"]["side1"]["value"] == pytest.approx(10)
    assert extrude["data"]["profiles"][0]["area"] == pytest.approx(3200 - 3.14159265358979 * 64)
    assert fillet["data"]["sets"][0]["value"] == pytest.approx(4)
    assert fillet["data"]["sets"][0]["edges"][0]["ends"][0] == pytest.approx([40, 20, 0])
    assert emboss["type"] == "snapshot" and "no reader" in emboss["why"]
    assert os.path.exists(str(tmp_path / "out" / emboss["step"]))
    assert os.path.exists(str(tmp_path / "out" / "final.step"))
    assert data["parameters"][0]["name"] == "width" and data["parameters"][0]["value"] == pytest.approx(80)


def test_inputs_are_read_with_the_marker_before_the_feature(exporter, tmp_path):
    d, source = fake_design(tmp_path)
    source.box("B", 10, 10, 10)
    exporter.export(str(tmp_path / "out"), d)
    rolls = dict()
    for name, before in d.timeline.rolls:
        rolls.setdefault(name, []).append(before)
    assert rolls["Extrude1"][0] is True and rolls["Extrude1"][-1] is False
    assert rolls["Sketch1"] == [False]


def test_a_reader_that_trips_falls_back_to_step(exporter, tmp_path):
    d, source = fake_design(tmp_path)
    source.box("B", 10, 10, 10)
    # A property the API doesn't have after all: the extrude's profile raises.
    extrude = d.timeline.items[1].entity
    del extrude.profile
    summary = exporter.export(str(tmp_path / "out"), d)
    data = json.load(open(summary["path"], encoding="utf-8"))
    row = data["timeline"][1]
    assert row["type"] == "snapshot"
    assert "profile" in row["why"]
    assert os.path.exists(str(tmp_path / "out" / row["step"]))


def test_exporter_to_importer_end_to_end(exporter, tmp_path):
    d, source = fake_design(tmp_path)
    # What Fusion would have written after the Emboss: this design's model, built the plain way.
    s = source.sketch("x", "XY")
    s.rect_center((0, 0), 80, 40)
    source.extrude("E", s, 10)
    out = tmp_path / "out"
    exporter.export(str(out), d)
    built, report = cc.fusion.load(out)
    assert report["counts"].get("failed", 0) == 0, report
    assert report["counts"]["snapshot"] == 1 and report["counts"]["rebuilt"] == 3, report
    assert built.bodies


# ---- Step by step: the volume after each item there and here

def test_the_report_finds_the_first_step_that_diverges(tmp_path):
    src = cc.Design("src", show=False)
    src.box("B", 30, 30, 30)
    for folder in (tmp_path, tmp_path / "off"):
        os.makedirs(str(folder), exist_ok=True)
        src.export(str(folder / "003_Emboss1.step"))
    snap = {"index": 2, "name": "Emboss1", "type": "snapshot", "fusion_type": "EmbossFeature", "why": "no reader", "step": "003_Emboss1.step",
            "after": [{"name": "Body1", "volume": 27000, "area": 0, "component": "Part"}], "volume": 27000}
    after = plate_sketch("After", 10, 10)
    after["sketch"]["curves"] = after["sketch"]["curves"][:4]
    after["sketch"]["dimensions"] = []
    after["sketch"]["frame"]["origin"] = [0, 0, 30]

    def timeline(top_volume):
        sketch = dict(plate_sketch(), after=[], volume=0.0)
        top = extrude_item("Top", "After", area=100, centroid=(0, 0), depth=5, param="", expression="", op="join", volume=top_volume)
        return [sketch, extrude_item(volume=PLATE_VOLUME), snap, after, top]

    d, report = cc.fusion.load(write(tmp_path, export(timeline(27500), PARAMS)))
    assert [s["feature"] for s in report["steps"]] == ["Sketch1", "Extrude1", "Emboss1", "Top"], report["steps"]
    assert all(s["ok"] for s in report["steps"]) and report["first_divergence"] is None, report["step_table"]
    assert report["steps"][1]["got"] == pytest.approx(PLATE_VOLUME, rel=1e-9)
    assert [t[2] for t in d.timeline()][-1] == "ok", "the marker back at the end"
    d, report = cc.fusion.load(write(tmp_path / "off", export(timeline(27900), PARAMS)))
    assert report["first_divergence"] == "Top"
    assert report["steps"][-1]["diff"] == pytest.approx(-400, rel=1e-6)
    assert "first divergence: Top" in repr(report["step_table"])


def test_the_exporter_records_the_volume_after_each_item(exporter, tmp_path):
    d, source = fake_design(tmp_path)
    # Fusion's model at each step (cm3): the plate, then the corner round of 0.4 off it; the Emboss changes nothing.
    plate = 32 - 3.14159265358979 * 0.64
    rounded = plate - (0.16 - 3.14159265358979 * 0.04) * 1.0
    d.timeline.items[1].after_bodies = [fa.body("Body1", plate)]
    d.timeline.items[2].after_bodies = [fa.body("Body1", rounded)]
    # What the Emboss's STEP holds: the same plate and round, built the plain way.
    s = source.sketch("x", "XY")
    s.rect_center((0, 0), 80, 40)
    s.circle((0, 0), d=16)
    source.extrude("E", s, 10)
    source.fillet("R", source.edges().parallel("Z").near((40, 20, 5)), "4 mm")
    marker = d.timeline.markerPosition
    out = tmp_path / "out"
    summary = exporter.export(str(out), d)
    assert d.timeline.markerPosition == marker
    data = json.load(open(summary["path"], encoding="utf-8"))
    volumes = [row["volume"] for row in data["timeline"]]
    assert volumes == pytest.approx([0, plate * 1000, rounded * 1000, rounded * 1000]), "cm3 to mm3, with the marker just after each"
    built, report = cc.fusion.load(out)
    assert report["counts"].get("failed", 0) == 0, report
    assert report["first_divergence"] is None, report["step_table"]
    assert len(report["steps"]) == 4
    # Fusion's round a little bigger than ours: that's where it parts.
    d.timeline.items[2].after_bodies = [fa.body("Body1", rounded - 0.1)]
    exporter.export(str(tmp_path / "out2"), d)
    built, report = cc.fusion.load(tmp_path / "out2")
    assert report["first_divergence"] == "Fillet1", report["step_table"]


# ---- The bridge

def test_pull_speaks_the_bridges_protocol(tmp_path):
    server = socket.socket()
    server.bind(("127.0.0.1", 0))
    server.listen(1)
    port = server.getsockname()[1]
    seen = {}

    def serve():
        conn, _ = server.accept()
        f = conn.makefile("rb")
        seen.update(json.loads(f.readline()))
        write(tmp_path, export([plate_sketch()], PARAMS))
        conn.sendall(json.dumps({"ok": True, "value": None, "output": "done\n"}).encode() + b"\n")
        conn.close()

    t = threading.Thread(target=serve)
    t.start()
    r = cc.fusion.pull(tmp_path, state={"port": port, "token": "secret"}, budget=30)
    t.join(5)
    server.close()
    assert seen["op"] == "exec" and seen["token"] == "secret" and seen["client"] == "cleancad"
    assert seen["budget"] == 30.0
    assert "def export(" in seen["code"] and "export(" in seen["code"].splitlines()[-1]
    assert r["items"] == 1 and r["output"] == "done\n"


def test_pull_says_what_went_wrong(tmp_path, monkeypatch):
    monkeypatch.setenv("APPDATA", str(tmp_path))
    with pytest.raises(ConnectionError):
        cc.fusion.pull(tmp_path)
    server = socket.socket()
    server.bind(("127.0.0.1", 0))
    server.listen(1)

    def serve():
        conn, _ = server.accept()
        conn.makefile("rb").readline()
        conn.sendall(json.dumps({"ok": False, "error": "no design is open"}).encode() + b"\n")
        conn.close()

    t = threading.Thread(target=serve)
    t.start()
    with pytest.raises(RuntimeError, match="no design is open"):
        cc.fusion.pull(tmp_path, state={"port": server.getsockname()[1], "token": "x"})
    t.join(5)
    server.close()


def test_the_exporter_is_there_to_run():
    with open(cc.fusion.exporter_path(), encoding="utf-8") as f:
        assert "def export(folder, design=None" in f.read()

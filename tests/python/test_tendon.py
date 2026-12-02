"""Tendon geometry and persistence, using private generated documents only."""
import math

import cleancad as cc
import numpy as np
import pytest

from cleancad import tendon as td


def test_two_pulley_belt_closed_form():
    r1, r2, distance = 10, 6, 60
    route = [td.wrap((0, 0, 0), r1), td.wrap((distance, 0, 0), r2)]
    solution = td.solve(route, closed=True)
    alpha = math.asin((r1 - r2) / distance)
    expected = 2 * math.sqrt(distance ** 2 - (r1 - r2) ** 2) + math.pi * (r1 + r2) + 2 * alpha * (r1 - r2)
    assert solution.length == pytest.approx(expected, abs=1e-10)
    assert sum(c["angle_deg"] for c in solution.contacts) == pytest.approx(360)
    for a, b in zip(solution.segments, solution.segments[1:] + solution.segments[:1]):
        assert a.end == pytest.approx(b.start)
        assert np.dot(a.tangent(True), b.tangent()) == pytest.approx(1)
    p = np.asarray(solution.polyline(.001))
    assert np.linalg.norm(np.diff(p, axis=0), axis=1).sum() == pytest.approx(expected, abs=.03)
    d = cc.Design("Native belt", show=False)
    td.create(d, "Belt", path=route, closed=True)
    assert not d.errors
    assert d.bodies[0]["volume"] == pytest.approx(math.pi * .4**2 * expected, rel=.002)


def test_capstan_helix_closed_form():
    zone = td.capstan((0, 0, 0), 5, 2.25, pitch=1.2)
    solution = td.solve([zone, td.anchor((0, 5, 2.7))])
    helix = solution.segments[0]
    assert helix.kind == "helix"
    assert helix.length == pytest.approx(math.hypot(2.25 * 2 * math.pi * 5, 2.25 * 1.2))
    assert helix.end == pytest.approx((0, 5, 2.7), abs=1e-10)
    assert solution.contacts[0]["angle_deg"] == pytest.approx(810)
    d = cc.Design("Native capstan wrap", show=False)
    td.create(d, "Winding", path=[zone, td.anchor((0, 5, 2.7))])
    assert not d.errors
    assert d.bodies[0]["volume"] == pytest.approx(math.pi * .4**2 * helix.length, rel=.002)


def test_bad_geometry_is_refused():
    with pytest.raises(ValueError, match="no tangent"):
        td.solve([td.anchor((0, 0, 0)), td.wrap((0, 0, 0), 10), td.anchor((20, 0, 0))])
    with pytest.raises(ValueError, match="coplanar"):
        td.solve([td.wrap((0, 0, 0), 2), td.wrap((20, 0, 0), 2, axis=(1, 0, 0))], closed=True)
    with pytest.raises(ValueError, match="finite"):
        td.free((0, float("nan"), 0))


def test_route_saved_undo_redo_and_groups(tmp_path):
    d = cc.Design("Tendon persistence", kind="assembly", show=False)
    t = td.create(d, "Cable A", path=[td.anchor((0, 0, 0)), td.anchor((30, 40, 0))], group="Index")
    assert t.length() == 50
    d.undo()
    assert td.all_tendons(d) == []
    with pytest.raises(KeyError):
        t.length()
    d.redo()
    assert t.length() == 50
    t.edit(color="#cc4400")
    d.undo()
    assert t.data["color"] == "#e27a30"
    d.redo()
    path = tmp_path / "Tendons.cca"
    d.save(path)
    reopened = cc.open(path, show=False)
    rt = td.get(reopened, "Cable A")
    assert rt.data == t.data
    assert rt.length() == 50


def test_occurrence_attachment_drive_and_pose():
    d = cc.Design("Driven tendon", show=False)
    a = d.component("Ground")
    d.box("Base", 10, 10, 2)
    d.activate()
    b = d.component("Pivot")
    d.box("Pivot body", 10, 3, 2)
    d.activate()
    d.ground(a)
    d.as_built_joint("Pivot Angle", "revolute", a, b, origin=d.origin(point=(0, 0, 0), z=(0, 0, 1)))
    t = td.create(d, "Finger", path=[td.anchor((20, 0, 0)), td.anchor((10, 0, 0), occurrence=b)])
    d.save_pose("closed")
    for angle in (20, -20):
        d.drive("Pivot Angle", angle)
        assert t.length() == pytest.approx(math.sqrt(500 - 400 * math.cos(math.radians(angle))), abs=1e-6)
    d.pose("closed")
    assert t.length() == pytest.approx(10)
    # A motion trace supplies transforms for every sampled frame without mutating route data.
    motion = d.motion("Pivot Angle", from_=0, to=20, duration=.1, fps=30, sample=[b])
    assert motion["frames"] > 1


def test_import_polyline_length_and_atomic_failure():
    d = cc.Design("Import", show=False)
    points = [(0, 0, 0), (10, 0, 0), (10, 3, 4)]
    td.import_routes(d, {"Cable A": points})
    assert td.get(d, "Cable A").length() == 15
    with pytest.raises(ValueError):
        td.import_routes(d, {"New": points, "Cable A": points})
    assert [t.name for t in td.all_tendons(d)] == ["Cable A"]
    d.undo()
    assert td.all_tendons(d) == []


def test_routing_table_schemas_and_csv(tmp_path):
    d = cc.Design("Routing tables", show=False)
    td.import_routes(d, {"tendons": [{"name": "Cable", "pts": [(0, 0, 0), (10, 0, 0)]}]})
    td.get(d, "Cable").edit(group="Index", visible=False)
    assert any(f["name"] == "Index" and f.get("parent") for f in d.folders)
    path = tmp_path / "routes.csv"
    td.export_routes(d, path)
    other = cc.Design("CSV import", show=False)
    td.import_routes(other, path)
    assert td.get(other, "Cable").length() == 10
    assert td.get(other, "Cable").data["group"] == "Index"
    assert td.get(other, "Cable").material == td.get(d, "Cable").material
    assert not td.get(other, "Cable").data["visible"]


def test_snapshot_is_a_round_swept_body():
    d = cc.Design("Route", show=False)
    t = td.create(d, "Cable", path=[td.anchor((-20, -10, 0)), td.wrap((0, 0, 0), 10), td.anchor((20, 10, 0))])
    before = d._definition()
    part = td.snapshot(d)
    assert len(part.bodies) == 1
    assert part.bodies[0]["volume"] == pytest.approx(math.pi * .4 ** 2 * t.length(), rel=2e-3)
    assert not part.errors
    assert d._definition() == before
    assert d.bodies[0]["volume"] == pytest.approx(part.bodies[0]["volume"], rel=1e-6)

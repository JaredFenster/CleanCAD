"""Analytic friction, loads, supply estimates and build outputs."""
import math
import xml.etree.ElementTree as ET

import cleancad as cc
import pytest
from cleancad import tendon as td


def test_known_wrap_friction_and_load():
    d = cc.Design("Friction", show=False)
    td.create(d, "Cable", path=[td.anchor((-20, -10, 0)), td.wrap((0, 0, 0), 10), td.anchor((20, 10, 0))])
    rows = td.tension(d, force=87, mu=.08, direction="raise")
    contact = next(r for r in rows if r["kind"] == "contact")
    expected = 87 * math.exp(.08 * math.radians(contact["wrap_deg"]))
    assert contact["tension_out_N"] == pytest.approx(expected)
    assert contact["load_N"] == pytest.approx(math.sqrt(sum(x*x for x in contact["load_vector_N"])))
    assert rows.metadata["total_current_A"] is None
    assert "load_vector_N" in str(rows) and "tension_out_N" in str(rows)
    rows = td.tension(d, motor_torque={"Cable": 870}, motors={"Cable": {"radius_mm": 10, "torque_constant_Nmm_per_A": 20}}, mu=0)
    assert rows.metadata["total_current_A"] == 43.5 and rows.metadata["supply_exceeded"]


def test_cut_list_and_numbered_routing_drawing(tmp_path):
    d = cc.Design("Outputs", show=False)
    td.create(d, "Cable / A", path=[td.anchor((0, 0, 0), allowance=5), td.anchor((10, 0, 0), allowance=7)])
    table = td.cut_list(d, allowance=20, spare=8)
    assert table[0]["cut_length_mm"] == 50
    table.to_csv(tmp_path / "cut.csv")
    paths = td.routing_cards(d, tmp_path)
    xml = ET.parse(paths[0])
    text = " ".join(xml.getroot().itertext())
    assert "1. Anchor" in text and "2. Anchor" in text and "mm" in text
    checks = td.prebuild(d, background=False)
    assert checks.metadata["passed"]


def test_missing_termination_and_sharp_guide():
    d = cc.Design("Unverified import", show=False)
    td.import_routes(d, {"Cable": [(0, 0, 0), (10, 0, 0), (10, 10, 0)]})
    report = td.prebuild(d, background=False)
    assert not report.metadata["passed"]
    assert {r["check"] for r in report} >= {"termination", "sharp guide"}


def test_nested_error_preserves_cause_and_rolls_back():
    d = cc.Design("Nested failure", show=False)
    with pytest.raises(ValueError, match="original"):
        with d.transaction("outer"):
            d.box("Box", 10, 10, 10)
            with d.transaction("inner"):
                raise ValueError("original")
    assert not d.bodies


def test_endpoint_force_and_antagonist_pretension():
    from test_tendon_analysis import mechanism
    d, moving = mechanism()
    a = td.create(d, "Cable A", path=[td.anchor((-20, -10, 0)), td.wrap((0, 0, 0), 10),
                                   td.anchor((20, 10, 0), occurrence=moving)])
    b = td.create(d, "Cable B", path=[td.anchor((-20, 10, 0)), td.wrap((0, 0, 0), 10, side="cw"),
                                     td.anchor((20, -10, 0), occurrence=moving)])
    result = td.endpoint_force(d, [0, 2, 0], point_jacobian={"Pitch": [0, 50, 0]}, tendons=[a])
    assert result[0]["tension_N"] == pytest.approx(10, abs=1e-6)
    with pytest.raises(ValueError, match="cannot be supported"):
        td.endpoint_force(d, [0, -2, 0], point_jacobian={"Pitch": [0, 50, 0]}, tendons=[a])
    td.pair(d, "Index", a, b, pretension=5)
    before = d._definition()
    result = td.antagonist_check(d, joint="Pitch", range=(-5, 5), samples=3).result(20)
    assert all(r["tension_N"] == pytest.approx(5) for r in result if r["angle_deg"] == 0)
    assert sum(r["slack_mm"] > 0 for r in result) == 2
    assert d._definition() == before and d.joint_value("Pitch") == 0

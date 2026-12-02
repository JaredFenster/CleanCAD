"""Small script queries must not serialize stored geometry or force a batch's pending geometry to build."""
import json

import pytest

import cleancad as cc


def model():
    d = cc.Design("Metadata", show=False)
    d.param("width", "40 mm", "Width")
    s = d.sketch("Base", "XY")
    s.rect_center((0, 0), "width", 20)
    e = d.extrude("Base", s, 5)
    return d, s, e


def test_focused_feature_rows_match_saved_definition_and_preserve_name_resolution():
    d, s, e = model()
    rows = {f["id"]: f for f in d._definition()["features"]}
    assert d._feature("Base") == rows[e.id]
    assert d._feature("Base", sketch=True) == rows[s.id]
    assert d._feature(s.id) == rows[s.id]
    assert d._feature(e.id, sketch=True) == rows[e.id]
    assert d.sketch_of("Base").id == s.id
    assert d.sketch_of(s.id).id == s.id
    with pytest.raises(KeyError, match="no sketch"):
        d.sketch_of(e.id)
    with pytest.raises(KeyError, match="no feature"):
        d._feature("missing")
    d.rename(e, "Plate")
    assert d._feature("Base")["id"] == s.id
    d.undo()
    assert d._feature("Base")["id"] == e.id


def test_metadata_omits_large_feature_data_but_full_definition_keeps_it():
    d, _, e = model()
    payload = "stored data " * 200000  # represents a stored shape; deliberately unused by the extrude
    d._op("feature.edit", feature=e.id, data={"opaque_test_data": payload})
    full = d._definition()
    metadata = d._metadata()
    assert len(json.dumps(metadata)) < len(payload) / 100
    assert len(d._feature(e.id, data=False)["data_keys"]) > 1
    assert d._feature(e.id)["data"]["opaque_test_data"] == payload
    assert "opaque_test_data" in metadata["features"][-1]["data_keys"]
    assert {k: v for k, v in full.items() if k != "features"} == {k: v for k, v in metadata.items() if k != "features"}
    for a, b in zip(full["features"], metadata["features"]):
        assert {k: v for k, v in a.items() if k != "data"} == {k: v for k, v in b.items() if k != "data_keys"}


def test_parameter_and_metadata_reads_do_not_flush_a_batch():
    d, s, e = model()
    with d.batch(strict=True) as b:
        start = d.build_stats()
        d.set(width=60)
        assert d.params["width"] == pytest.approx(60)
        assert d.parameters(user_only=True)[0]["comment"] == "Width"
        assert d._feature(e.id)["name"] == "Base"
        assert d.sketch_of("Base").id == s.id
        assert d.name == "Metadata" and "2 features" in repr(d)
        assert d._guess_unit("width / 2") == "length"
        assert not d.active_component and not d.contact_enabled
        assert d.build_stats() == start
    assert b.report["rebuilds"] == 1
    assert d.volume() == pytest.approx(6000)


def test_parameters_and_timeline_keep_the_full_info_schema():
    d, _, _ = model()
    d.fillet("Invalid", [], 1)
    info = d.info()
    assert d.parameters() == info["parameters"]
    assert d.timeline() == [(r["name"], r["type"], r["status"], r["messages"]) for r in info["timeline"]]
    assert d.errors == {r["name"]: r["messages"] for r in info["timeline"] if r["status"] in ("error", "warning")}
    with d.batch() as b:
        d.set(width=70)
        assert d.timeline()[-1][2] == "error", "a timeline read still waits for current statuses"
    assert b.report["rebuilds"] == 1


def test_invalid_parameter_edits_are_still_refused_without_building_geometry():
    d, _, _ = model()
    # d.set owns a nested native transaction: refusal aborts the whole group even when caught inside.
    with pytest.raises(cc.OpError), d.batch():
        before = d.build_stats()
        with pytest.raises(cc.OpError, match="unknown parameter"):
            d.set(width="missing_parameter")
        p = next(p for p in d.parameters() if p["name"] == "width")
        assert p["value"] == 40 and not p.get("error")
        assert d.params["width"] == 40
        assert d.build_stats() == before
    assert d.parameters() == d.info()["parameters"]


def test_body_resolution_handles_renames_order_and_duplicates_without_describe(monkeypatch):
    d, _, _ = model()
    d.box("Other", length=10, width=10, height=10, center=(100, 0, 0))
    bodies = d.bodies
    d.rename_body(bodies[0]["id"], "Renamed")
    expected = [bodies[1]["id"], bodies[0]["id"], bodies[0]["id"]]
    monkeypatch.setattr(d, "info", lambda *a, **k: pytest.fail("body-ID resolution should not describe all geometry"))
    assert d._bodies([bodies[1]["id"], "Renamed", {"id": bodies[0]["id"]}]) == expected
    with pytest.raises(KeyError, match="no body"):
        d._bodies(["missing"])


def test_metadata_results_are_detached_and_edit_validation_keeps_primitive_fields():
    d = cc.Design("Primitive", show=False)
    d.box("Box", length=10, width=20, height=30)
    metadata = d._metadata()
    metadata["name"] = "not saved"
    metadata["features"][0]["name"] = "not saved either"
    assert d.name == "Primitive" and d._feature("Box")["name"] == "Box"
    with pytest.raises(ValueError, match="did you mean"):
        d.edit("Box", heigth=40)
    assert d.edit("Box", height=40).status == "ok"
    assert d.volume() == pytest.approx(8000)

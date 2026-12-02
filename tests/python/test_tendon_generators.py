"""Tendon hardware dimensions, exact profiles, holes and atomic generation."""
import cleancad as cc
import pytest
from cleancad import tendon as td


@pytest.mark.parametrize("profile", ["half-round", "U", "V"])
def test_roller_dimensions_and_constraints(profile):
    d = td.roller(profile=profile)
    assert not d.errors
    b = d.bodies[0]
    assert b["bbox"][0] == pytest.approx([-4.9, -4.9, -1], abs=1e-5)
    assert b["bbox"][1] == pytest.approx([4.9, 4.9, 1], abs=1e-5)
    s = d.sketch_of("Cable roller section")
    assert s.status()["fully_constrained"]
    if profile != "V":
        assert sum(c["type"] == "arc" for c in s.curves) == 2
    d.undo()
    assert not d.bodies


def test_post_kit_taps_the_plate():
    d = cc.Design("Kit", show=False)
    d.box("Plate", 20, 20, 3)
    before = d.bodies[0]["volume"]
    td.post_kit(d, sites=[(0, 0, 3)], plate="Body1")
    assert not d.errors
    assert d.body("Body1")["volume"] < before
    assert len(d.bodies) == 8
    d.undo()
    assert len(d.bodies) == 1 and d.bodies[0]["volume"] == pytest.approx(before)


def test_capstan_storage_and_termination():
    with pytest.raises(ValueError, match="holds only"):
        td.capstan_part(travel=1000)
    d = td.capstan_part()
    assert not d.errors and len(d.bodies) == 1
    assert all(d.sketch_of(f["id"]).status()["fully_constrained"] for f in d._definition()["features"] if f["type"] == "sketch")
    plate = cc.Design("Termination", show=False)
    plate.box("Plate", 20, 20, 5)
    td.termination(plate, "Body1", at=(0, 0, 5))
    assert not plate.errors and plate.bodies[0]["volume"] < 2000

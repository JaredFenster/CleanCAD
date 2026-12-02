"""A mirrored configuration replaces its bodies in one feature, retaining their identities."""
import pytest

import cleancad as cc


def block(d, name="Plate", x=5):
    s = d.sketch(name + " sketch", "XY")
    s.rect((x, 2), (x + 10, 22))
    d.extrude(name, s, 6, op="new")
    return d.bodies[-1]["id"]


def bounds(d, body):
    return [v for corner in d.body(body)["bbox"] for v in corner]


@pytest.mark.parametrize("plane,axis", [("YZ", 0), ("XZ", 1), ("XY", 2)])
def test_replace_keeps_identity_volume_face_names_and_appearance(plane, axis):
    d = cc.Design("mirrored", show=False)
    b = block(d)
    d.rename_body(b, "Handed plate")
    d.appearance(b, "#507090")
    before = d.body(b)
    names = sorted(tuple(f["names"]) for f in d.topology(b)["faces"])
    expected = bounds(d, b)
    expected[axis], expected[axis + 3] = -expected[axis + 3], -expected[axis]
    d.mirror("Mirror", plane, bodies=[b], op="replace")
    assert not d.errors, d.errors
    assert len(d.bodies) == 1 and d.bodies[0]["id"] == b
    assert d.body(b)["name"] == before["name"]
    assert d.body(b)["color"] == before["color"]
    assert bounds(d, b) == pytest.approx(expected, abs=1e-6)
    assert d.measure(b)["volume"] == pytest.approx(1200)
    assert sorted(tuple(f["names"]) for f in d.topology(b)["faces"]) == names
    # A negative transform must leave outward normals and a usable, positive-volume solid.
    direction = "-Z" if plane == "XY" else "+Z"
    top = d.faces(b).normal(direction).first
    point = list(top.c)
    point[2] += -0.01 if plane == "XY" else 0.01
    assert not d.inside(b, point)


def test_replace_multiple_selected_bodies_leaves_others_unchanged():
    d = cc.Design("multiple", show=False)
    a, b, c = block(d, "A", 5), block(d, "B", 25), block(d, "C", 45)
    third = bounds(d, c)
    d.mirror("Mirror", "YZ", bodies=[a, b], op="replace")
    assert not d.errors, d.errors
    assert [b["id"] for b in d.bodies] == [a, b, c]
    assert bounds(d, a)[0] == pytest.approx(-15, abs=1e-6)
    assert bounds(d, b)[0] == pytest.approx(-35, abs=1e-6)
    assert bounds(d, c) == third
    d.undo()
    assert bounds(d, a)[0] == pytest.approx(5, abs=1e-6)
    d.redo()
    assert bounds(d, a)[0] == pytest.approx(-15, abs=1e-6)


def test_one_feature_in_configuration_branch_and_save_reopen(tmp_path):
    d = cc.Design("handed part", show=False)
    b = block(d)
    original = bounds(d, b)
    d.branch("Mirrored variant")
    d.mirror("Mirrored variant mirror", "YZ", bodies=[b], op="replace")
    mirrored = bounds(d, b)
    assert mirrored[3] < 0
    assert d.branches[0]["features"] == ["Mirrored variant mirror"]
    d.activate_configuration("Default")
    assert bounds(d, b) == original
    assert len(d.bodies) == 1
    d.activate_configuration("Mirrored variant")
    assert bounds(d, b) == mirrored
    path = tmp_path / "handed.ccd"
    d.save(path)
    e = cc.open(path, show=False)
    assert not e.errors, e.errors
    assert e.active_configuration == "Mirrored variant"
    assert e.bodies[0]["id"] == b and bounds(e, b) == mirrored
    assert e._feature("Mirrored variant mirror")["data"]["op"] == "replace"
    e.activate_configuration("Default")
    assert bounds(e, b) == original


def test_downstream_face_reference_and_upstream_edits():
    d = cc.Design("references", show=False)
    b = block(d)
    # Store the face reference before reflection; a later operation still resolves it.
    face = d.faces(b).normal("+Z").first
    d.mirror("Mirror", "YZ", bodies=[b], op="replace")
    s = d.sketch("on mirrored face", face)
    s.circle(s.to_sketch((-10, 12, 6)), d=4)
    d.extrude("Cut", s, 6, op="cut", toward="-Z", bodies=[b])
    assert not d.errors, d.errors
    assert not d.inside(b, (-10, 12, 3))
    d.edit("Plate", distance="9 mm")
    assert not d.errors, d.errors
    assert not d.inside(b, (-10, 12, 6))
    assert d.inside(b, (-10, 12, 1))


def test_edit_between_new_and_replace_and_offset_plane():
    d = cc.Design("edit", show=False)
    b = block(d)
    d.plane("Offset", base="YZ", offset="20 mm")
    d.mirror("Mirror", "Offset", bodies=[b], op="new")
    assert len(d.bodies) == 2
    d.edit("Mirror", op="replace")
    assert not d.errors, d.errors
    assert len(d.bodies) == 1 and d.bodies[0]["id"] == b
    assert bounds(d, b)[0] == pytest.approx(25, abs=1e-6)
    d.edit("Mirror", op="new")
    assert len(d.bodies) == 2 and bounds(d, b)[0] == pytest.approx(5, abs=1e-6)


@pytest.mark.parametrize("selection,plane2,message", [
    ("features", None, "requires bodies"),
    ("faces", None, "requires bodies"),
    ("bodies", "XZ", "one mirror plane"),
])
def test_invalid_replace_does_not_remove_the_original(selection, plane2, message):
    d = cc.Design("invalid", show=False)
    b = block(d)
    before = bounds(d, b)
    objects = {"bodies": [b], "features": ["Plate"], "faces": d.faces(b)}[selection]
    d.mirror("Mirror", "YZ", op="replace", plane2=plane2, **{selection: objects})
    assert d.errors and message in str(d.errors), d.errors
    assert len(d.bodies) == 1 and bounds(d, b) == before

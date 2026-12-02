"""Which of a joint origin's axes takes the snap's direction (its "normal"): Z by default (the face normal / hole axis / edge
direction is the frame's z), or X or Y, the frame turned a third of a turn about (1, 1, 1) so its axes go round cyclically
("x": x' = z, y' = x, z' = y; "y": x' = y, y' = z, z' = x). A joint built on it moves in the turned frame."""
import math

import cleancad as cc
import pytest


def plate():
    """A grounded 40 x 20 x 10 plate with an 8 mm hole through it at (hx, 0), along Z."""
    d = cc.Design("normals", show=False)
    d.param("hx", "5 mm")
    a = d.component("A")
    s = d.sketch("ps", "XY")
    s.rect((-20, -10), (20, 10))
    s.circle(("hx", 0), d=8)
    d.extrude("P", s, 10)
    d.activate()
    d.ground(a, True)
    body = d.bodies[0]["id"]
    return d, a, body


def jo(d, name):
    return next(j for j in d.joint_origins if j["name"] == name)


def hole_of(d, body):
    return d.faces(body).type("cylinder").first


def cross(a, b):
    return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]


def dot(a, b):
    return sum(x * y for x, y in zip(a, b))


def column(m, k):
    return [m[k], m[4 + k], m[8 + k]]


def test_x_takes_the_hole_axis():
    d, a, body = plate()
    hole = hole_of(d, body)
    d.joint_origin("Z", d.origin(hole))
    d.joint_origin("X", d.origin(hole, normal="x"))
    d.joint_origin("Y", d.origin(hole, normal="y"))
    assert not d.errors, d.errors
    z, x, y = jo(d, "Z"), jo(d, "X"), jo(d, "Y")
    # The hole's axis (the plain origin's z) on X's x and Y's y, to 1e-9; the frames go round cyclically.
    assert abs(abs(z["z"][2]) - 1) < 1e-9
    assert x["x"] == pytest.approx(z["z"], abs=1e-9)
    assert cross(x["z"], x["x"]) == pytest.approx(z["x"], abs=1e-9)   # (y' = old x)
    assert x["z"] == pytest.approx(cross(z["z"], z["x"]), abs=1e-9)   # (z' = old y)
    assert cross(y["z"], y["x"]) == pytest.approx(z["z"], abs=1e-9)   # (y' = old z)
    assert y["z"] == pytest.approx(z["x"], abs=1e-9)                  # (z' = old x)
    assert x["position"] == pytest.approx(z["position"], abs=1e-9) == y["position"]
    # Stored in the origin, so it goes wherever the origin goes.
    f = next(f for f in d._definition()["features"] if f["name"] == "X")
    assert f["data"]["origin"]["normal"] == "x"
    f = next(f for f in d._definition()["features"] if f["name"] == "Z")
    assert "normal" not in f["data"]["origin"]


def test_flip_turns_the_normal_axis():
    d, a, body = plate()
    hole = hole_of(d, body)
    d.joint_origin("X", d.origin(hole, normal="x"))
    d.joint_origin("XF", d.origin(hole), normal="x", flip=True)
    assert not d.errors, d.errors
    x, xf = jo(d, "X"), jo(d, "XF")
    assert xf["x"] == pytest.approx([-v for v in x["x"]], abs=1e-9)   # the hole's axis the other way
    assert xf["z"] == pytest.approx([-v for v in x["z"]], abs=1e-9)   # (a half-turn about y)


def test_revolute_turns_about_a_line_across_the_hole():
    d, a, body = plate()
    hole = hole_of(d, body)
    b = d.component("B", transform=(0, 60, 0))
    d.cylinder("Pin", 6, 30)
    d.activate()
    d.joint_origin("Ref", d.origin(hole, normal="x"))
    d.joint("J", "revolute", a=(a, d.origin(hole, normal="x")), b=(b, d.origin(point=(0, 0, 0))))
    assert not d.errors, d.errors
    ref = jo(d, "Ref")
    m0 = d.world(b)
    # b's frame (its own axes at its origin) lines up with a's turned one: its x along the hole, its z across it.
    assert column(m0, 0) == pytest.approx(ref["x"], abs=1e-9)
    assert column(m0, 2) == pytest.approx(ref["z"], abs=1e-9)
    assert abs(ref["z"][2]) < 1e-9   # (across the hole: square to its axis)
    assert d.world_point(b) == pytest.approx(ref["position"], abs=1e-9)
    # Driven a quarter-turn, it turns about that line: its z stays, its x goes round it.
    r = d.drive("J", "90 deg")
    assert r["ok"], r
    m1 = d.world(b)
    assert column(m1, 2) == pytest.approx(ref["z"], abs=1e-6)
    assert abs(dot(column(m1, 0), ref["x"])) < 1e-6
    assert column(m1, 0) == pytest.approx(cross(ref["z"], ref["x"]), abs=1e-6)
    assert d.world_point(b) == pytest.approx(ref["position"], abs=1e-6)


def test_survives_an_upstream_edit_and_a_reopen(tmp_path):
    d, a, body = plate()
    d.joint_origin("X", d.origin(hole_of(d, body), normal="x"))
    before = jo(d, "X")
    d.set(hx="-6 mm")
    assert not d.errors, d.errors
    after = jo(d, "X")
    assert after["position"][0] == pytest.approx(-6, abs=1e-9)
    assert after["x"] == pytest.approx(before["x"], abs=1e-9) and abs(abs(after["x"][2]) - 1) < 1e-9
    assert all(r["how"] in ("name", "context") for r in d.refs("X"))
    path = str(tmp_path / "normals.ccd")
    d.save(path)
    e = cc.open(path)
    again = next(j for j in e.joint_origins if j["name"] == "X")
    assert again["x"] == pytest.approx(after["x"], abs=1e-9) and again["z"] == pytest.approx(after["z"], abs=1e-9)
    f = next(f for f in e._definition()["features"] if f["name"] == "X")
    assert f["data"]["origin"]["normal"] == "x"


def test_mate_face_to_face_with_both_on_x():
    """Both picks with their normal on x: the faces still meet face to face (b on top of a, not sunk into it)."""
    def sat(normal):
        d = cc.Design("mate", show=False)
        a = d.component("A")
        d.box("Lo", 20, 20, 10)
        d.activate()
        d.ground(a, True)
        b = d.component("B", transform=(50, 0, 0))
        d.box("Up", 6, 6, 4)
        d.activate()
        lo, up = (bd["id"] for bd in d.bodies)
        top = d.faces(lo).normal("+Z").first
        under = d.faces(up).normal("-Z").first
        d.joint("J", "rigid", a=d.origin(top, normal=normal), b=d.origin(under, normal=normal), mate=True)
        assert not d.errors, d.errors
        return d.world_point(b, (0, 0, 0)), d.world_point(b, (0, 0, 4))
    for normal in ("z", "x", "y"):
        bottom, topb = sat(normal)
        assert bottom[2] == pytest.approx(10, abs=1e-9), normal
        assert topb[2] == pytest.approx(14, abs=1e-9), normal


def test_bad_normal_is_refused():
    d, a, body = plate()
    with pytest.raises(ValueError):
        d.origin(hole_of(d, body), normal="w")
    o = d.origin(hole_of(d, body))
    o["normal"] = "w"
    try:
        d.joint_origin("Bad", o)
    except Exception as e:   # (refused outright, or red on the timeline: either names the field)
        assert "normal" in str(e)
    else:
        assert d.errors and "normal" in str(d.errors)

"""Joint places beyond a face's own snaps (Fusion's): a point on a face turned as the face is (the Ctrl-held snap points),
Between Two Faces and Two Edge Intersection. Each is stored as persistent references and follows the part."""
import cleancad as cc
import pytest


def stepped():
    """A ground part: a 40 x 20 plate 4 thick with a 20 x 20 block on its +X half, `h` tall; its top faces at z = 4 and h."""
    d = cc.Design("snaps", show=False)
    d.param("h", "10 mm")
    a = d.component("A")
    d.box("Lo", 40, 20, 4)
    d.box("Hi", 20, 20, "h", center=(10, 0), op="join")
    d.activate()
    d.ground(a, True)
    body = d.bodies[0]["id"]
    return d, a, body


def position(d, name):
    return next(j for j in d.joint_origins if j["name"] == name)["position"]


def axis(d, name):
    return next(j for j in d.joint_origins if j["name"] == name)["z"]


def tops(d, body):
    up = d.faces(body).normal("+Z")
    return up.max("Z").first, up.min("Z").first


def test_between_two_offset_faces_the_same_way_round():
    d, a, body = stepped()
    high, low = tops(d, body)
    d.joint_origin("Mid", d.origin(between=(high, low)))
    assert not d.errors, d.errors
    # The high top's centre, taken down onto z = (10 + 4) / 2.
    assert position(d, "Mid") == pytest.approx([10, 0, 7], abs=1e-6)
    # Its own place: the front edge's middle of the high top, onto the mid-plane.
    front = d.edges(body).parallel("X").max("Z").min("Y").first
    d.joint_origin("Mid2", d.origin(front, snap="middle", between=(high, low)))
    assert not d.errors, d.errors
    assert position(d, "Mid2") == pytest.approx([10, -10, 7], abs=1e-6)
    # Upstream: the block taller, the mid-plane with it.
    d.set(h="20 mm")
    assert not d.errors, d.errors
    assert position(d, "Mid") == pytest.approx([10, 0, 12], abs=1e-6)
    assert all(r["how"] in ("name", "context") for r in d.refs("Mid"))


def test_between_two_faces_facing_away_and_used_by_a_joint():
    d, a, body = stepped()
    bottom = d.faces(body).normal("-Z").first
    high, _ = tops(d, body)
    b = d.component("B", transform=(100, 0, 0))
    d.box("BB", 6, 6, 6)
    d.activate()
    # The plate's bottom (z = 0) and the block's top (z = 10): halfway, z = 5, under the block's top centre.
    d.joint("J", "rigid", a=(a, d.origin(between=(high, bottom))), b=(b, d.origin(point=(0, 0, 0))))
    assert not d.errors, d.errors
    assert d.world_point(b, (0, 0, 0)) == pytest.approx([10, 0, 5], abs=1e-6)
    d.set(h="30 mm")
    assert not d.errors, d.errors
    assert d.world_point(b, (0, 0, 0)) == pytest.approx([10, 0, 15], abs=1e-6)


def test_between_needs_flat_faces():
    d = cc.Design("round", show=False)
    a = d.component("A")
    d.cylinder("C", 10, 20)
    d.activate()
    body = d.bodies[0]["id"]
    side = d.faces(body).type("cylinder").first
    top = d.faces(body).normal("+Z").first
    d.joint_origin("X", d.origin(between=(side, top)))
    assert d.errors and "flat" in str(d.errors)


def test_two_edges_meeting_at_a_corner():
    d, a, body = stepped()
    # The high block's top: its front edge (along X, y = -10) and its right edge (along Y, x = 20) meet at (20, -10, h).
    front = d.edges(body).parallel("X").max("Z").min("Y").first
    right = d.edges(body).parallel("Y").max("Z").max("X").first
    d.joint_origin("Corner", d.origin(edges=(front, right)))
    assert not d.errors, d.errors
    assert position(d, "Corner") == pytest.approx([20, -10, 10], abs=1e-6)
    z = axis(d, "Corner")
    assert abs(z[2]) == pytest.approx(1, abs=1e-9)   # square to both
    d.set(h="16 mm")
    assert not d.errors, d.errors
    assert position(d, "Corner") == pytest.approx([20, -10, 16], abs=1e-6)
    assert all(r["how"] in ("name", "context") for r in d.refs("Corner"))


def test_two_skew_edges_meet_halfway_along_their_closest_approach():
    d, a, body = stepped()
    # The high top's front edge (x along, y = -10, z = 10) and the plate's bottom left edge (y along, x = -20, z = 0).
    front = d.edges(body).parallel("X").max("Z").min("Y").first
    left = d.edges(body).parallel("Y").min("Z").min("X").first
    d.joint_origin("Skew", d.origin(edges=(front, left)))
    assert not d.errors, d.errors
    assert position(d, "Skew") == pytest.approx([-20, -10, 5], abs=1e-6)


def test_parallel_edges_are_refused():
    d, a, body = stepped()
    xs = d.edges(body).parallel("X").max("Z")
    d.joint_origin("P", d.origin(edges=(xs[0], xs[1])))
    assert d.errors and "parallel" in str(d.errors)


def test_a_point_on_a_face_turned_as_the_face_is():
    d, a, body = stepped()
    high, _ = tops(d, body)
    # The high top's front edge, its middle: on the face, z its normal (not the edge's direction).
    front = d.edges(body).parallel("X").max("Z").min("Y").first
    d.joint_origin("EdgeMid", d.origin(high, at=d.origin(front, snap="middle")))
    assert not d.errors, d.errors
    assert position(d, "EdgeMid") == pytest.approx([10, -10, 10], abs=1e-6)
    assert axis(d, "EdgeMid") == pytest.approx([0, 0, 1], abs=1e-9)
    # A corner of it (a vertex: as an edge's end would be).
    d.joint_origin("Corner", d.origin(high, at=d.origin(front, snap="end")))
    p = position(d, "Corner")
    assert p[2] == pytest.approx(10) and abs(p[1] + 10) < 1e-6 and min(abs(p[0]), abs(p[0] - 20)) < 1e-6
    d.set(h="25 mm")
    assert not d.errors, d.errors
    assert position(d, "EdgeMid") == pytest.approx([10, -10, 25], abs=1e-6)
    assert all(r["how"] in ("name", "context") for r in d.refs("EdgeMid"))


def test_a_joint_on_a_holes_centre_on_a_face_survives_an_edit():
    d = cc.Design("hole", show=False)
    d.param("x", "10 mm")
    a = d.component("A")
    s = d.sketch("s", "XY")
    s.rect((-30, -15), (30, 15))
    c = s.circle(("x", 0), d=6)
    d.extrude("plate", s, 5)
    d.activate()
    d.ground(a, True)
    body = d.bodies[0]["id"]
    top = d.faces(body).normal("+Z").first
    rim = d.edges(body).type("circle").max("Z").first
    b = d.component("B", transform=(100, 0, 0))
    d.box("BB", 4, 4, 4)
    d.activate()
    d.joint("J", "revolute", a=(a, d.origin(top, at=rim)), b=(b, d.origin(point=(0, 0, 0))))
    assert not d.errors, d.errors
    assert d.world_point(b, (0, 0, 0)) == pytest.approx([10, 0, 5], abs=1e-6)
    d.set(x="-12 mm")
    assert not d.errors, d.errors
    assert d.world_point(b, (0, 0, 0)) == pytest.approx([-12, 0, 5], abs=1e-6)
    assert all(r["how"] in ("name", "context") for r in d.refs("J"))


def test_saved_and_reopened(tmp_path):
    d, a, body = stepped()
    high, low = tops(d, body)
    front = d.edges(body).parallel("X").max("Z").min("Y").first
    right = d.edges(body).parallel("Y").max("Z").max("X").first
    d.joint_origin("Mid", d.origin(between=(high, low)))
    d.joint_origin("Corner", d.origin(edges=(front, right)))
    path = str(tmp_path / "snaps.ccd")
    d.save(path)
    e = cc.open(path, show=False)
    assert not e.errors, e.errors
    assert position(e, "Mid") == pytest.approx([10, 0, 7], abs=1e-6)
    assert position(e, "Corner") == pytest.approx([20, -10, 10], abs=1e-6)


def test_an_outline_centre_on_a_face():
    """A rectangle's middle on a face (a pocket cut into the plate's top): the outline's centre (snap "loop", named by one of
    its edges), turned as the face is, following the pocket when it moves."""
    d = cc.Design("loop", show=False)
    d.param("px", "8 mm")
    a = d.component("A")
    d.box("Plate", 60, 40, 6)
    s = d.sketch("pocket", d.faces().normal("+Z").max("Z").first)
    s.rect_center(("px", 4), 16, 10)
    d.extrude("Pocket", s, -3, op="cut")
    d.activate()
    d.ground(a, True)
    body = d.bodies[0]["id"]
    top = d.faces(body).normal("+Z").max("Z").first
    # One of the pocket's four rim edges on the top face.
    rim = d.edges(body).parallel("X").near((8, -1, 6)).first
    d.joint_origin("Mid", d.origin(top, at=d.origin(rim, snap="loop")))
    assert not d.errors, d.errors
    assert position(d, "Mid") == pytest.approx([8, 4, 6], abs=1e-6)
    assert axis(d, "Mid") == pytest.approx([0, 0, 1], abs=1e-9)
    d.set(px="-5 mm")
    assert not d.errors, d.errors
    assert position(d, "Mid") == pytest.approx([-5, 4, 6], abs=1e-6)

"""Extrude's SolidWorks options: faces as profiles, start from a surface / vertex, up to next,
up to body, offset from surface, a second side with its own end, a direction of its own, thin
features (one / mid / two sides, capped)."""

import math

import pytest

import cleancad as cc


def design(name="t"):
    return cc.Design(name, show=False)


def plate(d, w=40, h=30, t=10, name="plate"):
    s = d.sketch(name + "_sk", "XY")
    s.rect((0, 0), (w, h))
    d.extrude(name, s, "%g mm" % t)
    return s


def test_face_as_profile():
    d = design()
    plate(d)
    top = d.faces().normal("+Z").max("Z").first
    d.extrude("up", faces=[top], distance="5 mm", op="join")
    assert d.errors == {}
    assert d.volume() == pytest.approx(40 * 30 * 15, rel=1e-6)
    # Into the body (negative): a pocket of the whole face is the plate shorter.
    e = design()
    plate(e)
    top = e.faces().normal("+Z").max("Z").first
    e.extrude("down", faces=[top], distance="-4 mm", op="cut")
    assert e.errors == {}
    assert e.volume() == pytest.approx(40 * 30 * 6, rel=1e-6)


def test_up_to_next_boss_and_cut():
    d = design()
    plate(d)                                  # z 0..10
    roof = d.sketch("roof_sk", d.plane("p30", "XY", offset="30 mm"))
    roof.rect((0, 0), (40, 30))
    d.extrude("roof", roof, "5 mm")           # z 30..35
    s = d.sketch("post_sk", d.plane("p12", "XY", offset="12 mm"))
    s.circle((20, 15), r=3)
    d.extrude("post", s, extent="next", op="join")
    assert d.errors == {}
    assert d.volume() == pytest.approx(40 * 30 * 15 + math.pi * 9 * 18, rel=1e-4)
    # A cut from the plate's top: up to next goes through the plate only.
    e = design()
    plate(e)
    c = e.sketch("c", e.plane("top", "XY", offset="10 mm"))
    c.circle((20, 15), r=4)
    e.extrude("hole", c, extent="next", op="cut", flip=True)
    assert e.errors == {}
    assert e.volume() == pytest.approx(40 * 30 * 10 - math.pi * 16 * 10, rel=1e-4)


def test_up_to_body_and_offset_from_surface():
    d = design()
    plate(d)
    s = d.sketch("post_sk", d.plane("p20", "XY", offset="20 mm"))
    s.circle((20, 15), r=3)
    body = d.bodies[0]["id"]
    d.extrude("post", s, to_body=body, flip=True, op="new")
    assert d.errors == {}
    assert d.volume() == pytest.approx(40 * 30 * 10 + math.pi * 9 * 10, rel=1e-4)
    e = design()
    plate(e)
    s = e.sketch("post_sk", e.plane("p20", "XY", offset="20 mm"))
    s.circle((20, 15), r=3)
    top = e.faces().normal("+Z").max("Z").first
    e.extrude("post", s, to=top, to_offset="-2 mm", flip=True, op="new")   # stops 2 mm short of it
    assert e.errors == {}
    assert e.volume() == pytest.approx(40 * 30 * 10 + math.pi * 9 * 8, rel=1e-4)
    e.edit("post", to_offset="2 mm")                                        # 2 mm past it
    assert e.volume() == pytest.approx(40 * 30 * 10 + math.pi * 9 * 12, rel=1e-4)


def test_from_surface():
    d = design()
    s = d.sketch("s", "XY")
    s.circle((0, 0), r=5)
    d.extrude("c", s, "6 mm", start="surface", start_ref=d.plane("p10", "XY", offset="10 mm"))
    assert d.errors == {}
    b = d.bodies[0]["bbox"]
    assert b[0][2] == pytest.approx(10, abs=1e-4) and b[1][2] == pytest.approx(16, abs=1e-4)
    assert d.volume() == pytest.approx(math.pi * 25 * 6, rel=1e-4)


def test_two_sides_own_ends():
    d = design()
    plate(d)                                   # z 0..10
    s = d.sketch("mid", d.plane("p20", "XY", offset="20 mm"))
    s.circle((20, 15), r=2)
    top = d.faces().normal("+Z").max("Z").first
    # Side 1 up 5 mm, side 2 down to the plate's top.
    d.extrude("post", s, "5 mm", direction="two", extent2="to", to2=top, op="join")
    assert d.errors == {}
    assert d.volume() == pytest.approx(40 * 30 * 10 + math.pi * 4 * 15, rel=1e-4)


def test_along_a_direction():
    d = design()
    s = d.sketch("s", "XY")
    s.rect((0, 0), (10, 10))
    l = d.sketch("dir", "XZ")
    ln = l.line((0, 0), (10, 10))               # 45 deg in XZ
    d.extrude("slant", s, "10 mm", along=l.ref(ln))
    assert d.errors == {}
    # A prism along a slanted direction keeps its volume: base x height.
    assert d.volume() == pytest.approx(100 * 10 / math.sqrt(2), rel=1e-3)


def test_thin():
    d = design()
    s = d.sketch("s", "XY")
    s.rect((0, 0), (20, 20))
    d.extrude("box", s, "10 mm", thin="one", thin_thickness="1 mm", thin_flip=True)   # inward
    assert d.errors == {}
    assert d.volume() == pytest.approx((400 - 18 * 18) * 10, rel=1e-4)
    e = design()
    s = e.sketch("s", "XY")
    s.rect((0, 0), (20, 20))
    e.extrude("box", s, "10 mm", thin="symmetric", thin_thickness="2 mm")
    assert e.errors == {}
    assert e.volume() == pytest.approx((400 + 80 + math.pi - 18 * 18) * 10, rel=1e-3)   # rounded outside corners
    f = design()
    s = f.sketch("s", "XY")
    s.rect((0, 0), (20, 20))
    f.extrude("box", s, "10 mm", thin="one", thin_thickness="1 mm", thin_flip=True, thin_cap="1 mm")
    assert f.errors == {}
    assert f.volume() == pytest.approx(400 * 10 - 18 * 18 * 8, rel=1e-4)


def test_through_all_stops_at_the_bodies():
    d = design()
    plate(d)                                   # z 0..10
    s = d.sketch("c", d.plane("p25", "XY", offset="25 mm"))
    s.circle((20, 15), r=3)
    # Down through all: the hole goes through; the tool stops just past the plate's bottom.
    d.extrude("hole", s, extent="all", op="cut", flip=True)
    assert d.errors == {}
    assert d.volume() == pytest.approx(40 * 30 * 10 - math.pi * 9 * 10, rel=1e-4)
    # Up: nothing that way (an error on the feature, not a tool on for ever).
    try:
        d.extrude("up", s, extent="all", op="cut")
    except Exception:
        pass
    assert "up" in d.errors and "no body" in " ".join(d.errors["up"])


def test_secondary_profiles():
    # A square on XY and a circle on a plane 20 mm up: one extrude, each from its own plane.
    d = design()
    a = d.sketch("a", "XY")
    a.rect((0, 0), (10, 10))
    b = d.sketch("b", d.plane("p20", "XY", offset="20 mm"))
    b.circle((30, 5), r=3)
    d.extrude("both", a, "5 mm", secondary=[b])
    assert d.errors == {}
    assert d.volume() == pytest.approx(100 * 5 + math.pi * 9 * 5, rel=1e-4)
    zs = sorted(round(x["bbox"][0][2], 3) for x in d.bodies)
    assert zs == [0.0, 20.0]

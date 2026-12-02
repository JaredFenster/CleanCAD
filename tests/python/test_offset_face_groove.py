"""Offset Face on a helical groove's bottom (the cylinder r 2 between helical walls, in one face or several): where
OCCT's offset gives no solid (an empty shell, as it did on an approximated sweep's B-spline faces) the faces are moved as
the slab they sweep (cut going in, glued on going out), with a warning. A result with no solid is an error with the body
left as it was, never a warning with the body gone."""
import math

import pytest

import cleancad as cc

from test_knife_edge import drum

R = 2.0


def bottom(d):
    """The groove's bottom: the faces whose edges all end at r 2 (one B-spline face from an approximated sweep, cylinder
    pieces from an exact one). (body, [face indices], their area, [their names])."""
    b = d.bodies[0]["id"]
    t = d.topology(b)

    def at_r2(i):
        ends = [p for e in t["edges"] if i in e["faces"] for p in e["ends"]]
        return ends and all(abs(math.hypot(p[0], p[1]) - R) < 1e-4 for p in ends)
    fs = [i for i, f in enumerate(t["faces"]) if f["type"] != "plane" and at_r2(i)]
    assert fs
    return b, fs, sum(t["faces"][i]["size"] for i in fs), [t["faces"][i]["names"] for i in fs]


def radii_of(d, names):
    """Where the edges of the faces holding those names end now, as radii."""
    b = d.bodies[0]["id"]
    t = d.topology(b)
    hits = [i for i, f in enumerate(t["faces"]) if any(set(n) & set(f["names"]) for n in names)]
    assert hits, (names, [f["names"] for f in t["faces"]])
    return [math.hypot(p[0], p[1]) for e in t["edges"] if set(hits) & set(e["faces"]) for p in e["ends"]]


def volume(d):
    """The body's volume, integrated adaptively (d.measure; the bodies list's quick rule is off by percents here)."""
    return d.measure(d.bodies[0]["id"])["volume"]


@pytest.fixture(scope="module")
def groove():
    return drum()


@pytest.mark.parametrize("dist", [-0.325, 0.325])
def test_groove_bottom_offsets(groove, dist):
    d = groove
    b, fs, area, names = bottom(d)
    v0 = volume(d)
    d.offset_face("OF", [(b, "face", f) for f in fs], f"{dist} mm")
    try:
        st = d.timeline()[-1]
        assert st[2] in ("ok", "warning"), st
        assert len(d.bodies) == 1
        dv = volume(d) - v0
        want = area * dist * (1 + dist / (2 * R))   # the annular slab between r 2 and r 2 + dist
        assert dv == pytest.approx(want, abs=1e-3 * abs(area * dist)), (dv, want, st)
        # The bottom's edges at r 2 + dist (those along the walls and across the ends; the walls' own edges at the rim
        # stay at r 3.6).
        rs = radii_of(d, names)
        assert rs and all(abs(r - (R + dist)) < 1e-3 or abs(r - 3.6) < 1e-3 for r in rs), rs
        assert any(abs(r - (R + dist)) < 1e-3 for r in rs), rs
    finally:
        d.undo()


def test_groove_bottom_too_far_is_an_error_with_the_body_kept(groove):
    d = groove
    b, fs, area, names = bottom(d)
    v0 = d.bodies[0]["volume"]
    d.offset_face("OF", [(b, "face", f) for f in fs], "-2.5 mm")   # past the axis
    try:
        st = d.timeline()[-1]
        assert st[2] == "error", st
        assert len(d.bodies) == 1 and d.bodies[0]["volume"] == pytest.approx(v0)
    finally:
        d.undo()


def test_plain_drum_offset_still_exact():
    d = cc.Design("drum", show=False)
    s = d.sketch("base", "XY")
    s.circle((0, 0), r=3.6)
    d.extrude("Drum", s, 10)
    side = d.faces().type("cylinder").first
    v0 = d.bodies[0]["volume"]
    d.offset_face("OF", [side], "-0.3 mm")
    assert d.timeline()[-1][2] == "ok", d.timeline()[-1]
    assert d.bodies[0]["volume"] - v0 == pytest.approx(math.pi * (3.3 ** 2 - 3.6 ** 2) * 10, rel=1e-6)


def test_offset_that_removes_the_body_is_an_error():
    d = cc.Design("box", show=False)
    s = d.sketch("sk", "XY")
    s.rect((0, 0), (10, 10))
    d.extrude("E", s, 10)
    v0 = d.bodies[0]["volume"]
    d.offset_face("OF", [d.faces().normal("+Z").max("Z").first], "-15 mm")
    st = d.timeline()[-1]
    assert st[2] == "error", st
    assert "no solid left" in st[3][0]
    assert len(d.bodies) == 1 and d.bodies[0]["volume"] == pytest.approx(v0)

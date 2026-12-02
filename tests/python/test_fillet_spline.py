"""Fillet's Spline radius type (docs/solidcraft/solid-tools.md 13): Radius, three control radii and End Radius, a cubic
B-spline of two spans along each edge (smooth, not piecewise linear); Swap Ends; expressions; run in the guard process."""
import math

import pytest

import cleancad as cc


def spline_radius(c, t):
    """The uniform clamped B-spline (degree min(3, n - 1)) on the controls c at t (as Fillet.cpp's)."""
    n = len(c)
    p = min(3, n - 1)
    spans = n - p
    knots = [0.0] * (p + 1) + [i / spans for i in range(1, spans)] + [1.0] * (p + 1)
    k = p
    while k < n - 1 and t >= knots[k + 1]:
        k += 1
    d = [c[j + k - p] for j in range(p + 1)]
    for r in range(1, p + 1):
        for j in range(p, r - 1, -1):
            lo, hi = knots[j + k - p], knots[j + 1 + k - r]
            a = (t - lo) / (hi - lo) if hi > lo else 0
            d[j] = (1 - a) * d[j - 1] + a * d[j]
    return d[p]


def block():
    d = cc.Design("spl", show=False)
    s = d.sketch("sk", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("E", s, 20)
    return d


def corner(d):
    return d.edges().parallel("Z").max("X").max("Y")


def test_spline_radius_is_smooth_cubic():
    c = [2, 3, 4, 3, 2]
    assert spline_radius(c, 0) == 2 and spline_radius(c, 1) == 2
    assert spline_radius(c, 0.5) == pytest.approx(3.5)   # (N1, N2, N3 = 1/4, 1/2, 1/4 at the inner knot)


def test_spline_fillet_volume_follows_the_spline():
    d = block()
    c = [2, 3, 5, 3, 2]
    d.fillet("F", corner(d), "2 mm", kind="spline", radii=["3 mm", "5 mm", "3 mm"], radius2="2 mm")
    assert d.errors == {}, d.errors
    data = [f for f in d._definition()["features"] if f["name"] == "F"][0]["data"]
    assert data["kind"] == "spline" and len(data["radii"]) == 3
    # Each control radius a model parameter (a dimension of the feature, as Fusion's d-parameters).
    assert [d.params[r] for r in data["radii"]] == [pytest.approx(3), pytest.approx(5), pytest.approx(3)], data["radii"]
    # Removed: (1 - pi/4) r(z)^2 along the 20 mm edge.
    n = 2000
    integral = sum(spline_radius(c, (i + 0.5) / n) ** 2 for i in range(n)) / n * 20
    want = 40 * 30 * 20 - (1 - math.pi / 4) * integral
    vol = d.bodies[0]["volume"]
    assert vol == pytest.approx(want, rel=2e-4), (vol, want)
    # Not the piecewise-linear Variable fillet through the same values.
    lin = block()
    lin.fillet("F", corner(lin), "2 mm", kind="variable", radius2="2 mm",
               points=[(1 / 6, "3 mm"), (0.5, "5 mm"), (5 / 6, "3 mm")])
    assert lin.errors == {}, lin.errors
    assert abs(lin.bodies[0]["volume"] - vol) > 1.0


def test_spline_swap_ends_and_expressions():
    d = block()
    d.param("r", "2 mm")
    d.fillet("F", corner(d), "r", kind="spline", radii=["r * 2", "r * 1.5", "r"], radius2="r")
    assert d.errors == {}, d.errors
    face = d.faces().created_by(d, "F").first
    z1 = d.measure(face)["centroid"][2]
    v1 = d.bodies[0]["volume"]
    d.edit("F", swap_ends=True)
    assert d.errors == {}, d.errors
    face = d.faces().created_by(d, "F").first
    z2 = d.measure(face)["centroid"][2]
    assert abs(z1 - z2) > 0.5, "the big end moved to the other end"
    assert z1 + z2 == pytest.approx(20, abs=1e-3), "mirrored along the edge"
    assert d.bodies[0]["volume"] == pytest.approx(v1, rel=1e-6)
    # The parameter drives every radius.
    d.set(r="1.5 mm")
    assert d.errors == {}, d.errors
    assert d.bodies[0]["volume"] > v1


def test_spline_fillet_needs_its_control_radii():
    d = block()
    with pytest.raises(Exception) as e:
        d.fillet("F", corner(d), "2 mm", kind="spline", radius2="3 mm")
    assert "radii" in str(e.value)
    with pytest.raises(Exception) as e:
        d.fillet("F", corner(d), "2 mm", kind="sideways")
    assert "spline" in str(e.value)

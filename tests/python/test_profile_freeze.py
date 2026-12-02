"""An extrude keeps to the profiles it was made with: regions a later sketch edit adds are not
extruded (as Fusion: new profiles are picked by hand), while its own profiles follow the sketch."""

import pytest

import cleancad as cc


def volume(d):
    return sum(b["volume"] for b in d.bodies)


def test_auto_profiles_are_fixed_when_made():
    d = cc.Design("freeze", show=False)
    s = d.sketch("s", "XY")
    s.rect((0, 0), (40, 20))
    d.extrude("plate", s, "5 mm")
    prof = d._feature("plate")["data"]["profiles"]
    assert "regions" in prof and "select" not in prof
    assert volume(d) == pytest.approx(40 * 20 * 5)

    # A new closed region beside the plate: not extruded.
    s.circle((70, 10), r=5)
    assert volume(d) == pytest.approx(40 * 20 * 5)
    assert all(st == "ok" for _, _, st, _ in d.timeline())

    # The plate's own profile follows the sketch when it changes size (the free rectangle
    # stretches as the solver likes: it just has to grow).
    s.drag(_corner(s, 40, 20), (50, 20))
    assert volume(d) > 40 * 20 * 5 * 1.1


def test_new_island_is_a_hole_not_a_second_extrusion():
    d = cc.Design("island", show=False)
    s = d.sketch("s", "XY")
    s.rect((0, 0), (40, 20))
    d.extrude("plate", s, "5 mm")
    # Fusion: a circle drawn later inside the extruded profile splits it; the extrude keeps the
    # region it had (now with the hole), and the circle's own region isn't taken.
    s.circle((20, 10), r=4)
    import math
    assert volume(d) == pytest.approx((40 * 20 - math.pi * 16) * 5, rel=1e-4)


def test_picked_points_are_fixed_too():
    d = cc.Design("points", show=False)
    s = d.sketch("s", "XY")
    s.rect((0, 0), (40, 20))
    s.circle((20, 10), r=4)
    d.extrude("disc", s, "3 mm", profiles=[(20, 10)])
    assert "regions" in d._feature("disc")["data"]["profiles"]
    import math
    assert volume(d) == pytest.approx(math.pi * 16 * 3, rel=1e-4)
    # Moving the circle well away from the picked point: the extrude follows it.
    s.drag(_centre(s), (-30, 40))
    assert volume(d) == pytest.approx(math.pi * 16 * 3, rel=1e-4)


def _corner(s, x, y):
    for pid, p in _points(s).items():
        if abs(p[0] - x) < 1e-6 and abs(p[1] - y) < 1e-6:
            return pid
    raise AssertionError("no point at (%s, %s)" % (x, y))


def _centre(s):
    return _corner(s, 20, 10)


def _points(s):
    pts = s.points
    if isinstance(pts, dict):
        return {k: (v[0], v[1]) if isinstance(v, (list, tuple)) else (v["x"], v["y"]) for k, v in pts.items()}
    return {p["id"]: (p["x"], p["y"]) for p in pts}

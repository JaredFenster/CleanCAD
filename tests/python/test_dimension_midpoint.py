"""A distance to a line's midpoint, aligned / horizontal / vertical; radius <-> diameter by a patch."""
import math

import cleancad as cc


def test_midpoint_horizontal():
    d = cc.Design("m")
    s = d.sketch("s", "XY")
    l = s.line((2, 1), (22, 7))
    s.fix(l.p0)
    s.fix(l.p1)
    p = s.point((40, 30))
    s.distance(p, l, "25 mm", orient="horizontal", midpoint=True)
    st = s.status()
    assert st["solved"]
    x = s.points[p][0]
    assert abs(abs(x - 12) - 25) < 1e-6   # from the midpoint (12, 4), across x


def test_midpoint_aligned():
    d = cc.Design("m")
    s = d.sketch("s", "XY")
    l = s.line((2, 1), (22, 1))
    s.fix(l.p0)
    s.fix(l.p1)
    p = s.point((12, 12))
    s.distance(p, l, "8 mm", midpoint=True)
    assert s.status()["solved"]
    q = s.points[p]
    assert abs(math.hypot(q[0] - 12, q[1] - 1) - 8) < 1e-6


def test_radius_to_diameter_patch():
    d = cc.Design("r")
    s = d.sketch("s", "XY")
    c = s.circle((0, 0), r=5)
    k = s.dimensions[-1]["id"]
    s._edit(patch={k: {"type": "diameter"}}, values={k: "10 mm"})
    dims = s.dimensions
    assert dims[-1]["type"] == "diameter"
    assert abs([x for x in s.curves if x["type"] == "circle"][0]["radius"] - 5) < 1e-9

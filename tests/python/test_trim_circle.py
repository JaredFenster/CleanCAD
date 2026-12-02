"""Trimming a circle: the piece clicked goes, whatever crosses it (lines, circles, splines,
ellipses), on either side."""
import math

import cleancad as cc


def kept_mid(s):
    """The middle of the arc the circle became (None if it went whole)."""
    pts = s.points
    for cv in s.curves:
        if cv.get("type") == "arc":
            a, b, c = pts[cv["start"]], pts[cv["end"]], pts[cv["center"]]
            r = math.hypot(a[0] - c[0], a[1] - c[1])
            a0 = math.atan2(a[1] - c[1], a[0] - c[0])
            a1 = math.atan2(b[1] - c[1], b[0] - c[0])
            m = a0 + ((a1 - a0) % (2 * math.pi)) / 2
            return (c[0] + r * math.cos(m), c[1] + r * math.sin(m))
    return None


CROSSERS = {
    "line": lambda s: s.line((-20, 3), (20, 3)),
    "circle": lambda s: s.circle((0, 14), r=11),
    "ellipse": lambda s: s.ellipse((0, 12), (15, 12), 5),
    "spline": lambda s: s.spline((-20, 3), (-5, 8), (5, -2), (20, 3)),
}


def test_either_side_by_every_crosser():
    for name, cross in CROSSERS.items():
        for at, keep_sign in (((0, 10), -1), ((0, -10), 1)):
            d = cc.Design("t")
            s = d.sketch("s", "XY")
            c = s.circle((0, 0), r=10)
            cross(s)
            s.trim(c, at=at)
            m = kept_mid(s)
            assert m is not None, (name, at, "the circle went whole")
            assert m[1] * keep_sign > 0, (name, at, m)
            assert s.status()["solved"], (name, at)


def test_cut_at_angle_zero_tangent():
    # A line tangent at the circle's rightmost point (angle 0, a cut there twice: its end and
    # where it touches) and another ending on the circle: each click takes its own piece.
    for deg, keep_mid_deg in ((10, 244), (200, 64)):   # the other line meets it at 128.7 deg
        d = cc.Design("t")
        s = d.sketch("s", "XY")
        c = s.circle((0, 0), r=8)
        right = s.line((8, 0), (8, 20))   # its end at the tangent point
        s.vertical(right)
        s.tangent(right, c)
        other = s.line((-5, 6.245), (-5, 20))
        s.coincident(other.p0, c)
        s.trim(c, at=(8 * math.cos(math.radians(deg)), 8 * math.sin(math.radians(deg))))
        m = kept_mid(s)
        assert m is not None, deg
        ang = math.degrees(math.atan2(m[1], m[0])) % 360
        assert abs(ang - keep_mid_deg) < 30, (deg, ang)

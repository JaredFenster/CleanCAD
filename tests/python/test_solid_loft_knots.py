# A solid loft's spline sections on one knot vector (Common.h commonKnotSections, Sweep.cpp buildLoft): closed profiles of a
# spline and a line, each spline through its own spacing of points, as a scan's sections are. Lofted as they were, OCCT
# merges every section's knots (thousands of control points on the side face: the dense-surface warning); on one knot vector
# a light face, the same solid, the same face names.
import math

import cleancad as cc


def d_sections(d, name, common, sections=16, points=20):
    secs = []
    for k in range(sections):
        z = 8.0 * k
        if k == 0:
            s = d.sketch("%s_s%d" % (name, k), "XY")
        else:
            d.plane("%s_p%d" % (name, k), base="XY", offset="%g mm" % z)
            s = d.sketch("%s_s%d" % (name, k), "%s_p%d" % (name, k))
        rx, ry = 80 - 2.5 * k - 0.04 * k * k, 95 - 3.0 * k - 0.05 * k * k
        pts = []
        for i in range(points):
            t = math.pi * (0.05 + 0.9 * i / (points - 1)) ** (1.0 + 0.02 * k)   # (each section spaced its own way)
            pts.append((rx * math.cos(t), ry * math.sin(t)))
        sp = s.fit_spline(*pts)
        s.line(sp.points[-1], sp.points[0])   # (closed by a line: a D)
        secs.append({"sketch": s.id, "select": "auto"})
    return d.feature("loft", name, sections=secs, ruled=False, closed=False, op="new", common_knots=common)


def details(d, name):
    row = [r for r in d.info()["timeline"] if r["name"] == name][0]
    return row.get("details", {})


def names_of(d, body):
    return sorted(n for f in d.topology(body)["faces"] for n in (f.get("names") or []))


def test_a_solid_loft_of_spline_sections_is_light_and_the_same():
    d = cc.Design("solid loft knots", show=False)
    merged = d_sections(d, "Merged", False)
    assert merged.status == "warning" and "control points" in merged.messages[0], merged
    common = d_sections(d, "Common", True)
    assert common.status == "ok", common
    how = details(d, "Common")["sections"][0]
    assert how["edges"] == 16 and how["control_points"] <= 64 and how["worst"] <= 5e-3, how
    a, b = [x for x in d.bodies if x["name"] in ("Body1", "Body2")][:2]
    va, vb = d.measure(a["id"])["volume"], d.measure(b["id"])["volume"]
    assert abs(va - vb) / va < 1e-4, (va, vb)
    assert a["faces"] == b["faces"], (a, b)
    # The same faces by name: each side after its profile edge, the ends.
    strip = lambda ns: sorted(n.split(":", 1)[1] for n in ns if ":" in n)
    assert strip(names_of(d, a["id"])) == strip(names_of(d, b["id"])), (names_of(d, a["id"]), names_of(d, b["id"]))


def test_a_new_loft_from_python_gets_it_and_lines_stay_lines():
    d = cc.Design("solid loft python", show=False)
    s0 = d.sketch("a", "XY")
    s0.rect_center((0, 0), 40, 30)
    d.plane("p", base="XY", offset="30 mm")
    s1 = d.sketch("b", "p")
    s1.rect_center((0, 0), 20, 20)
    r = d.loft("L", [s0, s1])
    assert r.status == "ok", r
    assert "sections" not in details(d, "L")   # (only lines: nothing to refit)
    # A prismatoid: h / 6 (A0 + 4 Amid + A1), the middle 30 x 25.
    assert abs(d.measure(d.bodies[0]["id"])["volume"] - 30 / 6 * (1200 + 4 * 750 + 400)) < 1e-3
    assert d.bodies[0]["faces"] == 6

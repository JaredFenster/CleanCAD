"""Threads: modelled ones cut the ISO profile and end properly; cosmetic ones say where they're drawn and change nothing."""
import math

import pytest

import cleancad as cc

H = math.sqrt(3) / 2
GROOVE_EXTERNAL = (7 / 8 + 1 / 4) / 2 * (5 / 8 * H)      # the area of the groove on a bolt, per pitch squared
GROOVE_INTERNAL = (3 / 4 + 1 / 8) / 2 * (5 / 8 * H)      # in a nut


def rod(d="8 mm", h="20 mm"):
    doc = cc.Design("rod", show=False)
    s = doc.sketch("c", "XY")
    s.circle((0, 0), d=d)
    doc.extrude("rod", s, h)
    return doc


def mean_radius_external(d, pitch):
    return d / 2 - 5 / 8 * H * pitch / 2


def test_external_is_the_iso_profile():
    d = rod()
    v0 = d.volume()
    d.thread("T", d.faces().type("cylinder"), modeled=True)
    assert d.errors == {}
    P = 1.25
    # Full length and both ends open: the groove's area along a helix at its mean radius, for the whole length.
    area = GROOVE_EXTERNAL * P * P
    helix = 2 * math.pi * mean_radius_external(8, P) * (20 / P)
    assert v0 - d.volume() == pytest.approx(area * helix, rel=0.02)
    lo, hi = d.bodies[0]["bbox"]
    assert hi[0] - lo[0] == pytest.approx(8, abs=0.02), "the crests stay at the major diameter"
    assert hi[2] - lo[2] == pytest.approx(20, abs=1e-3), "and it's as long as it was"


def test_crests_and_roots_are_flat_at_the_right_diameters():
    d = rod()
    d.thread("T", d.faces().type("cylinder"), modeled=True)
    # Crest: part of the original cylinder is still there.
    crest = d.faces().type("cylinder").radius(4)
    assert len(crest) >= 1, "the crest is the cylinder itself"
    total = sum(f["size"] for f in crest)
    # A crest flat of P/8 along a helix: an eighth of the cylinder's area, as the rest is cut away. (Less the short shank nothing: full length.)
    assert total == pytest.approx(2 * math.pi * 4 * 20 / 8, rel=0.08)


def test_a_partial_thread_ends_in_a_run_out_inside_its_length():
    d = rod()
    v0 = d.volume()
    d.thread("T", d.faces().type("cylinder"), modeled=True, length="12 mm")
    assert d.errors == {}
    assert v0 * 0.85 < d.volume() < v0 * 0.98
    lo, hi = d.bodies[0]["bbox"]
    assert hi[2] - lo[2] == pytest.approx(20, abs=1e-3)
    # Nothing is cut past its 12 mm: the plain shank's still whole there.
    shank = d.faces().type("cylinder").radius(4)
    biggest = max(f["size"] for f in shank)
    assert biggest >= 2 * math.pi * 4 * (20 - 12) * 0.98
    # More cut than the plain groove cut square would at a shorter length, less than at the whole length.
    full = rod()
    full.thread("T", full.faces().type("cylinder"), modeled=True)
    assert v0 - full.volume() > v0 - d.volume()


def test_the_run_out_really_tapers():
    """The groove has to leave the surface gradually: its last faces end at the outside diameter, with no square wall across the groove."""
    d = rod()
    d.thread("T", d.faces().type("cylinder"), modeled=True, length="12 mm")
    planar_walls = [f for f in d.faces().type("plane") if abs(f["dir"][2]) < 0.5]
    assert planar_walls == [], "no flat end across the groove"


def test_against_a_shoulder_the_shoulder_is_left_whole():
    d = cc.Design("stud", show=False)
    s = d.sketch("c", "XY")
    s.circle((0, 0), d="20 mm")
    d.extrude("head", s, "5 mm")
    k = d.sketch("k", d.faces().normal("+Z").max("Z").first)
    k.circle((0, 0), d="8 mm")
    d.extrude("shaft", k, "15 mm", op="join")
    before = d.volume()
    shoulder = max(f["size"] for f in d.faces().normal("+Z"))
    d.thread("T", d.faces().type("cylinder").radius(4), modeled=True)
    assert d.errors == {}
    assert d.volume() < before
    now = max(f["size"] for f in d.faces().normal("+Z"))
    assert now == pytest.approx(shoulder, rel=1e-6), "the groove stops short of the shoulder"
    assert max(f["size"] for f in d.faces().normal("-Z")) == pytest.approx(math.pi * 100, rel=1e-6)


def test_tapped_hole_modelled_blind_and_through():
    d = cc.Design("nut", show=False)
    s = d.sketch("b", "XY")
    s.rect_center((0, 0), 40, 20)
    d.extrude("B", s, 15)
    k = d.sketch("k", d.faces().normal("+Z").max("Z").first)
    k.point((-10, 0))
    k.point((10, 0))
    d.hole("H", k, size="M8", tap="tapped", extent="all", tip="flat", modeled=True)
    assert d.errors == {}
    v = d.volume()
    # Two M8 tap drills through, with a groove: the groove reaches M8's major diameter.
    drill = 2 * math.pi * (6.8 / 2) ** 2 * 15
    assert v < 40 * 20 * 15 - drill
    assert v > 40 * 20 * 15 - 2 * math.pi * 4 ** 2 * 15, "it doesn't take more than the major diameter would"

    e = cc.Design("blind", show=False)
    s = e.sketch("b", "XY")
    s.rect_center((0, 0), 30, 30)
    e.extrude("B", s, 30)
    k = e.sketch("k", e.faces().normal("+Z").max("Z").first)
    k.point((3, 0))
    e.hole("H", k, size="M6", tap="tapped", depth="15 mm", modeled=True)
    assert e.errors == {}
    lo, hi = e.bodies[0]["bbox"]
    assert lo[0] == pytest.approx(-15, abs=1e-3)


def test_left_handed_mirrors_the_right_handed():
    a = rod()
    a.thread("T", a.faces().type("cylinder"), modeled=True, length="12 mm")
    b = rod()
    b.thread("T", b.faces().type("cylinder"), modeled=True, length="12 mm", right_handed=False)
    assert b.errors == {}
    assert b.volume() == pytest.approx(a.volume(), rel=2e-3)


@pytest.mark.parametrize("size,diameter,length", [("M3", "3 mm", "8 mm"), ("M6", "6 mm", "40 mm"), ("M20", "20 mm", "30 mm")])
def test_other_sizes(size, diameter, length):
    d = rod(diameter, length)
    v0 = d.volume()
    d.thread("T", d.faces().type("cylinder"), modeled=True, size=size)
    assert d.errors == {}, d.errors
    assert 0.6 * v0 < d.volume() < v0


def test_too_short_says_so_or_ends_square():
    d = rod("8 mm", "20 mm")
    d.thread("T", d.faces().type("cylinder"), modeled=True, length="0.2 mm", offset="5 mm")
    assert "too short" in str(d.errors), d.errors


def test_a_face_too_small_for_the_size_says_so():
    d = rod("3 mm", "20 mm")
    d.thread("T", d.faces().type("cylinder"), modeled=True, size="M2")
    # (Too far from M2 to be resized to it, as Fusion would: threaded as it is, which is said.)
    assert d.timeline()[-1][2] == "warning" and "too far from M2" in str(d.errors), d.errors
    e = rod("1 mm", "20 mm")
    e.thread("T", e.faces().type("cylinder"), modeled=True, size="M3")
    assert "no material" in str(e.errors), e.errors


def test_the_mesh_is_fine_where_the_thread_is(tmp_path):
    """The helix must not show as a polygon: many segments a turn. A plain rod's mesh isn't touched by it."""
    d = rod()
    d.thread("T", d.faces().type("cylinder"), modeled=True)
    assert d.errors == {}
    out, plain_out = tmp_path / "t.stl", tmp_path / "p.stl"
    d.export(str(out), binary=True)
    plain = rod()
    plain.export(str(plain_out), binary=True)
    triangles = int.from_bytes(out.read_bytes()[80:84], "little")
    plain_triangles = int.from_bytes(plain_out.read_bytes()[80:84], "little")
    turns = 20 / 1.25
    # Four bands a turn, two triangles a segment, at least 40 segments a turn.
    assert triangles > turns * 4 * 2 * 40, triangles
    assert plain_triangles < 400, plain_triangles


# ---- Cosmetic

def test_cosmetic_changes_nothing_and_says_where_it_is_drawn():
    d = rod()
    v0, faces = d.volume(), d.bodies[0]["faces"]
    d.thread("T", d.faces().type("cylinder"), length="12 mm", offset="2 mm")
    assert d.errors == {}
    assert d.volume() == v0 and d.bodies[0]["faces"] == faces, "no geometry changes"
    t = d.info()["threads"][0]
    assert t["designation"] == "M8x1.25"
    drawn = t["drawn"]
    assert len(drawn) == 1
    assert drawn[0]["body"] == d.bodies[0]["id"]
    assert drawn[0]["radius"] == pytest.approx(4)
    assert drawn[0]["start"] == pytest.approx(2) and drawn[0]["end"] == pytest.approx(14)


def test_cosmetic_full_length_and_through_a_hole_of_no_depth_of_its_own():
    d = rod()
    d.thread("T", d.faces().type("cylinder"))
    t = d.info()["threads"][0]["drawn"][0]
    assert t["start"] == 0 and t["end"] == pytest.approx(20)
    e = cc.Design("plate", show=False)
    s = e.sketch("b", "XY")
    s.rect_center((0, 0), 30, 30)
    e.extrude("B", s, 12)
    k = e.sketch("k", e.faces().normal("+Z").max("Z").first)
    k.point((3, 0))
    e.hole("H", k, size="M6", tap="tapped", extent="all", tip="flat")
    th = e.info()["threads"][0]
    assert th["internal"] is True
    assert th["length"] == pytest.approx(12), "the wall's own length, not 'through all's'"
    assert th["drawn"][0]["end"] - th["drawn"][0]["start"] == pytest.approx(12)


def test_cosmetic_blind_starts_from_the_mouth_of_the_hole():
    e = cc.Design("blind", show=False)
    s = e.sketch("b", "XY")
    s.rect_center((0, 0), 30, 30)
    e.extrude("B", s, 30)
    k = e.sketch("k", e.faces().normal("+Z").max("Z").first)
    k.point((3, 0))
    e.hole("H", k, size="M6", tap="tapped", depth="20 mm", thread_depth="8 mm")
    assert e.errors == {}
    t = e.info()["threads"][0]["drawn"][0]
    a = t["origin"][2] + t["direction"][2] * t["start"]
    b = t["origin"][2] + t["direction"][2] * t["end"]
    assert sorted([a, b]) == pytest.approx([22, 30]), "the top 8 mm of the wall, whichever way the cylinder runs"


def test_cosmetic_follows_the_body_and_the_edit():
    d = rod()
    d.thread("T", d.faces().type("cylinder"))
    d.move_body("M", ["Body1"], x=50)
    t = d.info()["threads"][0]["drawn"][0]
    assert t["origin"][0] == pytest.approx(50), "it moves with the body"
    d.edit("rod", distance="30 mm")
    t = d.info()["threads"][0]["drawn"][0]
    assert t["end"] - t["start"] == pytest.approx(30), "full length follows the face"


LAYERS = {"visible": 0, "hidden": 1, "tangent": 2}


def _lines(geometry, layer):
    return [s["points"] for s in geometry["strokes"] if s["layer"] == LAYERS[layer]]


def test_a_cosmetic_thread_on_a_drawing():
    d = rod()
    plain = d.drawing("Plain")
    plain.view("front", at=(100, 150), scale=4)
    plain.view("top", at=(250, 150), scale=4)
    before = plain.geometry()
    d.thread("T", d.faces().type("cylinder"), length="12 mm")
    dr = d.drawing("Threaded")
    dr.view("front", at=(100, 150), scale=4)
    dr.view("top", at=(250, 150), scale=4)
    g = dr.geometry()
    added = len(_lines(g, "tangent")) - len(_lines(before, "tangent"))
    assert added == 3, "two lines side on, a three-quarter circle end on"
    # Side on: 12 mm long at the minor diameter, each scaled by 4.
    side = [s for s in _lines(g, "tangent") if len(s) == 2]
    lengths = sorted(round(math.dist(*s), 3) for s in side)
    assert lengths[-2:] == [48.0, 48.0], lengths
    xs = sorted(s[0][0] for s in side if round(math.dist(*s), 3) == 48)
    assert xs[1] - xs[0] == pytest.approx(4 * (8 - 2 * 0.61343 * 1.25), abs=1e-3)
    arc = [s for s in _lines(g, "tangent") if len(s) > 40][-1]
    centre = (250, 150)
    assert all(math.dist(p, centre) == pytest.approx(4 * (4 - 0.61343 * 1.25), abs=0.05) for p in arc)


def test_a_tapped_hole_is_dashed_at_its_major_diameter_and_solid_in_a_section():
    e = cc.Design("plate", show=False)
    s = e.sketch("b", "XY")
    s.rect_center((0, 0), 30, 30)
    e.extrude("B", s, 12)
    k = e.sketch("k", e.faces().normal("+Z").max("Z").first)
    k.point((3, 0))
    e.hole("H", k, size="M6", tap="tapped", extent="all", tip="flat")
    dr = e.drawing("S")
    front = dr.view("front", at=(120, 150), scale=4)
    hidden = [s for s in _lines(dr.geometry(), "hidden") if len(s) == 2 and round(math.dist(*s), 3) == 48]
    xs = sorted(s[0][0] for s in hidden)
    assert len(xs) >= 2 and any(abs((b - a) - 24) < 1e-3 for a in xs for b in xs), xs
    top = dr.view("top", at=(300, 150), scale=4)
    u0, v0, u1, v1 = dr.bounds(top)
    cut = dr.section(top, ((u0 - 5, 0), (u1 + 5, 0)))
    g = dr.geometry()
    solid = [s for s in _lines(g, "tangent") if len(s) == 2 and round(math.dist(*s), 3) == 48]
    assert len(solid) >= 2, "in the section the major diameter's lines are seen"


def test_a_cosmetic_thread_in_a_headless_picture(tmp_path):
    plain = rod()
    threaded = rod()
    threaded.thread("T", threaded.faces().type("cylinder"))
    a = cc.view.render(plain, None, view="front", size=(300, 500), edges=False)
    b = cc.view.render(threaded, None, view="front", size=(300, 500), edges=False)
    assert a != b, "the thread shows"
    import zlib, struct
    def rows(png):
        # (A plain PNG of our own writing: IHDR, then IDAT with filter bytes.)
        w, h = struct.unpack(">II", png[16:24])
        data = b""
        i = 8
        while i < len(png):
            n = struct.unpack(">I", png[i:i + 4])[0]
            kind = png[i + 4:i + 8]
            if kind == b"IDAT":
                data += png[i + 8:i + 8 + n]
            i += 12 + n
        raw = zlib.decompress(data)
        stride = len(raw) // h
        return w, h, raw, stride
    w, h, raw, stride = rows(b)
    column = [raw[y * stride + 1 + (w // 2) * (stride - 1) // w] for y in range(h)]
    middle = column[h // 4: 3 * h // 4]
    changes = sum(1 for x, y in zip(middle, middle[1:]) if abs(x - y) > 6)
    assert changes > 10, "bands down the rod"


# ---- Resized to the size, as Fusion's

def plate_with_hole(dia="5 mm"):
    d = cc.Design("plate", show=False)
    s = d.sketch("b", "XY")
    s.rect_center((0, 0), 30, 30)
    s.circle((0, 0), d=dia)
    d.extrude("B", s, 12)
    return d


M6_MINOR = 6 - 1.0825317547305482 * 1.0   # ISO 68-1's basic minor diameter, D1: 4.917


@pytest.mark.parametrize("modeled", [False, True])
def test_an_internal_thread_takes_the_hole_to_its_minor_diameter(modeled):
    d = plate_with_hole("5 mm")
    v0 = d.volume()
    d.thread("T", d.faces().type("cylinder"), size="M6", modeled=modeled)
    assert d.errors == {}, d.errors
    if not modeled:
        hole = d.faces().type("cylinder")
        assert len(hole) == 1 and 2 * hole[0]["r"] == pytest.approx(M6_MINOR, abs=1e-6)
        assert d.volume() == pytest.approx(v0 + math.pi * (2.5 ** 2 - (M6_MINOR / 2) ** 2) * 12, rel=1e-6)
        t = d.info()["threads"][0]
        assert t["designation"] == "M6x1" and t["internal"] is True
        assert t["drawn"][0]["radius"] == pytest.approx(M6_MINOR / 2, abs=1e-6)
    else:
        # The crests at the minor diameter, the roots out at the major.
        crests = d.faces().type("cylinder")
        assert crests and all(2 * f["r"] == pytest.approx(M6_MINOR, abs=1e-6) for f in crests)
        assert d.volume() < v0 + math.pi * (2.5 ** 2 - (M6_MINOR / 2) ** 2) * 12


@pytest.mark.parametrize("modeled", [False, True])
def test_an_external_thread_takes_the_rod_to_its_major_diameter(modeled):
    d = rod("6.3 mm", "20 mm")
    d.thread("T", d.faces().type("cylinder"), size="M6", modeled=modeled)
    assert d.errors == {}, d.errors
    lo, hi = d.bodies[0]["bbox"]
    assert hi[0] - lo[0] == pytest.approx(6, abs=1e-4), "the crests at M6's major diameter"
    if not modeled:
        assert d.volume() == pytest.approx(math.pi * 3 ** 2 * 20, rel=1e-6)
        assert d.info()["threads"][0]["drawn"][0]["radius"] == pytest.approx(3, abs=1e-6)
    else:
        assert d.volume() < math.pi * 3 ** 2 * 20


def test_older_threads_leave_the_face_as_it_was():
    d = plate_with_hole("5 mm")
    v0 = d.volume()
    d._add_feature("thread", "Old", {"faces": [d.ref(d.faces().type("cylinder").first)], "size": "M6", "modeled": False})
    assert d.errors == {}
    assert d.volume() == pytest.approx(v0)
    assert 2 * d.faces().type("cylinder")[0]["r"] == pytest.approx(5)


def test_a_resized_thread_follows_an_edit():
    d = plate_with_hole("4.5 mm")
    d.thread("T", d.faces().type("cylinder"), size="M6")
    assert 2 * d.faces().type("cylinder")[0]["r"] == pytest.approx(M6_MINOR, abs=1e-6)
    d.edit("T", size="M5")
    assert d.errors == {}, d.errors
    assert 2 * d.faces().type("cylinder")[0]["r"] == pytest.approx(5 - 1.0825317547305482 * 0.8, abs=1e-6)


def test_far_from_the_size_it_is_threaded_as_it_is():
    d = plate_with_hole("6.6 mm")   # a clearance hole
    d.thread("T", d.faces().type("cylinder"), size="M6")
    assert d.timeline()[-1][2] == "warning" and "too far from M6" in str(d.errors), d.errors
    assert 2 * d.faces().type("cylinder")[0]["r"] == pytest.approx(6.6)

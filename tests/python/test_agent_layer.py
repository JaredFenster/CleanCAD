"""The agent layer: nothing the app can do goes missing from Python; pictures with no GPU; variants and optimisation."""
import os
import struct
import time
import zlib

import pytest

import cleancad as cc
from cleancad.design import FEATURE_METHODS, Design


def plate(w="40 mm", h="30 mm", t="5 mm"):
    d = cc.Design("plate", show=False)
    d.param("w", w)
    d.param("h", h)
    d.param("t", t)
    s = d.sketch("sk", "XY")
    s.rect_center((0, 0), "w", "h")
    d.extrude("E", s, "t")
    assert not d.errors, d.errors
    return d


def png_size(data):
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    return struct.unpack(">II", data[16:24])


def png_pixels(data):
    """(width, height, rows of RGBA tuples), read with the standard library."""
    w, h = png_size(data)
    pos, idat = 8, b""
    while pos < len(data):
        n = struct.unpack(">I", data[pos:pos + 4])[0]
        tag = data[pos + 4:pos + 8]
        if tag == b"IDAT":
            idat += data[pos + 8:pos + 8 + n]
        pos += 12 + n
    raw = zlib.decompress(idat)
    rows, prev, stride = [], bytearray(w * 4), w * 4
    at = 0
    for _ in range(h):
        f = raw[at]
        line = bytearray(raw[at + 1:at + 1 + stride])
        at += 1 + stride
        for i in range(stride):
            a = line[i - 4] if i >= 4 else 0
            b = prev[i]
            c = prev[i - 4] if i >= 4 else 0
            if f == 1:
                line[i] = (line[i] + a) & 255
            elif f == 2:
                line[i] = (line[i] + b) & 255
            elif f == 3:
                line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(line)
        prev = line
    return w, h, rows


def pixel(image, x, y):
    w, h, rows = image
    r = rows[int(y)]
    return tuple(r[int(x) * 4:int(x) * 4 + 3])


# ---- Parity

def test_every_feature_type_has_a_method():
    types = set(cc.feature_types())
    assert len(types) > 50
    missing = types - set(FEATURE_METHODS)
    assert not missing, "feature types with no friendly method named in FEATURE_METHODS: %s" % sorted(missing)
    stale = set(FEATURE_METHODS) - types
    assert not stale, "FEATURE_METHODS names types that aren't real: %s" % sorted(stale)
    for t, method in FEATURE_METHODS.items():
        assert callable(getattr(Design, method, None)), "%s: no Design.%s" % (t, method)


def test_generic_feature_is_the_friendly_one():
    a = cc.Design("a", show=False)
    b = cc.Design("b", show=False)
    for d in (a, b):
        s = d.sketch("sk", "XY")
        s.rect_center((0, 0), 40, 30)
    a.extrude("E", a.sketch_of("sk"), 7)
    # The op's own form, as stored (its d-parameter written out: that name is the first design's).
    data = dict(a._feature("E")["data"], distance="7 mm")
    b.feature("extrude", "E", **data)
    assert not b.errors, b.errors
    assert b.bodies[0]["volume"] == pytest.approx(a.bodies[0]["volume"])
    with pytest.raises(cc.OpError):
        b.feature("no_such_feature", "X")


def test_generic_feature_can_preview():
    d = cc.Design("t", show=False)
    s = d.sketch("sk", "XY")
    s.rect_center((0, 0), 10, 10)
    made = d.feature("extrude", "E", preview=True, profiles={"sketch": s.id, "select": "auto"}, distance="5 mm")
    assert made["bodies"], made
    assert not d.bodies, "a preview commits nothing"


def test_a_line_cant_be_constrained_to_nothing():
    d = cc.Design("t", show=False)
    s = d.sketch("sk", "XY")
    l = s.line((0, 0), (40, 0))
    s.horizontal(l)
    with pytest.raises(cc.OpError, match="shrink"):
        s.vertical(l)
    with pytest.raises(cc.OpError, match="shrink"):
        s.coincident(l.p0, l.p1)
    assert not d.errors, d.errors
    assert s.points[str(l.p1)][0] == pytest.approx(40), "refused, and unchanged"


# ---- Pictures with no GPU

def test_render_writes_a_png(tmp_path):
    d = plate()
    p = cc.view.render(d, tmp_path / "a.png", size=(320, 200))
    data = open(p, "rb").read()
    assert png_size(data) == (320, 200)


def test_render_returns_bytes_and_is_deterministic():
    d = plate()
    a = cc.view.render(d, size=(200, 150))
    b = cc.view.render(d, size=(200, 150))
    assert isinstance(a, bytes) and a == b


def test_render_shows_the_model_where_it_is():
    d = plate(w="80 mm", h="40 mm", t="10 mm")
    img = png_pixels(cc.view.render(d, view="top", size=(400, 300), background="#ffffff", edges=False))
    assert pixel(img, 200, 150) != (255, 255, 255), "the middle is the plate"
    assert pixel(img, 5, 5) == (255, 255, 255), "the corner is the background"
    # Fitted, 2:1, with a margin: wide reaches near the sides, and its top and bottom stop well short.
    assert pixel(img, 30, 150) != (255, 255, 255)
    assert pixel(img, 200, 40) == (255, 255, 255)


def test_views_look_different_and_match_the_window_convention():
    d = cc.Design("t", show=False)
    d.box("B", 40, 10, 30)
    front = png_pixels(cc.view.render(d, view="front", size=(300, 300), background="#ffffff", edges=False))
    right = png_pixels(cc.view.render(d, view="right", size=(300, 300), background="#ffffff", edges=False))
    def width(img):
        row = img[2][150]
        xs = [x for x in range(img[0]) if tuple(row[x * 4:x * 4 + 3]) != (255, 255, 255)]
        return max(xs) - min(xs)
    assert width(front) > 2.5 * width(right)   # 40 wide from the front (X), 10 from the right (Y)
    with pytest.raises(ValueError):
        cc.view.render(d, view="sideways")
    assert cc.view.render(d, view=(30, 20), size=(50, 50))


def test_render_colours_and_see_through():
    d = plate()
    d.appearance("Body1", "#c02020")
    img = png_pixels(cc.view.render(d, view="top", size=(200, 150), background="#ffffff", edges=False))
    r, g, b = pixel(img, 100, 75)
    assert r > 2 * g and r > 2 * b, (r, g, b)
    d.opacity("Body1", 0.25)
    img = png_pixels(cc.view.render(d, view="top", size=(200, 150), background="#ffffff", edges=False))
    r2, g2, b2 = pixel(img, 100, 75)
    assert g2 > g + 60, "see-through shows the white behind it: %s" % ((r2, g2, b2),)


def test_render_edges_draw_ink():
    d = plate(w="80 mm", h="60 mm")
    on = png_pixels(cc.view.render(d, view="top", size=(300, 300), background="#ffffff", edges=True))
    off = png_pixels(cc.view.render(d, view="top", size=(300, 300), background="#ffffff", edges=False))
    assert on[2] != off[2]
    # Somewhere along the plate's edge there's ink; never with edges off.
    darkest = lambda img: min(sum(img[2][y][x * 4:x * 4 + 3]) for y in range(0, 300, 3) for x in range(0, 300, 3))
    assert darkest(on) < darkest(off)


def test_render_a_mesh_a_surface_and_an_empty_design(tmp_path):
    d = plate()
    d.tessellate("T")
    assert png_size(cc.view.render(d, size=(100, 100)))
    e = cc.Design("empty", show=False)
    assert png_size(cc.view.render(e, size=(100, 100))) == (100, 100)
    with pytest.raises(Exception):
        cc.view.render(e, size=(0, 100))


def test_render_places_what_an_assembly_places():
    d = plate()
    p = d.component("Part")
    s = d.sketch("sk2", "XY")
    s.rect_center((0, 0), 20, 20)
    d.extrude("E2", s, 5)
    d.activate()
    d.move_occurrence(p, x=200)
    img = png_pixels(cc.view.render(d, view="top", size=(600, 200), background="#ffffff", edges=False))
    row = img[2][100]
    xs = [x for x in range(600) if tuple(row[x * 4:x * 4 + 3]) != (255, 255, 255)]
    assert xs and max(xs) - min(xs) > 400, "the plate at 0 and the part at 200, spread across"


def test_annotations_show_on_the_picture_and_go():
    d = plate()
    before = cc.view.render(d, size=(300, 200), view="top")
    i = cc.view.annotate(d, (0, 0, 5), "this Boss")
    assert i == 0 and cc.view.annotations(d)[0]["text"] == "this Boss"
    marked = cc.view.render(d, size=(300, 200), view="top")
    assert marked != before
    assert cc.view.render(d, size=(300, 200), view="top", annotations=False) == before
    img = png_pixels(marked)
    r, g, b = pixel(img, 150, 100)
    assert r > 180 and g < 90, "the dot is at the point: %s" % ((r, g, b),)
    cc.view.clear(d)
    assert cc.view.annotations(d) == []
    assert cc.view.render(d, size=(300, 200), view="top") == before
    # Not in the design: no undo step, and it says nothing to anyone else's design.
    assert not cc.Design("other", show=False)._doc.can_undo


# ---- Variants

def test_fork_is_separate():
    d = plate()
    undo_before = d._doc.undo_label
    f = cc.fork(d)
    f.set(w="100 mm")
    assert f.bodies[0]["volume"] == pytest.approx(100 * 30 * 5)
    assert d.bodies[0]["volume"] == pytest.approx(40 * 30 * 5)
    assert d._doc.undo_label == undo_before
    assert not f._doc.can_redo
    f.undo()
    assert f.bodies[0]["volume"] == pytest.approx(40 * 30 * 5)
    assert not f._doc.can_undo, "a fork starts with an empty history"


def test_variants_builds_them_all_in_order():
    d = plate()
    vals = cc.grid(w=[40, 50, 60], t=[3, 5])
    assert len(vals) == 6 and vals[0] == {"w": 40, "t": 3}
    out = cc.variants(d, vals, measure=lambda v: v.bodies[0]["volume"])
    assert [r["params"] for r in out] == vals
    for r in out:
        assert r["ok"], r
        assert r["value"] == pytest.approx(r["params"]["w"] * 30 * r["params"]["t"])
    assert d.params["w"] == pytest.approx(40), "the design itself isn't touched"


def test_variants_takes_expressions_and_keeps_designs():
    d = plate()
    out = cc.variants(d, [{"w": "h * 2"}], keep=True)
    assert out[0]["design"].bodies[0]["volume"] == pytest.approx(60 * 30 * 5)


def test_a_variant_that_cant_build_says_so_and_the_rest_go_on():
    d = plate()
    d.fillet("F", d.edges().parallel("Z"), "4 mm")
    assert not d.errors, d.errors
    out = cc.variants(d, [{"w": 40}, {"w": 4}, {"no_such": 1}, {"w": 80}], measure=lambda v: v.bodies[0]["volume"])
    assert out[0]["ok"] and out[3]["ok"]
    assert not out[1]["ok"] and out[1]["errors"], out[1]
    assert not out[2]["ok"] and "no_such" in out[2]["error"]
    assert out[3]["value"] > out[0]["value"]


def test_variants_really_run_at_once():
    if (os.cpu_count() or 1) < 4:
        pytest.skip("needs four cores")
    d = cc.Design("heavy", show=False)
    d.param("n", "9 mm")
    s = d.sketch("sk", "XY")
    s.rect_center((0, 0), 120, 120)
    for x in range(-50, 51, 20):
        for y in range(-50, 51, 20):
            s.circle((x, y), d="n")
    d.extrude("E", s, 8)
    d.fillet("F", d.edges().type("circle").max("Z"), "0.5 mm")
    assert not d.errors, d.errors
    values = [{"n": 5 + i * 0.25} for i in range(8)]
    t0 = time.perf_counter()
    one = cc.variants(d, values, threads=1)
    serial = time.perf_counter() - t0
    values = [{"n": 5.1 + i * 0.25} for i in range(8)]   # (others, so the cache doesn't answer)
    t0 = time.perf_counter()
    many = cc.variants(d, values, threads=8)
    parallel = time.perf_counter() - t0
    print("variants: serial %.2f s, parallel %.2f s" % (serial, parallel))
    assert all(r["ok"] for r in one + many)
    assert parallel < serial * 0.75, (serial, parallel)


def test_a_cache_is_shared_so_unchanged_work_isnt_repeated():
    d = plate()
    d.param("unused", "1 mm")
    d.bodies
    t0 = time.perf_counter()
    out = cc.variants(d, [{"unused": 2 + i} for i in range(20)])
    assert all(r["ok"] for r in out)
    assert time.perf_counter() - t0 < 2.0


# ---- Optimisation

def test_optimize_finds_a_target():
    d = plate()
    r = cc.optimize(d, lambda v: abs(v.bodies[0]["volume"] - 12000), {"w": (10, 100)}, max_evals=60)
    assert r["ok"]
    assert r["params"]["w"] == pytest.approx(80, abs=1)
    assert d.params["w"] == pytest.approx(40), "not applied unless asked"
    assert r["evals"] <= 60


def test_optimize_two_variables_with_a_constraint():
    # The least volume with at least 3000 mm2 of top area: t goes to its bound, the area to the constraint.
    d = plate()
    def area(v):
        b = v.bodies[0]["bbox"]
        return (b[1][0] - b[0][0]) * (b[1][1] - b[0][1])
    # (w's bound past where the constraint holds: at 100 exactly, the area is 3000 only to the solver's 1e-12, which a tight
    # box no longer pads.)
    r = cc.optimize(d, lambda v: v.bodies[0]["volume"], {"w": (20, 120), "t": (2, 10)}, constraints=[lambda v: area(v) - 3000], max_evals=150)
    assert r["ok"], r
    assert r["params"]["t"] == pytest.approx(2, abs=0.1)
    assert r["params"]["w"] * 30 == pytest.approx(3000, rel=0.03)
    assert r["value"] == pytest.approx(6000, rel=0.06)


def test_optimize_maximize_and_apply():
    d = plate()
    undo = d._doc.undo_label
    r = cc.optimize(d, lambda v: v.bodies[0]["volume"], {"t": (1, 9)}, maximize=True, apply=True, max_evals=40)
    assert r["params"]["t"] == pytest.approx(9, abs=0.05)
    assert d.params["t"] == pytest.approx(r["params"]["t"])
    assert d._doc.undo_label != undo or d._doc.can_undo
    d.undo()
    assert d.params["t"] == pytest.approx(5), "one undo step"


def test_optimize_steers_round_what_wont_build():
    d = plate(w="40 mm", h="30 mm", t="5 mm")
    d.fillet("F", d.edges().parallel("Z"), "10 mm")
    assert not d.errors, d.errors
    # Below w = 20 the fillet can't fit: the optimiser must not settle there.
    r = cc.optimize(d, lambda v: v.bodies[0]["volume"], {"w": (5, 60)}, start={"w": 40}, max_evals=60)
    assert r["ok"]
    assert 20 <= r["params"]["w"] < 25, r["params"]


def test_optimize_refuses_nonsense():
    d = plate()
    with pytest.raises(ValueError):
        cc.optimize(d, lambda v: 0, {})
    with pytest.raises(ValueError):
        cc.optimize(d, lambda v: 0, {"w": (5, 5)})
    with pytest.raises(KeyError):
        cc.optimize(d, lambda v: 0, {"zz": (1, 5)})


def test_optimize_with_an_angle_parameter():
    d = cc.Design("t", show=False)
    d.param("a", "45 deg")
    s = d.sketch("sk", "XY")
    l1 = s.line((0, 0), (40, 0))
    l2 = s.line(l1.p1, (40, 30))
    l3 = s.line(l2.p1, l1.p0)
    s.horizontal(l1)
    s.vertical(l2)
    s.length(l1, "40 mm")
    s.angle(l1, l3, "a")
    d.extrude("E", s, 5)
    assert not d.errors, d.errors
    r = cc.optimize(d, lambda v: abs(v.bodies[0]["volume"] - 0.5 * 40 * 40 * 5), {"a": (20, 70)}, start={"a": 30}, max_evals=50)
    assert r["params"]["a"] == pytest.approx(45, abs=1)

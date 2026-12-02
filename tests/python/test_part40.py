"""Phase 4's "done when": a 40-feature real part survives editing its early sketch dimensions
with every downstream fillet and hole still correct.

The part (tests/parts/bracket40.py) is built once; then its early parameters are edited. After
each edit every feature must build, every reference must resolve by its name (not by position),
and the result must be the part a fresh build at the new values gives (same volume, area, face
and edge counts), with the fillets and holes where they belong.
"""

import math
import os
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "parts"))
import bracket40  # noqa: E402


def check(d, values):
    tl = d.timeline()
    bad = [(n, st, m) for n, _, st, m in tl if st != "ok"]
    assert bad == [], bad
    weak = [(t["name"], r) for t in d.info()["timeline"] for r in t.get("refs", [])
            if r["how"] not in ("name", "context")]
    assert weak == [], weak
    fresh = bracket40.build(**values)
    a, b = bracket40.summary(d), bracket40.summary(fresh)
    assert a["faces"] == b["faces"] and a["edges"] == b["edges"] and a["bodies"] == b["bodies"]
    assert a["threads"] == b["threads"] == 3
    assert a["volume"] == pytest.approx(b["volume"], rel=1e-7)
    assert a["area"] == pytest.approx(b["area"], rel=1e-7)


def mm(v):
    return float(v.split()[0])


def holes_where_they_belong(d, values):
    p = dict(bracket40.DEFAULTS)
    p.update(values)
    w, dd, wt, hb, e = (mm(p[k]) for k in ("w", "d", "wt", "hb", "e"))
    # The bore: a 16 mm cylinder on the axis x = 0, z = hb.
    bore = d.faces().type("cylinder").radius(mm(p["bore"]) / 2)
    assert len(bore) == 1
    assert bore[0]["c"][0] == pytest.approx(0, abs=1e-6) and bore[0]["c"][2] == pytest.approx(hb, abs=1e-6)
    # Mounting holes (M5 normal clearance 5.5 mm) at the four corners.
    walls = d.faces().type("cylinder").radius(2.75)
    xy = sorted((round(f["c"][0], 4), round(f["c"][1], 4)) for f in walls)
    want = sorted((round(sx * (w / 2 - e), 4), round(y, 4)) for sx in (-1, 1) for y in (-(dd / 2 - e), dd / 2 - wt - e - 3))
    assert xy == want
    # The corner fillets: four 4 mm cylinders at the plate's outline corners.
    corners = d.faces().created_by(d, "corners").type("cylinder").radius(4)
    assert len(corners) == 4
    for f in corners:
        assert abs(f["c"][0]) == pytest.approx(w / 2 - 4 + 8 / math.pi, abs=1e-6)


@pytest.fixture(scope="module")
def part():
    d = bracket40.build()
    return d


def test_the_part_has_forty_features(part):
    tl = part.timeline()
    assert len(tl) >= 40
    assert all(st == "ok" for _, _, st, _ in tl), [(n, m) for n, _, st, m in tl if st != "ok"]
    holes_where_they_belong(part, {})


@pytest.mark.parametrize("values", [
    {"w": "100 mm"},
    {"w": "100 mm", "d": "60 mm"},
    {"w": "100 mm", "d": "60 mm", "t": "10 mm"},
    {"w": "90 mm", "d": "56 mm", "t": "10 mm", "hb": "40 mm", "Db": "32 mm"},
    {"w": "70 mm", "d": "46 mm", "t": "7 mm", "hw": "68 mm", "wt": "9 mm", "hb": "36 mm"},
])
def test_editing_early_dimensions(part, values):
    d = part
    with d.transaction("edit"):
        for k, v in values.items():
            d.set(**{k: v})
    check(d, values)
    holes_where_they_belong(d, values)
    d.undo()


def test_editing_the_base_sketch_itself(part):
    """Change the rectangle's dimension in the base sketch (not the parameter it uses)."""
    d = part
    s = d.sketch_of("sk_base")
    dim = [k for k in s.dimensions if k.get("param")][0]
    d.set(**{dim["param"]: "w + 10 mm"})
    assert all(st == "ok" for _, _, st, _ in d.timeline())
    weak = [r for t in d.info()["timeline"] for r in t.get("refs", []) if r["how"] not in ("name", "context")]
    assert weak == []
    d.undo()

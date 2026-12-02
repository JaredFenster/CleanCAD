"""d.sheet_check (findings 36): design-for-manufacture rules on sheet parts, each finding the rule, the value, the limit and
where; rules in t and r, overridden per call or kept on the sheet rule."""
import math

import cleancad as cc
import pytest

T, R = 2.0, 1.0


def part(holes=True):
    d = cc.Design("dfm", show=False)
    d.sheet_rule("Rule", thickness=T, bend_radius=R, k_factor=0.44)
    s = d.sketch("sk", "XY")
    s.rect((0, 0), (100, 50))
    if holes:
        s.circle((50, 25), d=3.4)        # fine
        s.circle((3, 25), d=3.4)         # 1.3 from the left edge
        s.circle((50, 5), d=1.5)         # smaller than the sheet is thick
        s.circle((54, 5), d=3)           # 1.75 from the small one, 3.5 from where the front bend starts
        s.slot((20, 40), (30, 40), width="1.5 mm")
    d.flange("Base", s)
    right = d.edges("Body1").parallel("Y").max("Z").max("X").first
    d.flange("F", edges=right, height=20, extent="symmetric", width=20)     # part of an edge: no relief
    front = d.edges("Body1").parallel("X").near((50, 0, T), 1).first
    d.flange("F2", edges=front, height=3)                                     # too short to bend
    assert not d.errors, d.errors
    return d


def by(found, rule):
    return [f for f in found if f["rule"] == rule]


def test_every_rule_finds_its_problem():
    d = part()
    found = d.sheet_check()
    assert isinstance(found, cc.SheetFindings)
    edge = by(found, "hole_edge")
    assert len(edge) == 1 and edge[0]["value"] == pytest.approx(3 - 1.7, abs=1e-3) and edge[0]["limit"] == pytest.approx(2 * T)
    assert edge[0]["at"][0] == pytest.approx(0.65, abs=0.01)
    assert edge[0]["faces"] and edge[0]["edges"]                    # the hole's wall and the edge it's near
    small = by(found, "hole_diameter")
    assert len(small) == 1 and small[0]["value"] == pytest.approx(1.5) and small[0]["limit"] == pytest.approx(T)
    pair = by(found, "hole_hole")
    assert len(pair) == 1 and pair[0]["value"] == pytest.approx(4 - 0.75 - 1.5, abs=1e-3)
    slot = by(found, "slot_width")
    assert len(slot) == 1 and slot[0]["value"] == pytest.approx(1.5, abs=1e-3)
    near_bend = sorted(f["value"] for f in by(found, "hole_bend"))
    # From the hole's edge to the front bend's tangent line (the plate's old edge, y = 0): 5 - 1.5 and 5 - 0.75.
    assert near_bend == pytest.approx([3.5, 4.25], abs=1e-3)
    assert by(found, "hole_bend")[0]["limit"] == pytest.approx(2 * T + R)
    short = by(found, "flange_length")
    assert len(short) == 1
    assert short[0]["value"] == pytest.approx(3 + R + T, abs=1e-3)         # straight + (R + T) tan 45
    relief = by(found, "relief_width")
    assert len(relief) == 2 and all(r["severity"] == "error" and r["value"] == 0 for r in relief)
    assert sorted(round(r["at"][1]) for r in relief) == [15, 35]           # the partial wall's ends
    assert found[0]["severity"] == "error"                                  # worst first
    for f in found:
        assert f["body"] == "Body1" and f["message"] and f["expression"] and len(f["at"]) == 3 and len(f["flat_at"]) == 2
        assert all(it["body"] for it in f["items"])


def test_a_clean_part_has_no_findings():
    d = cc.Design("clean", show=False)
    d.sheet_rule("Rule", thickness=T, bend_radius=R)
    s = d.sketch("sk", "XY")
    s.rect((0, 0), (100, 50))
    s.circle((50, 25), d=5)
    d.flange("Base", s)
    d.flange("F", edges=d.edges("Body1").parallel("Y").max("Z").max("X").first, height=20)
    assert d.sheet_check() == []
    assert "no sheet metal findings" in repr(d.sheet_check())


def test_rules_can_be_changed_or_turned_off():
    d = part()
    found = d.sheet_check(rules={"hole_edge": "0.5*t", "relief_width": None, "relief_depth": None, "hole_bend": 3})
    assert not by(found, "hole_edge") and not by(found, "relief_width")
    assert all(f["limit"] == pytest.approx(3) for f in by(found, "hole_bend"))
    with pytest.raises(ValueError):
        d.sheet_check(rules={"hole_edje": "t"})
    with pytest.raises(ValueError):
        d.sheet_check(rules={"hole_edge": "t * r"})                         # not linear in t and r
    with pytest.raises(ValueError):
        d.sheet_check(rules={"hole_edge": "__import__('os')"})


def test_rules_kept_on_the_sheet_rule_travel_with_the_design(tmp_path):
    d = part()
    d.edit("Rule", checks={"hole_edge": "t", "flange_length": None})
    assert d.sheet_check_rules()["hole_edge"] == "t"
    found = d.sheet_check()
    assert not by(found, "flange_length")
    assert all(f["limit"] == pytest.approx(T) for f in by(found, "hole_edge"))
    p = tmp_path / "dfm.ccd"
    d.save(str(p))
    e = cc.open(str(p))
    assert e.sheet_check_rules()["flange_length"] is None
    assert len(e.sheet_check()) == len(found)
    f = cc.Design("new", show=False)
    f.sheet_rule("Rule", thickness=1, checks={"hole_hole": "3*t"})
    assert f.sheet_check_rules()["hole_hole"] == "3*t"


def test_the_flat_pattern_and_an_unfolded_part_check_the_same():
    d = part()
    folded = sorted((f["rule"], round(f["value"], 3)) for f in d.sheet_check("Body1"))
    d.flat_pattern("Flat")
    assert d.sheet_check() and all(f["body"] == "Body1" for f in d.sheet_check())   # patterns left out unless asked
    flat = sorted((f["rule"], round(f["value"], 3)) for f in d.sheet_check("Body2"))
    assert flat == folded
    d.unfold("U", bodies=["Body1"])
    assert sorted((f["rule"], round(f["value"], 3)) for f in d.sheet_check("Body1")) == folded


def notched(width, depth):
    """A plate whose right edge is a tongue y 15..35, notched either side (width along the edge, depth into the plate)."""
    d = cc.Design("relief", show=False)
    d.sheet_rule("Rule", thickness=T, bend_radius=R)
    s = d.sketch("sk", "XY")
    s.polyline((0, 0), (100, 0), (100, 15 - width), (100 - depth, 15 - width), (100 - depth, 15), (100, 15), (100, 35),
               (100 - depth, 35), (100 - depth, 35 + width), (100, 35 + width), (100, 50), (0, 50), closed=True)
    d.flange("Base", s)
    tongue = d.edges("Body1").parallel("Y").max("Z").near((100, 25, T), 1).first
    d.flange("F", edges=tongue, height=15)
    assert not d.errors, d.errors
    return d


RELIEF_ONLY = {k: None for k in cc.SHEET_CHECK_RULES if not k.startswith("relief")}


def test_relief_present_and_big_enough():
    assert notched(2, 3).sheet_check(rules=RELIEF_ONLY) == []
    found = notched(1, 1.5).sheet_check(rules=RELIEF_ONLY)
    assert sorted((f["rule"], round(f["value"], 2)) for f in found) == [("relief_depth", 1.5)] * 2 + [("relief_width", 1.0)] * 2
    assert all(f["severity"] == "warning" and f["limit"] == pytest.approx(T) for f in found)


def test_an_ear_with_a_hole():
    d = cc.Design("ear", show=False)
    d.sheet_rule("Rule", thickness=T, bend_radius=R)
    s = d.sketch("sk", "XY")
    lines = s.polyline((20, 44), (20, 40), (0, 40), (0, 0), (60, 0), (60, 40), (28, 40), (28, 44))
    s.arc3(lines[-1].p1, (24, 48), lines[0].p0)          # a lug with a round end
    s.circle((24, 44), d=3.4)
    d.flange("Base", s)
    ear = by(d.sheet_check(), "ear_web")
    assert len(ear) == 1 and ear[0]["value"] < 2 * T
    assert ear[0]["at"][:2] == pytest.approx([24, 44], abs=1e-3)
    assert ear[0]["value"] == pytest.approx(4 - 1.7, abs=1e-3)


def test_a_body_that_wont_lay_flat_says_so():
    d = cc.Design("ball", show=False)
    d.sphere("S", diameter=10)
    with pytest.raises(Exception):
        d.sheet_check("Body1")
    assert d.sheet_check() == []                     # no sheet bodies: nothing checked


def test_the_window_and_python_have_the_same_rules():
    # Inspect > Sheet Metal Check reads its defaults from the core (cc::doc::sheetCheckRules); d.sheet_check from Python's.
    import json
    native = json.loads(cc._native.sheet_check_rules())
    assert {k: v[0] for k, v in native.items()} == {k: v[0] for k, v in cc.SHEET_CHECK_RULES.items()}

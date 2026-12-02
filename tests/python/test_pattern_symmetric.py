"""A symmetric circular pattern's count is the total, as Fusion's Quantity: the original in the middle, spread over the
angle. Features made before (no "count_total" in their data) keep the count each side."""
import math

import pytest

import cleancad as cc


def pin():
    d = cc.Design("pins", show=False)
    s = d.sketch("pin_sk", "XY")
    s.circle((20, 0), r="1 mm")
    d.extrude("pin", s, "5 mm")
    return d


def angles(d):
    out = []
    for b in d.bodies:
        lo, hi = b["bbox"]
        out.append(round(math.degrees(math.atan2((lo[1] + hi[1]) / 2, (lo[0] + hi[0]) / 2)), 6))
    return sorted(out)


def test_odd_count_is_the_total_centred_on_the_original():
    d = pin()
    d.circular_pattern("P", "Z", 5, angle="90 deg", bodies=[d.bodies[0]["id"]], symmetric=True)
    assert d.errors == {}
    assert angles(d) == pytest.approx([-45, -22.5, 0, 22.5, 45])


def test_even_count_has_its_extra_one_the_positive_way():
    d = pin()
    d.circular_pattern("P", "Z", 4, angle="90 deg", bodies=[d.bodies[0]["id"]], symmetric=True)
    assert angles(d) == pytest.approx([-30, 0, 30, 60])
    d.edit("P", flip=True)
    assert angles(d) == pytest.approx([-60, -30, 0, 30])


def test_not_symmetric_and_full_are_as_they_were():
    d = pin()
    d.circular_pattern("P", "Z", 4, angle="90 deg", bodies=[d.bodies[0]["id"]])
    assert angles(d) == pytest.approx([0, 30, 60, 90])
    d.edit("P", symmetric=True, angle=None)
    assert angles(d) == pytest.approx([-90, 0, 90, 180])


def test_older_features_keep_the_count_each_side():
    d = pin()
    data = {"kind": "circular", "axis": "Z", "count": "3", "symmetric": True, "angle": "90 deg", "op": "new",
            "type": "bodies", "bodies": [d.bodies[0]["id"]]}
    d._add_feature("pattern", "Old", data)
    assert d.errors == {}
    # 3 each side over the 90 degrees across: 5 in all.
    assert angles(d) == pytest.approx([-45, -22.5, 0, 22.5, 45])
    d.edit("Old", count=2)
    assert angles(d) == pytest.approx([-45, 0, 45])
    assert "count_total" not in d._feature("Old")["data"]

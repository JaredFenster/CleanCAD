"""Clash and clearance checks (cc/doc/Interference.h, cc/kernel/Proximity.h): boxes, then triangles proving pairs apart or one
inside the other, then exact booleans; one part's own bodies skipped; allowed overlaps kept with the design; answers kept per
pair; meshes never to a boolean; clearance between solids, meshes, curves and polylines."""
import json
import math
import os
import subprocess
import sys

import cleancad as cc
import numpy as np
import pytest


def box(d, name, x0, y0, x1, y1, h, z0=0):
    s = d.sketch(name + "_s", "XY" if z0 == 0 else d.plane(name + "_p", base="XY", offset=z0))
    s.rect((x0, y0), (x1, y1))
    d.extrude(name, s, h, op="new")
    return d.bodies[-1]["id"]


@pytest.fixture
def blocks():
    d = cc.Design("clash", show=False)
    a = box(d, "a", 0, 0, 20, 20, 10)          # Body1
    b = box(d, "b", 15, 0, 35, 20, 10)         # overlaps a by 5 x 20 x 10
    c = box(d, "c", 35, 0, 55, 20, 10)         # touches b
    e = box(d, "e", 100, 0, 120, 20, 10)       # far off
    f = box(d, "f", 104, 4, 108, 8, 2, z0=2)   # wholly inside e
    return d, (a, b, c, e, f)


def test_hits_methods_and_stats(blocks):
    d, (a, b, c, e, f) = blocks
    hits = d.interference()
    assert isinstance(hits, cc.ClashList)
    pairs = {frozenset((h["a"], h["b"])): h for h in hits}
    assert set(pairs) == {frozenset((a, b)), frozenset((e, f))}, hits
    assert pairs[frozenset((a, b))]["volume"] == pytest.approx(1000)
    assert pairs[frozenset((a, b))]["method"] == "exact"
    inner = pairs[frozenset((e, f))]
    assert inner["method"] == "contained" and inner["volume"] == pytest.approx(4 * 4 * 2)
    s = hits.stats
    # Boxes: a-b, b-c (touching) and e-f meet; c-a, e-* with the rest don't.
    assert s["pairs"] == 3 and s["contained"] == 1 and s["failed"] == 0, s
    assert hits[0]["volume"] >= hits[-1]["volume"]


def test_answers_are_kept_and_changed_only(blocks):
    d, (a, b, c, e, f) = blocks
    first = d.interference()
    again = d.interference()
    assert again == first or [dict(h, cached=False) for h in again] == [dict(h, cached=False) for h in first]
    assert again.stats["cached"] == again.stats["pairs"] and all(h["cached"] for h in again)
    # Moving b off a: only its pairs are looked at again.
    d.move_body("Mv", [b], x=50)
    changed = d.interference(changed_only=True)
    assert changed == [] and changed.stats["unchanged"] == 1, changed.stats   # (e / f: as before, not looked at)
    hits = d.interference()
    assert {frozenset((h["a"], h["b"])) for h in hits} == {frozenset((e, f))}, hits


def test_exact_false_by_triangles(blocks):
    d, (a, b, c, e, f) = blocks
    hits = d.interference(exact=False)
    pairs = {frozenset((h["a"], h["b"])): h for h in hits}
    assert set(pairs) == {frozenset((a, b)), frozenset((e, f))}, hits
    assert pairs[frozenset((a, b))]["method"] == "mesh"
    assert pairs[frozenset((a, b))]["volume"] == pytest.approx(1000, rel=0.02)


def test_allowed_overlaps_are_kept_with_the_design(blocks, tmp_path):
    d, (a, b, c, e, f) = blocks
    rows = d.allow_overlap("Body1", "Body2", reason="press fit")
    assert len(rows) == 1 and rows[0]["reason"] == "press fit" and rows[0]["a"]["kind"] == "body"
    hits = d.interference()
    assert {frozenset((h["a"], h["b"])) for h in hits} == {frozenset((e, f))}
    assert hits.stats["allowed"] == 1
    shown = d.interference(allowed=True)
    assert len(shown) == 1 and len(shown.allowed) == 1 and shown.allowed[0]["allowed"] == "press fit"
    d.allow_overlap(e, f)
    assert d.interference() == []
    # Saved with it, and one undo step each.
    p = str(tmp_path / "x.ccd")
    d.save(p)
    d2 = cc.open(p)
    assert len(d2.allowed_overlaps) == 2 and d2.interference() == []
    d.undo()
    assert len(d.allowed_overlaps) == 1
    d.remove_allowed_overlap(0)
    assert d.allowed_overlaps == [] and len(d.interference()) == 2
    with pytest.raises(KeyError):
        d.allow_overlap("nope", "Body1")


def test_one_parts_own_bodies_are_skipped(tmp_path):
    # Two overlapping bodies imported as one file: a bought part's own business.
    src = cc.Design("vendor", show=False)
    box(src, "case", 0, 0, 20, 20, 10)
    box(src, "screw", 5, 5, 8, 8, 14)
    step = str(tmp_path / "vendor.step")
    src.export(step)
    d = cc.Design("asm", show=False)
    d.import_file(step)
    other = box(d, "plate", 0, 0, 30, 30, 2, z0=9)   # crosses both of them
    hits = d.interference()
    names = {frozenset((h["a"], h["b"])) for h in hits}
    assert len(hits) == 2 and all(other in n for n in names), hits
    assert hits.stats["same_part"] == 1
    both = d.interference(within_parts=True)
    assert len(both) == 3

    # In an assembly: an inserted part's bodies in one occurrence.
    part = str(tmp_path / "vendor.ccd")
    src.save(part)
    asm = cc.Design("a2", kind="assembly", show=False)
    q1 = asm.insert_design(part, transform=(0, 0, 0))
    q2 = asm.insert_design(part, transform=(10, 0, 0))
    hits = asm.interference()
    # Each copy's screw in its own case: skipped; the two copies overlap each other (case/case, case/screw, ...).
    assert hits and all(h["a"].split("@")[1] != h["b"].split("@")[1] for h in hits), hits
    assert hits.stats["same_part"] == 2
    asm.allow_overlap(q1, q2, reason="two copies on purpose")
    assert asm.interference() == []


def test_mesh_bodies_never_go_to_a_boolean(blocks, tmp_path):
    # Finding 19: a mesh body crashed the kernel. Now by its triangles.
    d, (a, b, c, e, f) = blocks
    src = cc.Design("m", show=False)
    box(src, "m", 10, 5, 30, 15, 6, z0=2)   # in a and b
    stl = str(tmp_path / "m.stl")
    src.export(stl)
    m = d.import_file(stl)["bodies"][0]
    hits = d.interference()
    got = {frozenset((h["a"], h["b"])): h for h in hits}
    assert frozenset((a, m)) in got and frozenset((b, m)) in got, hits
    ha, hb = got[frozenset((a, m))], got[frozenset((b, m))]
    assert ha["method"] == "mesh" and ha["volume"] == pytest.approx(10 * 10 * 6, rel=0.03), ha
    assert hb["volume"] == pytest.approx(15 * 10 * 6, rel=0.03), hb
    assert hits.failed == []
    # Clearance against a mesh body: from its triangles.
    far = box(d, "far", 0, 40, 20, 50, 10)
    near = d.clearance([m, far], closest=1, of="all")
    assert near[0]["distance"] == pytest.approx(25, abs=1e-6) and near[0]["method"] == "mesh"


def test_a_fault_names_the_pair(tmp_path):
    code = r"""
import os, json, sys
import cleancad as cc
d = cc.Design("f", show=False)
for name, x0 in (("a", 0), ("b", 15), ("c", 100)):
    s = d.sketch(name + "_s", "XY"); s.rect((x0, 0), (x0 + 20, 20)); d.extrude(name, s, 10, op="new")
os.environ["CLEANCAD_TEST_KERNEL_FAULT"] = "interference:" + d.body("Body2")["id"]   # (read at the first check)
h = d.interference()
print(json.dumps({"hits": list(h), "failed": h.failed}))
"""
    env = dict(os.environ)
    out = subprocess.run([sys.executable, "-c", code], env=env, capture_output=True, text=True, timeout=300)
    assert out.returncode == 0, out.stderr
    r = json.loads(out.stdout.strip().splitlines()[-1])
    assert r["hits"] == [] and len(r["failed"]) == 1, r
    f = r["failed"][0]
    assert {f["a"], f["b"]} == {"f2.b0", "f4.b0"} and "crashed" in f["error"], f


def test_clearance_between_solids(blocks):
    d, (a, b, c, e, f) = blocks
    near = d.clearance(closest=3)
    assert len(near) == 3
    # a-b overlap (negative or 0), b-c touch (0), then the inner box in e (inside).
    by = {frozenset((r["a"], r["b"])): r for r in near}
    assert by[frozenset((b, c))]["distance"] == pytest.approx(0, abs=1e-6) and by[frozenset((b, c))]["contact"] == "touching"
    assert by[frozenset((a, b))]["contact"] == "overlapping" and by[frozenset((a, b))]["distance"] <= 0
    gap = d.clearance([c, e], closest=1)
    r = gap[0]
    assert r["distance"] == pytest.approx(45) and r["method"] == "exact" and r["contact"] is None
    assert r["a_point"][0] == pytest.approx(55 if r["a"] == c else 100)
    within = d.clearance(min_gap=1)
    assert {frozenset((x["a"], x["b"])) for x in within} == {frozenset((a, b)), frozenset((b, c)), frozenset((e, f))}
    again = d.clearance([c, e], closest=1)
    assert again[0]["cached"] and again[0]["distance"] == pytest.approx(45)


def test_clearance_of_polylines_and_curves(blocks):
    d, (a, b, c, e, f) = blocks
    # A tendon (a tube r 0.5) through the plate a, and one running 3 mm over it.
    through = np.array([[10, 10, -5], [10, 10, 20]], float)
    over = np.array([[-5, 10, 13.5], [60, 10, 13.5]], float)
    rows = d.clearance(polylines={"T1": {"points": through, "radius": 0.5}, "T2": {"points": over, "radius": 0.5}}, min_gap=5)
    by = {}
    for r in rows:
        other = r["b"] if r["a"] in ("T1", "T2") else r["a"]
        tendon = r["a"] if r["a"] in ("T1", "T2") else r["b"]
        by[(tendon, other)] = r
    assert by[("T1", a)]["contact"] == "overlapping" and by[("T1", a)]["distance"] < 0
    assert by[("T2", a)]["distance"] == pytest.approx(3) and by[("T2", a)]["method"] == "exact"
    assert by[("T2", b)]["distance"] == pytest.approx(3)
    # Only the tendons' pairs (no body against body).
    assert all("T1" in (r["a"], r["b"]) or "T2" in (r["a"], r["b"]) for r in rows)
    # A sketch curve 2 mm over the far block.
    s = d.sketch("route", d.plane("route_p", base="XY", offset=12))
    ln = s.line((100, -10), (120, -10))
    r = d.clearance(curves={"wire": s.ref(ln)}, closest=1)[0]
    assert r["a"] == "wire" or r["b"] == "wire"
    assert r["distance"] == pytest.approx(math.hypot(2, 10)) and r["method"] == "exact"

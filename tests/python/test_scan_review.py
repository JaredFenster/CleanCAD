'CleanCAD regression coverage.'
import math
import os
import struct

import numpy as np
import pytest

import cleancad as cc

scan = cc.scan


def write_stl(path, v, f):
    v = np.asarray(v, float)
    f = np.asarray(f, np.int64)
    rec = np.zeros(len(f), dtype=[("n", "<f4", 3), ("v", "<f4", (3, 3)), ("a", "<u2")])
    rec["v"] = v[f].astype(np.float32)
    with open(path, "wb") as out:
        out.write(b"\0" * 80)
        out.write(struct.pack("<I", len(f)))
        out.write(rec.tobytes())


def block(d, r=None):
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), "40 mm", "30 mm")
    d.extrude("blk", s, "20 mm")
    if r:
        d.fillet("round", d.edges().parallel("X").max("Z"), "%g mm" % r)
    assert not d.errors, d.errors


def scan_of(tmp_path, build, name, edge=0.8, sigma=0.0, keep=None):
    """A body made here, meshed evenly, maybe jiggled or cut open, as an STL: its path."""
    src = cc.Design("truth " + name, show=False)
    build(src)
    src.tessellate("T", deflection=0.01)
    src.mesh_remesh("R", edge_length=edge)
    v, f = scan.arrays(src, src.bodies[0]["id"])
    if sigma:
        v = v + np.random.default_rng(1).normal(0, sigma, v.shape)
    if keep is not None:
        f = f[keep(v, f)]
    p = os.path.join(str(tmp_path), name + ".stl")
    write_stl(p, v, f)
    return p


def with_scan(path, build=None):
    d = cc.Design("reverse", show=False)
    made = d.import_file(path)
    d.rename_body(made["bodies"][0], "Scan")
    if build:
        build(d)
    return d


def model(d):
    return [b["name"] for b in d.bodies if b.get("kind") != "mesh"][0]


@pytest.fixture(scope="module")
def scans(tmp_path_factory):
    t = tmp_path_factory.mktemp("scans")
    return {"r3": scan_of(t, lambda d: block(d, 3), "r3"), "plain": scan_of(t, block, "plain"),
            "open": scan_of(t, block, "open", keep=lambda v, f: ~np.all(v[f][:, :, 2] < 1e-6, axis=1))}


def test_describe_and_made_by():
    d = cc.Design("t", show=False)
    block(d, 3)
    b = model(d)
    desc = scan.body_describe(d, b)
    kinds = sorted(f["kind"] for f in desc["faces"])
    assert kinds.count("cylinder") == 2 and kinds.count("plane") == 6
    rounds = [f for f in desc["faces"] if f["kind"] == "cylinder"]
    assert all(f["made_by"] == "round" and abs(f["radius"] - 3) < 1e-6 and f["side"] == "boss" for f in rounds)
    assert {f["made_by"] for f in desc["faces"] if f["kind"] == "plane"} == {"blk"}
    sharp = [e for e in desc["edges"] if e.get("angle_deg") and e["angle_deg"] > 45]
    assert sharp and all(e["convex"] for e in sharp)
    top = scan.body_describe(d, b, where={"kind": "plane", "between": [(0, 0, 1)]})
    assert top["matched"]["faces"][0] == 1
    mb = scan.made_by_map(d, b)
    assert mb["faces"].count("round") == 2
    before = scan.body_describe(d, b, before="round")
    assert before["matched"]["faces"][1] == 6


def test_compare_finds_the_missing_round(scans):
    d = with_scan(scans["r3"], block)
    c = scan.body_compare(d, "Scan", tolerance=0.1)
    assert 50 < c["within"] < 99.5
    p = c["patches"][0]
    assert p["side"] == "inside" and p["made_by"] == "blk" and p["kind"] == "feature"
    assert p["extreme"] < -0.8                       # the corner sits ~1.24 mm proud
    s = scan.body_compare(d, "Scan", tolerance=0.1, detail="score")
    assert set(s) >= {"withinT", "rms", "p95", "patches", "far", "volume"}
    good = with_scan(scans["r3"], lambda x: block(x, 3))
    g = scan.body_compare(good, "Scan", tolerance=0.1, feature="round", picture=True)
    assert g["within"] > 99 and os.path.exists(g["picture"]["path"])
    assert len(g["feature_faces"]) == 2


def test_volume_compare(scans):
    expect = 2 * (9 - math.pi * 9 / 4) * 40          # two R3 corners, 40 mm long
    d = with_scan(scans["r3"], block)
    v = scan.volume_compare(d, "Scan", tolerance=0.1)
    assert v["scan_closed"] and v["missing"] < 5
    assert 0.6 * expect < v["excess"] < 1.25 * expect
    r = v["regions"][0]
    assert r["kind"] == "excess" and r["made_by"] == "blk" and r["maxDepth"] > 0.8
    m = with_scan(scans["plain"], lambda x: block(x, 3))
    v2 = scan.volume_compare(m, "Scan", tolerance=0.1)
    assert 0.6 * expect < v2["missing"] < 1.25 * expect and v2["excess"] < 5
    o = with_scan(scans["open"], block)
    v3 = scan.volume_compare(o, "Scan", tolerance=0.1)
    assert not v3["scan_closed"] and v3["excess"] < 50 and "note" in v3


def test_body_review_places_pictures_trend(scans, tmp_path):
    d = with_scan(scans["r3"], block)
    r = scan.body_review(d, "Scan", tolerance=0.1, path=str(tmp_path / "rev.png"))
    p = r["places"][0]
    assert p["kind"] == "too much" and p["made_by"] == "blk" and p["n"] == 1
    assert p["at"][2] > 15 and abs(p["at"][1]) > 10       # at one of the top long edges
    assert r["next"]["place"] == 1 and r["within"] < 1
    assert r["picture"]["paths"] and all(os.path.getsize(x) > 1000 for x in r["picture"]["paths"])
    assert r["trend"]["vsLast"] is None
    assert any(a["text"].startswith("review 1") for a in cc.view.annotations(d))
    d.fillet("round", d.edges().parallel("X").max("Z"), "3 mm")
    r2 = scan.body_review(d, "Scan", tolerance=0.1, picture=False)
    assert r2["trend"]["vsLast"]["trend"] == "better" and r2["score"]["withinT"] > r["score"]["withinT"]


def test_fillet_read_and_try(scans):
    d = with_scan(scans["r3"], block)
    b = model(d)
    fr = scan.fillet_read(d, "Scan", d.edges(b).max("Z"))
    rounds = [e for e in fr["edges"] if e.get("round")]
    assert len(rounds) == 2, fr
    for e in rounds:
        assert abs(e["radius"] - 3) < 0.15 and e["nominal"] == 3.0
    assert len(fr["sharp"]["edges"]) == 2
    d.fillet("round", d.edges().parallel("X").max("Z"), "1 mm")
    t = scan.fillet_try(d, "round", [1, 2.5, 40])
    assert [x["builds"] for x in t["tries"]] == [True, True, False]
    assert t["largest"] == 2.5
    assert d.body(b)["volume"] == pytest.approx(40 * 30 * 20 - 2 * (1 - math.pi / 4) * 40, rel=1e-4)   # nothing kept


def test_body_check_steps_and_round_trip():
    d = cc.Design("check", show=False)
    s = d.sketch("a", "XY")
    s.rect_center((0, 0), "40 mm", "30 mm")
    d.extrude("base", s, "10 mm")
    s2 = d.sketch("b", "XY")
    s2.rect_center((30, 0), "20 mm", "10 mm")
    d.extrude("lug", s2, "10.05 mm", op="join")
    b = model(d)
    c = scan.body_check(d, b, round_trip=True)
    assert c["closed"] and c["solids"] == 1
    assert c["readBack"]["ok"], c["readBack"]
    st = c["stepsBetweenFeatures"]
    assert st and abs(st[0]["offset"] - 0.05) < 1e-3 and set(st[0]["made_by"]) == {"base", "lug"}
    f = scan.body_check(d, round_trip="find")
    assert f["find"]["first_bad"] is None


def test_body_clearance_and_mesh_clearance(scans):
    d = cc.Design("clear", show=False)
    d.box("A", 10, 10, 10)
    s = d.sketch("s", "XY")
    s.rect((15, 0), (25, 10))
    d.extrude("B", s, 10)
    a, b = d.bodies
    c = scan.body_clearance(d, a["name"])
    assert c["against"][0]["gap"] == pytest.approx(b["bbox"][0][0] - a["bbox"][1][0], abs=1e-3)
    s2 = d.sketch("s2", "XY")
    s2.rect((a["bbox"][1][0] - 2, 0), (a["bbox"][1][0] + 3, 4))
    d.extrude("C", s2, 4)
    over = scan.body_clearance(d, a["name"])["against"][0]
    assert over["gap"] == 0 and over["overlap"] == pytest.approx(2 * 4 * 4, rel=0.05)
    m = with_scan(scans["plain"], block)
    k = scan.clearance(m, "Scan", model(m))
    assert abs(k["min_mm"]) < 0.05


def test_notes():
    d = cc.Design("notes", show=False)
    block(d)
    n = scan.note_add(d, "is this edge round?", at=(0, 15, 20))
    assert n["id"] == 1 and scan.note_list(d)[0]["text"] == "is this edge round?"
    assert any(a["text"].startswith("note 1") for a in cc.view.annotations(d))
    scan.note_resolve(d, 1, reply="yes, R3")
    assert scan.note_list(d) == [] and scan.note_list(d, all=True)[0]["reply"] == "yes, R3"


def test_compare_in_deviation_both_maps_and_hotspots(scans, tmp_path):
    d = with_scan(scans["open"], block)
    c = scan.compare_in_deviation(d, "Scan", tolerance=0.1)
    o = c["onReference"]
    assert 70 < o["backedPct"] < 95 and o["noScanPct"] > 5     # the bottom has no scan behind it
    assert o["noScan"][0]["box"]["max"][2] < 0.5
    h = scan.deviation_hotspots(d, on="reference")
    assert h["noScanPct"] == o["noScanPct"]
    e = scan.deviation_export(d, str(tmp_path / "dev.npy"))
    assert e["readings"] > 1000 and np.load(e["path"]).shape[1] == 4
    r3 = with_scan(scans["r3"], block)
    scan.compare_in_deviation(r3, "Scan", tolerance=0.1)
    hs = scan.deviation_hotspots(r3)
    assert hs["found"] >= 2 and hs["patches"][0]["side"] == "inside"


def test_deviation_align(scans):
    d = with_scan(scans["r3"])
    d.move_body("off", ["Scan"], x=3, y=-2, rz=10)
    ref = cc.Design("ref", show=False)
    block(ref, 3)
    path = scans["r3"].replace(".stl", "_ref.step")
    ref.export(path)
    a = scan.deviation_align(d, path, "Scan", tolerance=0.05)
    assert a["alignment"]["rms"] < 0.05
    assert a["stats"]["withinTolerancePct"] > 95


def test_deviation_element_and_thickness(scans):
    d = with_scan(scans["plain"])
    el = {"kind": "plane", "origin": (0, 0, 20), "normal": (0, 0, 1)}
    r = scan.deviation_element(d, el, "Scan", tolerance=0.1, facing_deg=20)
    assert r["stats"]["measured"] > 100 and r["stats"]["withinTolerancePct"] > 99
    t = scan.thickness_measure(d, "Scan", max_thickness=50)
    assert t["measured"] > 0.9 * t["of"]
    assert abs(t["min"] - 20) < 0.5 or abs(t["p2"] - 20) < 1 or t["p50"] > 19      # through the block: 20, 30 or 40 mm


def test_report(scans, tmp_path):
    d = with_scan(scans["r3"], block)
    scan.note_add(d, "check the long edges", at=(0, 15, 20))
    r = scan.report(d, "Scan", path=str(tmp_path / "report.html"), tolerance=0.1)
    html = open(r["path"], encoding="utf-8").read()
    assert "Validation" in html and "data:image/png;base64" in html and "check the long edges" in html
    assert "| blk |" in r["markdown"] or "blk" in r["markdown"]


# ---- mesh cleanup

def plate(d):
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), "30 mm", "20 mm")
    d.extrude("E", s, 6)


def test_inspect_islands_remove(tmp_path):
    p = scan_of(tmp_path, plate, "plate", edge=1.0)
    v, f = None, None
    d = with_scan(p)
    v, f = scan.arrays(d, "Scan")
    # A speck beside it: a tiny tetrahedron.
    sv = np.array([[40, 0, 0], [40.3, 0, 0], [40, 0.3, 0], [40, 0, 0.3]], float)
    sf = np.array([[0, 2, 1], [0, 1, 3], [0, 3, 2], [1, 2, 3]]) + len(v)
    write_stl(str(tmp_path / "speck.stl"), np.r_[v, sv], np.r_[f, sf])
    d = with_scan(str(tmp_path / "speck.stl"))
    i = scan.mesh_inspect(d, "Scan")
    assert i["pieces"] == 2 and i["islands"] == 1 and i["closed"]
    r = scan.mesh_remove_islands(d, "Scan")
    assert r["edit"]["islands"] == 1 and r["mesh"]["triangles"] == len(f)
    assert scan.mesh_inspect(d, "Scan")["working_on"] == "edited copy"
    assert d.body("Scan")["id"]                      # the scan itself stays as it was
    assert scan.mesh_parts(d, "Scan")["edited"]["edits"]


def test_delete_fill_holes_undo_use(tmp_path):
    d = with_scan(scan_of(tmp_path, plate, "plate2", edge=1.0))
    m = scan.mesh_mark(d, "Scan", {"sphere": {"center": (0, 0, 6), "radius": 3}})
    assert m["marked"] > 5
    r = scan.mesh_delete_marked(d, "Scan")
    assert r["edit"]["triangles_removed"] > 0 and not r["mesh"]["closed"]
    i = scan.mesh_inspect(d, "Scan")
    assert i["rims"] == 1 and i["rim_list"][0]["size"] > 5
    f = scan.mesh_fill_holes(d, "Scan", size=10)
    assert f["closed"] and f["edit"]["holes"][0]["size"] < 7
    assert f["deviation"]["max"] < 0.2                # the patch lies where the top was
    scan.mesh_undo(d, "Scan")
    assert not scan.mesh_inspect(d, "Scan")["closed"]
    scan.mesh_fill_holes(d, "Scan", patch="all")
    u = scan.mesh_use_edited(d, "Scan")
    assert u["used"] and u["mesh"]["closed"]
    assert [b["name"] for b in d.bodies if b.get("kind") == "mesh"] == ["Scan"]
    assert scan.mesh_inspect(d, "Scan")["working_on"] == "scan"


def test_flip_orient_cut(tmp_path):
    d = with_scan(scan_of(tmp_path, plate, "plate3", edge=1.0))
    r = scan.mesh_flip_normals(d, "Scan")
    assert r["mesh"]["volume_mm3"] < 0
    o = scan.mesh_flip_normals(d, "Scan", orient=True)
    assert o["mesh"]["volume_mm3"] > 0
    pv = scan.mesh_cut_preview(d, "Scan", "XY", offset=3)
    assert pv["triangles_plus"] > 0 and pv["triangles_minus"] > 0
    c = scan.mesh_cut(d, "Scan", "XY", offset=3)
    assert c["mesh"]["closed"] and c["mesh"]["volume_mm3"] == pytest.approx(30 * 20 * 3, rel=0.01)
    scan.mesh_discard_edited(d, "Scan")
    assert scan.mesh_parts(d, "Scan").get("edited") is None


def test_smooth_noisy_and_offset(tmp_path):
    d = with_scan(scan_of(tmp_path, plate, "noisy", edge=0.7, sigma=0.03))
    before = scan.noise(d, "Scan")["median"]
    s = scan.mesh_smooth(d, "Scan", size=3, limit=0.2)
    assert s["edit"]["moved_rms"] > 0.005
    after = scan.noise(d, "Scan_edited")["median"]
    assert after < 0.7 * before
    o = scan.mesh_offset(d, "Scan", 0.5)
    b = o["mesh"]["bounds"]
    assert o["deviation"]["mean_signed"] == pytest.approx(0.5, abs=0.1)     # each face 0.5 out from the scan
    assert b[1][2] - b[0][2] == pytest.approx(7, abs=0.5)


def test_reduce_and_export(tmp_path):
    d = with_scan(scan_of(tmp_path, plate, "dense", edge=0.6))
    n0 = scan.mesh_inspect(d, "Scan")["triangles"]
    r = scan.mesh_reduce(d, "Scan", tolerance=0.02)
    assert r["mesh"]["triangles"] < n0 / 4 and r["mesh"]["closed"]
    e = scan.mesh_export(d, "Scan", path=str(tmp_path / "out.stl"))
    assert e["bytes"] > 84 and e["triangles"] == r["mesh"]["triangles"]


def test_boolean(tmp_path):
    d = with_scan(scan_of(tmp_path, plate, "bool", edge=1.5))
    s = d.sketch("c", "XY")
    s.circle((0, 0), d="6 mm")
    d.extrude("pin", s, 10)
    r = scan.mesh_boolean(d, "Scan", [model(d)], op="subtract")
    assert r["mesh"]["closed"]
    assert r["mesh"]["volume_mm3"] == pytest.approx(30 * 20 * 6 - math.pi * 9 * 6, rel=0.02)

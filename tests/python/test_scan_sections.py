'CleanCAD regression coverage.'
import math
import os
import struct

import numpy as np
import pytest

import cleancad as cc

scan = cc.scan
_CACHE = {}


def write_stl(path, v, f):
    with open(path, "wb") as out:
        out.write(b"\0" * 80)
        out.write(struct.pack("<I", len(f)))
        for t in f:
            out.write(struct.pack("<3f", 0, 0, 0))
            for k in t:
                out.write(struct.pack("<3f", *v[k]))
            out.write(struct.pack("<H", 0))


def noisy(tmp_path_factory, key, build, sigma=0.02, deflection=0.02, seed=1):
    """A design holding a scan of what build(d) makes: meshed finely, every point jiggled. Its mesh body is "Scan"."""
    if key not in _CACHE:
        src = cc.Design("truth", show=False)
        build(src)
        assert not src.errors, src.errors
        body = [b["id"] for b in src.bodies][0]
        src.tessellate("T", bodies=[body], deflection=deflection)
        v, f = scan.arrays(src, body)
        v = v + np.random.default_rng(seed).normal(0, sigma, v.shape)
        p = tmp_path_factory.mktemp("scans") / (key + "_scan.stl")
        write_stl(p, v, f)
        _CACHE[key] = str(p)
    d = cc.Design(key, show=False)
    made = d.import_file(_CACHE[key])
    d.rename_body(made["bodies"][0], "Scan")
    return d


def slot(d):
    """A slot 36 between centres and 24 wide, 6 thick (Z 0..6), a 10 hole in the middle."""
    s = d.sketch("sk", "XY")
    s.slot((-18, 0), (18, 0), width=24)
    s.circle((0, 0), d="10 mm")
    d.extrude("E", s, 6)


def rounded_rect(d):
    s = d.sketch("sk", "XY")
    s.rect_center((0, 0), "40 mm", "24 mm")
    d.extrude("E", s, 6)
    d.fillet("F", d.edges().parallel("Z"), "0.8 mm")


def block(d):
    s = d.sketch("sk", "XY")
    s.rect_center((0, 0), "40 mm", "30 mm")
    d.extrude("E", s, 20)


def test_plane_frames():
    d = cc.Design("frames", show=False)
    xz = scan.plane_describe(d, "XZ", point=(1, 2, 3))
    assert xz["basisU"] == [1, 0, 0] and xz["basisV"] == [0, 0, 1] and xz["normal"] == [0, -1, 0]
    assert xz["point"] == {"at": [1, 3], "above": -2}
    yz = scan.plane_describe(d, "YZ", offset=5)
    assert yz["origin"] == [5, 0, 0] and yz["basisU"] == [0, 1, 0]
    rad = scan.plane_describe(d, {"axis": "Z", "angleDeg": 90}, point=(0, 7, 2))
    assert rad["point"]["at"] == [7, 2] and abs(rad["point"]["above"]) < 1e-9
    up = scan.plane_describe(d, {"origin": (0, 0, 0), "normal": (1, 1, 0)}, up="z")
    assert up["basisV"] == [0, 0, 1]
    # A construction plane's frame is read off a sketch made on it.
    d.plane("P", base="XY", offset=7)
    p = scan.plane_describe(d, "P", point=(3, 4, 9))
    assert p["point"]["at"] == pytest.approx([3, 4], abs=1e-6) and p["point"]["above"] == pytest.approx(2, abs=1e-6)


def test_section_fit_reads_pieces_and_evidence(tmp_path_factory):
    d = noisy(tmp_path_factory, "slot", slot)
    cut = scan.section_cut(d, "Scan", "XY", offset=3, name="mid")
    assert cut["chains"] == 2 and cut["closed"] == 2
    f = scan.section_fit(d, "mid")
    outer, hole = f["chains"]
    assert sorted(p["kind"] for p in outer["pieces"]) == ["arc", "arc", "line", "line"]
    for p in outer["pieces"]:
        if p["kind"] == "arc":
            assert abs(p["radius"] - 12) < 0.05 and abs(abs(p["world"]["center"][0]) - 18) < 0.05
            assert p["nominal"]["radius"]["nominal"] == 12
        else:
            assert p["leanDeg"] < 0.2 and p["sigma"]["dirDeg"] > 0
    assert hole["pieces"][0]["kind"] == "circle" and abs(hole["pieces"][0]["radius"] - 5) < 0.03
    tang = [c for c in outer["candidates"] if c["kind"] == "tangent"]
    assert len(tang) == 4 and tang[0]["constraints"][0][0] == "tangent"
    f2 = scan.section_fit(d, "mid", chains=[0], within={"min": [-40, 5], "max": [40, 20]})
    assert f2["chains"][0]["run"]["by"] == "within"
    g = scan.section_get(d, "mid", space="both", limit=100)
    assert len(g["chains"]) == 2 and len(g["chains"][0]["world"][0]) == 3 and g["chains"][0]["world"][0][2] == pytest.approx(3)


def test_sketch_fit_accept_dimension_extrude(tmp_path_factory):
    d = noisy(tmp_path_factory, "slot", slot)
    scan.section_cut(d, "Scan", "XY", offset=3, name="mid")
    r = scan.sketch_fit(d, "prof", section="mid", fit={"accept": {"sigmas": 3, "kinds": ["tangent", "horizontal", "onDatum", "equal",
                                                                                          "symmetric"]}})
    sv = r["solve"]
    assert sv["ok"] and not sv["redundant"] and sv["fit"]["rms"] < 0.04
    acc = {a["kind"] for a in r["accept"]["accepted"]}
    assert r["tangent"]["held"] == 4 and "tangent" not in acc and "horizontal" in acc
    assert all(x["why"] in ("sigmas", "conflict", "implied", "moved") for x in r["accept"]["left"])
    s = d.sketch_of("prof")
    c = scan.sketch_candidates(d, s)
    held = {(k["type"], tuple(k["refs"])) for k in s._data()["constraints"]}
    assert not any((k[0], tuple(k[1:])) in held for x in c["candidates"] for k in x["constraints"] if isinstance(k, list))
    sl = scan_sections_slices(s)
    scan.auto_dimension(s, points=np.concatenate(list(sl.values())))
    assert s.status()["dof"] == 0
    d.extrude("body", s, 3, direction="symmetric")
    assert not d.errors
    assert scan.deviation(d, "Scan")["mesh_to_body"]["p90_mm"] < 0.1
    # The slice points are kept with the sketch (its data's "fit"), and with the file.
    p = tmp_path_factory.mktemp("saved") / "prof.ccd"
    d.save(str(p))
    d2 = cc.open(str(p))
    assert scan_sections_slices(d2.sketch_of("prof"))


def scan_sections_slices(s):
    from cleancad import scan_sections
    return scan_sections._slices(s)


def test_sketch_constrain_refits(tmp_path_factory):
    d = noisy(tmp_path_factory, "slot", slot)
    scan.section_cut(d, "Scan", "XY", offset=3, name="mid")
    scan.sketch_fit(d, "prof", section="mid", fit={"smooth": False, "chains": "largest"})
    c = scan.sketch_candidates(d, "prof")
    tang = [x["constraints"][0] for x in c["candidates"] if x["kind"] == "tangent"][:2]
    assert len(tang) == 2
    r = scan.sketch_constrain(d, "prof", add=tang)
    assert r["solve"]["ok"] and len(r["added"]) == 2 and r["solve"]["fit"]["rms"] < 0.05
    assert not r["moved"] or max(r["moved"].values()) < 0.15
    r2 = scan.sketch_constrain(d, "prof", remove=[tang[0]])
    assert len(r2["removed"]) == 1


def test_sketch_rounds_read_merged_corners(tmp_path_factory):
    d = noisy(tmp_path_factory, "rr", rounded_rect, deflection=0.01)
    scan.section_cut(d, "Scan", "XY", offset=3, name="mid")
    r = scan.sketch_fit(d, "rr", section="mid", fit={"detail": 0.0, "tolerance": 0.3,
                                                     "accept": {"sigmas": 3, "kinds": ["horizontal", "vertical"]}})
    ids = r["fitted"][0]["pieces"]
    s = d.sketch_of("rr")
    kinds = {c["id"]: c["type"] for c in s.curves}
    assert [kinds[i] for i in ids] == ["line"] * 4
    rr = scan.sketch_rounds(d, "rr", [{"a": ids[i], "b": ids[(i + 1) % 4]} for i in range(4)])
    assert rr["solve"]["ok"]
    for x in rr["rounds"]:
        assert abs(x["radius"] - 0.8) < 0.15 and x["held"] == "points" and x["points"] >= 3
    assert len(s.profiles()) == 1
    # A radius given is held by a dimension.
    d2 = noisy(tmp_path_factory, "rr", rounded_rect, deflection=0.01)
    scan.section_cut(d2, "Scan", "XY", offset=3, name="mid")
    r2 = scan.sketch_fit(d2, "rr", section="mid", fit={"detail": 0.0, "tolerance": 0.3})
    i2 = r2["fitted"][0]["pieces"]
    g = scan.sketch_rounds(d2, "rr", [{"a": i2[0], "b": i2[1], "radius": 1.0}])
    assert g["rounds"][0]["held"] == "given" and abs(g["rounds"][0]["radius"] - 1) < 1e-6


def boss(d):
    s = d.sketch("plate", "XY")
    s.rect_center((0, 0), "60 mm", "40 mm")
    d.extrude("P", s, 4)
    d.plane("top", base="XY", offset=4)
    c = d.sketch("c", "top")
    c.circle((10, 5), r="10 mm")
    d.extrude("B", c, 10, taper="-%f deg" % math.degrees(math.atan(0.2)), op="join")


def test_section_stack_taper_and_islands(tmp_path_factory):
    d = noisy(tmp_path_factory, "boss", boss)
    st = scan.section_stack(d, "XY", [6, 8, 10, 12], max_length=150, axis="Z")
    tracks = [t for t in st["tracks"] if len(t["offsets"]) == 4]
    assert len(tracks) == 1
    tr = tracks[0]
    assert abs(tr["taperDeg"] + math.degrees(math.atan(0.2))) < 0.5 and tr["tiltDeg"] < 0.3
    c = st["levels"][0]["chains"][0]["circle"]
    assert abs(c["center"][0] - 10) < 0.05 and abs(c["center"][1] - 5) < 0.05
    assert abs(st["levels"][0]["chains"][0]["fromAxis"]["mm"] - math.hypot(10, 5)) < 0.05


def test_section_outline_snaps(tmp_path_factory):
    d = noisy(tmp_path_factory, "slot", slot)
    scan.section_cut(d, "Scan", "XY", offset=3, name="mid")
    o = scan.section_outline(d, "mid", chain={"at": (5, 0, 3)})
    assert o["pickedBy"] == "on" and o["maxDeviation"] < 0.1
    o2 = scan.section_outline(d, "mid", snap_deg=2, tolerance=0.1)
    P = np.array(o2["shape"]["points"])
    top = P[np.abs(P[:, 1]) > 11.9]
    assert o2["snapped"] >= 2 and np.ptp(top[top[:, 1] > 0, 1]) < 1e-9


def rack(d):
    pts = [(0, 0)]
    for k in range(10):
        x0 = 2 + k * 4
        pts += [(x0, 10), (x0 + 3, 11.5), (x0 + 4, 10)]
    pts += [(44, 10), (44, 0)]
    clean = [pts[0]]
    for p in pts[1:]:
        if p != clean[-1]:
            clean.append(p)
    s = d.sketch("sk", "XY")
    s.polyline(*clean[1:], clean[0], closed=True)
    d.extrude("E", s, 4, direction="symmetric")


def test_periodic_teeth(tmp_path_factory):
    d = noisy(tmp_path_factory, "rack", rack, sigma=0.01)
    scan.section_cut(d, "Scan", "XY", offset=0, name="mid")
    f = scan.section_fit(d, "mid", periodic=True, within={"min": [1, 9], "max": [43, 12]})
    p = f["chains"][0]["periodic"]
    assert p["teeth"] == 10 and abs(p["pitch"] - 4) < 0.02 and p["crestsBy"] == "material"
    assert abs(p["depth"]["mean"] - 1.5) < 0.05 and abs(p["riser"] - 1) < 0.1 and abs(p["facet"] - 3) < 0.1
    assert p["along"] == "u"


def cup(d):
    s = d.sketch("o", "XY")
    s.circle((0, 0), r="20 mm")
    d.extrude("O", s, 30)
    d.plane("floor", base="XY", offset=2)
    i = d.sketch("i", "floor")
    i.circle((0, 0), r="18 mm")
    d.extrude("I", i, 40, op="cut")


def test_skin_and_facing(tmp_path_factory):
    d = noisy(tmp_path_factory, "cup", cup)
    scan.section_cut(d, "Scan", "YZ", name="ax")
    inner = scan.section_get(d, "ax", skin="inner")["chains"]
    walls = [c for c in inner if c["length"] > 20]
    assert len(walls) == 2 and all(abs(abs(c["bounds"]["min"][0]) - 18) < 0.2 for c in walls)
    outer = scan.section_get(d, "ax", skin="outer")["chains"][0]
    assert abs(outer["bounds"]["min"][0] + 20) < 0.1 and outer["length"] > 100
    up = scan.section_get(d, "ax", facing={"dir": [0, 1]})["chains"]
    assert abs(min(c["bounds"]["min"][1] for c in up) - 2) < 0.1


def test_section_render_gap(tmp_path_factory, tmp_path):
    d = noisy(tmp_path_factory, "slot", slot)
    scan.section_cut(d, "Scan", "XY", offset=3, name="mid")
    r = scan.sketch_fit(d, "prof", plane="XY", fit={"level": 3})
    d.extrude("body", r["sketch_object"], 6)
    out = scan.section_render(d, "mid", tolerance=0.1, path=str(tmp_path / "s.png"))
    assert os.path.exists(out["picture"]) and out["gap"]["read"] > 200
    assert out["gap"]["over"] < 0.02 * out["gap"]["read"] and out["map"]["unitsPerPx"] > 0
    with open(out["picture"], "rb") as f:
        assert f.read(8) == b"\x89PNG\r\n\x1a\n"
    r2 = scan.section_render(d, plane="XZ", offsets=[0, 8], up="z", path=str(tmp_path / "t.png"))
    assert len(r2["tiles"]) == 2 and os.path.exists(r2["picture"])


def tube(d):
    p = d.sketch("p", "YZ")
    l1 = p.line((0, 0), (0, 40))
    a1 = p.tangent_arc(l1, (40, 80))
    q = d.sketch("q", "XY")
    q.rect_center((0, 0), "20 mm", "10 mm")
    d.sweep("sw", q, [p.ref(l1), p.ref(a1)])


def test_tube_trace_route_and_sweep(tmp_path_factory):
    d = noisy(tmp_path_factory, "tube", tube, sigma=0.01)
    tr = scan.tube_trace(d, "Scan", start=(0, 0, 20), direction=(0, 0, 1), both=True, path="route")
    assert abs(tr["size"]["major"] - 20) < 0.4 and abs(tr["size"]["minor"] - 10) < 0.4
    assert [r["kind"] for r in tr["route"]] == ["straight", "bend"]
    assert abs(tr["route"][1]["radius"] - 40) < 1.0 and tr["residual"]["max"] < 0.3
    assert len(tr["path"]["curves"]) == 2
    sp = scan.trace_spine(d, "Scan", start=(0, 0, 10), direction=(0, 0, 1), step=3)
    assert len(sp["points"]) > 5 and np.abs(sp["points"][:4, 0]).max() < 0.2
    sw = scan.fit_sweep(d, "Scan", "arm", "route", stations=8)
    assert not sw["errors"], sw["errors"]
    assert max(sw["variation"]) < 0.3
    assert scan.deviation(d, "Scan", bodies=[b["id"] for b in d.bodies if b.get("kind") != "mesh"])["body_to_mesh"]["median_mm"] < 0.3


def frustum(d):
    s1 = d.sketch("s1", "XY")
    s1.rect_center((0, 0), "30 mm", "16 mm")
    d.plane("p2", base="XY", offset=40)
    s2 = d.sketch("s2", "p2")
    s2.rect_center((0, 0), "22 mm", "12 mm")
    d.loft("L", [s1, s2])


def test_fit_loft_stations_like_and_inner(tmp_path_factory):
    d = noisy(tmp_path_factory, "frustum", frustum)
    scan.sketch_fit(d, "st1", plane="XY", offset=5, fit={"accept": {"sigmas": 3, "kinds": ["horizontal", "vertical", "symmetric"]}})
    r = scan.fit_loft_stations(d, "M", [{"sketch": "st1"}] + [{"origin": [0, 0, z], "normal": [0, 0, 1]} for z in (20, 35)],
                               like="st1", inner={"wall": 1.5})
    assert not r["errors"] and not r["inner"]["errors"], (r["errors"], r["inner"])
    for st in r["stations"][1:]:
        assert st["fit"]["rms"] < 0.08 and st["fitted"][0]["like"]["copied"]["pieces"] == 4
    vol = sum(b["volume"] for b in d.bodies if b.get("kind") != "mesh")
    assert 0 < vol < 0.4 * 30 * 16 * 30


def test_fit_section_kinds_and_fillets(tmp_path_factory):
    d = noisy(tmp_path_factory, "rr", rounded_rect, deflection=0.01)
    r = scan.fit_section(d, "Scan", "XY", "sharp", offset=3, kind="outline", tol=0.1, fillets_max=1.5)
    assert len(r["fillets"]) == 4 and all(abs(f["r"] - 0.8) < 0.3 for f in r["fillets"])
    assert all(abs(f["world"][2] - 3) < 1e-6 for f in r["fillets"])
    s = r["sketch"]
    assert sorted(c["type"] for c in s.curves if not c.get("construction")) == ["line"] * 4
    d.extrude("E", s, 3, direction="symmetric")
    names = scan.apply_fillets(d, "R", "Body2" if any(b["name"] == "Body2" for b in d.bodies) else d.bodies[-1]["name"], r["fillets"])
    assert names and not d.errors
    sym = scan.fit_section(d, "Scan", "XY", "sym", offset=3, kind="symmetric", tol=0.2, dimension=False)
    assert sym["loops"] == ["outline_symmetric"] and sym["fit"]["p90_mm"] < 0.2
    sp = scan.fit_section(d, "Scan", "XY", "spl", offset=3, kind="spline", tol=0.1, intent=False, dimension=False)
    assert sp["loops"] == ["spline"] and sp["fit"]["p90_mm"] < 1.0 and len(sp["sketch"].profiles()) == 1


def test_numbers_from_the_scan(tmp_path_factory):
    def rounded_block(d):
        block(d)
        d.fillet("F", d.edges().parallel("Z"), "3 mm")
    d = noisy(tmp_path_factory, "rblock", rounded_block, deflection=0.01)
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), "40 mm", "30 mm")
    d.extrude("E", s, distance="fit")
    f = d._feature("E")
    rec = f["data"]["fit"]["distance"]
    assert abs(rec["value"] - 20) < 0.1 and rec["used"] == 20 and rec["nominal"] == 20
    assert d.bodies[-1]["bbox"][1][2] == pytest.approx(20, abs=1e-6)
    d.fillet("F", d.edges().parallel("Z"), radius="fit")
    rec = d._feature("F")["data"]["fit"]["radius"]
    assert abs(rec["value"] - 3) < 0.15 and rec["used"] == 3 and not d.errors
    out = d.refit("F")
    assert abs(out["fitted"]["radius"]["value"] - rec["value"]) < 1e-6 and out["was"]["radius"]["used"] == 3


def test_chamfer_and_draft_fit(tmp_path_factory):
    def tapered(d):
        s = d.sketch("sk", "XY")
        s.rect_center((0, 0), "40 mm", "30 mm")
        d.extrude("E", s, 20, taper="-3 deg")
    d = noisy(tmp_path_factory, "tapered", tapered, deflection=0.01)
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), "40 mm", "30 mm")
    d.extrude("E", s, 20)
    solid = [b["id"] for b in d.bodies if b.get("kind") != "mesh"][0]
    sides = [f for f in d.faces(solid) if f["type"] == "plane" and abs(f["dir"][2]) < 0.5]
    got = scan.fit_draft_angle(d, "Scan", sides, (0, 0, 1))
    assert abs(abs(got["value"]) - 3) < 0.2 and got["faces"] == 4

    def chamfered(d):
        block(d)
        d.chamfer("C", d.edges().parallel("Z"), "2 mm")
    d2 = noisy(tmp_path_factory, "chamfered", chamfered, deflection=0.01)
    block(d2)
    solid = [b["id"] for b in d2.bodies if b.get("kind") != "mesh"][0]
    d2.chamfer("C", d2.edges(solid).parallel("Z"), distance="fit")
    rec = d2._feature("C")["data"]["fit"]["distance"]
    assert abs(rec["value"] - 2) < 0.15 and rec["used"] == 2 and not d2.errors


def test_outline_and_clearance(tmp_path_factory):
    d = noisy(tmp_path_factory, "slot", slot)
    loops = scan.outline(d, "Scan", "XY", gap=1.0)
    assert len(loops) == 1
    L = loops[0]
    assert np.ptp(L[:, 0]) == pytest.approx(62, abs=0.6) and np.ptp(L[:, 1]) == pytest.approx(26, abs=0.6)
    c = scan.clearance_sketch(d, "Scan", "XY", 2.0, "clear", tol=0.3)
    assert c["fit"]["p90_mm"] < 0.5
    pr = c["sketch"].profiles()
    assert pr and max(p["area"] for p in pr) > 60 * 24


def test_creases_and_datums(tmp_path_factory):
    d = noisy(tmp_path_factory, "block", block, sigma=0.005)
    cr = scan.network_suggest_creases(d, "Scan", min_len=5)
    assert 4 <= len(cr) <= 16 and all(abs(c["angle"] - 90) < 5 for c in cr)
    assert max(c["length"] for c in cr) <= 41 and sum(c["length"] for c in cr) > 200
    p = scan.datum_plane(d, "Scan", (5, 3, 21), "top")
    assert abs(abs(p["normal"][2]) - 1) < 1e-3 and abs(p["point"][2] - 20) < 0.05 and p["flatness_mm"] < 0.1
    q = scan.datum_point(d, "Scan", (5, 3, 25), "pt")
    assert abs(q["point"][2] - 20) < 0.05 and abs(q["moved_mm"] - 5) < 0.05
    assert not d.errors


def d_bar(d):
    p = d.sketch("p", "YZ")
    l1 = p.line((0, 0), (0, 60))
    s = d.sketch("q", "XY")
    scan.d_section(d, s, "arm", w=28, h=14, rc=4, top=6)
    d.sweep("sw", s, [p.ref(l1)])


def test_ideal_d_section_fit_params(tmp_path_factory):
    d = noisy(tmp_path_factory, "dbar", d_bar)
    sec = scan.section(d, "Scan", "XY", 30)
    pts = max(sec.loops, key=len)
    s = d.sketch("prof", "XY")
    made = scan.d_section(d, s, "fit", w=27, h=13, rc=3.5, top=5.5)
    assert s.status()["dof"] == 0 and len(made["curves"]) == 4
    r = scan.fit_params(d, s, made["params"], pts, round_to=0.5, tol=0.2, bounds={"fit_rc": (2.5, 6)})
    assert r["values"]["fit_w"] == pytest.approx(28, abs=0.5) and r["values"]["fit_h"] == pytest.approx(14, abs=0.5)
    assert r["p90_mm"] < 0.3


def dome(d):
    d.sphere("S", diameter=60)


def test_surface_fit_reads_its_evidence(tmp_path_factory):
    d = noisy(tmp_path_factory, "dome", dome, deflection=0.05)
    r = scan.surface_fit(d, "cap", {"box": {"min": [-15, -15, 20], "max": [15, 15, 31]}}, fit={"net": 12})
    assert r["status"] in ("ok", "warning") and r["points"] > 50 and r["p90"] < 0.2
    again = scan.surface_read(d, "cap")
    assert again["rms"] == r["rms"]


def test_help_entries():
    from cleancad import scan_sections
    assert set(scan_sections.__all__) - {"Frame"} <= set(scan_sections.HELP)
    for name in scan_sections.__all__:
        assert hasattr(cc.scan, name), name

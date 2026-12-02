'CleanCAD regression coverage.'
import math
import os
import struct

import numpy as np
import pytest

import cleancad as cc
from cleancad import _scan_common as C
from cleancad import _scan_maps as S


def write_stl(path, v, f):
    with open(path, "wb") as out:
        out.write(b"\0" * 80)
        out.write(struct.pack("<I", len(f)))
        for t in f:
            out.write(struct.pack("<3f", 0, 0, 0))
            for k in t:
                out.write(struct.pack("<3f", *v[k]))
            out.write(struct.pack("<H", 0))


def from_arrays(tmp_path, name, V, F):
    p = tmp_path / (name + ".stl")
    write_stl(p, V, F)
    d = cc.Design(name, show=False)
    made = d.import_file(str(p))
    d.rename_body(made["bodies"][0], "Scan")
    return d


def scan_like(tmp_path, name, build, L=1.2, noise=0.01, seed=0, deflection=0.01):
    """A body built here, meshed, remeshed to even triangles and split to edges of L at most (a scan's even spacing), jiggled along
    the normals, as an STL scan."""
    src = cc.Design("truth", show=False)
    build(src)
    assert not src.errors, src.errors
    # (exported and read back rather than d.tessellate: a CAD tessellation as a mesh body is slow to make here)
    raw = tmp_path / (name + "_cad.stl")
    src.export(str(raw), deflection=deflection, angle=0.1)
    mid = cc.Design("mesh", show=False)
    mid.import_file(str(raw))
    mid.mesh_remesh("M", edge_length=L)
    assert not mid.errors, mid.errors
    V, F = cc.scan.arrays(mid, mid.bodies[0]["id"])
    V, F = S.refine(V, F, L)
    if noise:
        vn = C.Mesh("x", V, F).vn
        V = V + vn * np.random.default_rng(seed).normal(0, noise, len(V))[:, None]
    return from_arrays(tmp_path, name, V, F)


def plate_part(d):
    """60 x 40 x 10 on XY, a 10 hole through the middle, a boss 12 across and 4 high at (18, 0) on top."""
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), "60 mm", "40 mm")
    s.circle((0, 0), d="10 mm")
    d.extrude("E", s, 10)
    d.plane("top", base="XY", offset=10)
    s2 = d.sketch("s2", "top")
    s2.circle((18, 0), d="12 mm")
    d.extrude("B", s2, 4, op="join")


@pytest.fixture(scope="module")
def plate0(tmp_path_factory):
    return scan_like(tmp_path_factory.mktemp("p0"), "plate0", plate_part, noise=0)


def test_refine_is_conforming():
    d = cc.Design("t", show=False)
    d.box("B", 30, 20, 10)
    d.tessellate("T")
    V, F = cc.scan.arrays(d, "Body1")
    V2, F2 = S.refine(V, F, 1.5)
    m = C.Mesh("r", V2, F2)
    assert (m.edges[1] == 2).all()
    vol = np.einsum("ij,ij->i", V2[F2[:, 0]], np.cross(V2[F2[:, 1]], V2[F2[:, 2]])).sum() / 6
    assert abs(abs(vol) - 6000) < 1e-6
    assert np.allclose(V2[:len(V)], V)
    E = np.r_[F2[:, [0, 1]], F2[:, [1, 2]]]
    assert np.linalg.norm(V2[E[:, 0]] - V2[E[:, 1]], axis=1).max() <= 1.5 + 1e-9


def test_segment_planes_twins_and_mark(plate0):
    d = plate0
    sg = S.scan_segment(d, "Scan", symmetric="XZ")
    by = {(r.get("axis"), r.get("at")): r for r in sg["regions"] if "axis" in r}
    bottom = next(r for (ax, at), r in by.items() if ax == "-Z" and abs(at) < 0.05)
    assert abs(bottom["area"] - (2400 - math.pi * 25)) < 40
    top = [r for r in sg["regions"] if r.get("axis") == "+Z" and abs(r["at"] - 10) < 0.05]
    assert top and abs(top[0]["area"] - (2400 - math.pi * 25 - math.pi * 36)) < 60
    assert any(r.get("axis") == "+Z" and abs(r["at"] - 14) < 0.05 for r in sg["regions"])
    sides = {r["axis"] for r in sg["regions"] if r.get("axis") in ("+X", "-X", "+Y", "-Y")}
    assert sides == {"+X", "-X", "+Y", "-Y"}
    ypos = next(r for r in sg["regions"] if r.get("axis") == "+Y")
    yneg = next(r for r in sg["regions"] if r.get("axis") == "-Y")
    assert ypos["mirror"]["id"] == yneg["id"] and ypos["mirror"]["mm"] < 0.05
    assert bottom["mirror"]["id"] == "self"
    assert any(n["deg"] > 80 and not n["smooth"] for n in bottom["neighbours"])
    mk = S.scan_segment(d, "Scan", symmetric="XZ", mark=[ypos["id"], yneg["id"]])
    assert mk["marked"] == len(C.marks(d, d.body("Scan")["id"])) and "regions" not in mk
    assert mk["found"] == sg["found"]
    # the mirror plane searched for (the plate is symmetric about XZ only: the boss sits off at x = 18)
    sym = S.scan_segment(d, "Scan", symmetric="symmetry")
    yp = next(r for r in sym["regions"] if r.get("axis") == "+Y")
    assert yp["mirror"]["id"] == next(r for r in sym["regions"] if r.get("axis") == "-Y")["id"]


def test_segment_curved_runs(tmp_path):
    def boss(d):
        d.box("B", 40, 40, 6)
        d.cylinder("C", 24, 20, op="join")
    d = scan_like(tmp_path, "boss", boss)
    sg = S.scan_segment(d, "Scan", limit=60)
    runs = [r for r in sg["curvedRuns"] if "cylinder" in r]
    assert runs, sg["curvedRuns"]
    cy = runs[0]["cylinder"]
    assert abs(cy["radius"] - 12) < 0.1 and abs(abs(cy["axis"][2]) - 1) < 1e-3
    assert np.hypot(*cy["point"][:2]) < 0.1
    curved = [r for r in sg["regions"] if r.get("curved")]
    assert curved and all("run" in r for r in curved)

    def dshape(d):
        s = d.sketch("s", "XY")
        s.rect_center((0, 0), "30 mm", "20 mm")
        s.circle((15, 0), d="20 mm")
        d.extrude("E", s, 12, profiles="all")
    sg = S.scan_segment(scan_like(tmp_path, "dsh", dshape), "Scan")
    assert any(r.get("along") == [0.0, 0.0, 1.0] and "cylinder" not in r for r in sg["curvedRuns"]), sg["curvedRuns"]


def test_draft_patches(tmp_path):
    def tapered(d):
        s = d.sketch("s", "XY")
        s.rect_center((0, 0), "40 mm", "30 mm")
        d.extrude("E", s, 15, taper="-3 deg")
        d.cylinder("H", 10, 15, op="cut")
    d = scan_like(tmp_path, "taper", tapered)
    r = S.scan_draft(d, "Scan", pull=[0, 0, 1])
    flats = [p for p in r["patches"] if not p["round"] and p["area"] > 100]
    assert len(flats) == 4, r["patches"]
    assert all(abs(p["draftDeg"] - 3) < 0.15 for p in flats), [p["draftDeg"] for p in flats]
    assert {p.get("faces") for p in flats} == {"+X", "-X", "+Y", "-Y"}
    rnd = [p for p in r["patches"] if p["round"]]
    assert len(rnd) == 1 and abs(rnd[0]["radius"] - 5) < 0.05 and rnd[0]["hole"]
    assert abs(rnd[0]["draftDeg"]) < 0.3
    r2 = S.scan_draft(d, "Scan", pull=[0, 0, -1])
    assert all(p["draftDeg"] < -2.8 for p in r2["patches"] if not p["round"] and p["area"] > 100)
    r3 = S.scan_draft(d, "Scan", pull=[0, 0, 1], split="YZ")
    assert all(p.get("side") in (1, -1) for p in r3["patches"])
    assert all(p["box"]["min"][0] >= -0.05 or p["box"]["max"][0] <= 0.05 for p in r3["patches"])


def _grid(zfun, nx=61, ny=61, half=20, noise=0.01, seed=0):
    """A height field over a square (normals up), as mesh arrays. (Tessellating doubly curved CAD faces is slow here: numpy instead.)"""
    x = y = np.linspace(-half, half, nx)
    X, Y = np.meshgrid(x, y, indexing="ij")
    Z = zfun(X, Y) + np.random.default_rng(seed).normal(0, noise, X.shape)
    i, j = np.meshgrid(np.arange(nx - 1), np.arange(ny - 1), indexing="ij")
    a = (i * ny + j).ravel()
    F = np.r_[np.c_[a, a + ny, a + ny + 1], np.c_[a, a + ny + 1, a + 1]]
    return np.c_[X.ravel(), Y.ravel(), Z.ravel()], F


def test_fit_surface_models(tmp_path):
    d = from_arrays(tmp_path, "dome", *_grid(lambda X, Y: np.sqrt(2500 - X ** 2 - Y ** 2) - 40))
    f = S.scan_fit_surface(d, "Scan", box={"min": [-12, -12, 5], "max": [12, 12, 20]}, normal={"dir": [0, 0, 1]})
    assert f["best"] == "quadric" and f["quadric"]["rms"] < 0.03
    c = f["quadric"]["curvature"]
    assert c["shape"] == "dome" and abs(c["r1"] - 50) < 3 and abs(c["r2"] - 50) < 3
    assert f["frame"]["normal"][2] > 0.99
    # a cylinder R30 lying along Y: an open tube about Z, turned
    V, F = _tube(lambda T, H: 30 + 0 * T, L=40, nth=180, nt=41, noise=0)
    V = np.c_[V[:, 0], V[:, 2], -V[:, 1]]
    d = from_arrays(tmp_path, "cyl", V, F)
    f = S.scan_fit_surface(d, "Scan", box={"min": [-10, -50, 20], "max": [10, 50, 31]})
    c = f["quadric"]["curvature"]
    assert c["shape"] == "cylinder" and abs(c["r1"] - 30) < 1.5
    assert abs(abs(c["axis2"][1]) - 1) < 0.01
    d = from_arrays(tmp_path, "flat", *_grid(lambda X, Y: 0 * X, noise=0))
    f = S.scan_fit_surface(d, "Scan", box={"min": [-10, -10, -1], "max": [10, 10, 1]})
    assert f["best"] == "plane" and f["plane"]["rms"] < 1e-5
    with pytest.raises(ValueError):
        S.scan_fit_surface(d, "Scan", vertices=[0, 1, 2])


def stepped_part(d):
    """40 x 40 x 5, a pad 16 x 20 x 3 on it at (-8, 0), a pocket 10 x 10 x 2 at (10, 0)."""
    d.box("B", 40, 40, 5)
    d.plane("top", base="XY", offset=5)
    d.box("P", 16, 20, 3, plane="top", center=(-8, 0), op="join")
    d.plane("pk", base="XY", offset=3)
    d.box("K", 10, 10, 2, plane="pk", center=(10, 0), op="cut")


@pytest.fixture(scope="module")
def stepped(tmp_path_factory):
    return scan_like(tmp_path_factory.mktemp("st"), "stepped", stepped_part)


def test_heightmap_grid_levels_and_views(stepped):
    h = S.scan_heightmap(stepped, "Scan", cell=2)
    assert h["cols"] * h["rows"] <= 1600 and len(h["grid"]) == h["rows"]

    def at(x, y):
        c = int((x - h["origin"][0]) // h["cell"])
        r = int((y - h["origin"][1]) // h["cell"])
        return h["grid"][r][c]
    assert abs(at(-8, 1) - 8) < 0.05 and abs(at(10, 1) - 3) < 0.05 and abs(at(-17, -17) - 5) < 0.05
    lv = S.scan_heightmap(stepped, "Scan", levels=True)
    hs = [L["height"] for L in lv["levels"]]
    assert "grid" not in lv and len(hs) == 3, lv["levels"]
    assert abs(hs[0] - 5) < 0.02 and abs(hs[1] - 8) < 0.02 and abs(hs[2] - 3) < 0.02
    assert abs(sum(L["sharePct"] for L in lv["levels"]) - 100) < 2
    under = S.scan_heightmap(stepped, "Scan", axis="+z")
    assert abs(under["max"]) < 0.05 and abs(under["min"]) < 0.05
    side = S.scan_heightmap(stepped, "Scan", axis="-x")
    assert abs(side["max"] - 20) < 0.05 and side["uv"] == ["y", "z"]
    n = [math.sin(math.radians(30)), 0, math.cos(math.radians(30))]
    hp = S.scan_heightmap(stepped, "Scan", plane={"origin": [0, 0, 0], "normal": n}, box={"world": {"min": [-20, -20, -1], "max": [20, 20, 10]}})
    assert hp["frame"]["normal"] == pytest.approx(n, abs=1e-4) and hp["hit"] > 100


def test_heightmap_relief_deviation_picture(stepped, tmp_path):
    r = S.scan_heightmap(stepped, "Scan", of="relief", smooth=1.0, picture=True, path=str(tmp_path / "relief.png"))
    assert os.path.exists(r["picture"])
    G = np.array([[np.nan if x is None else x for x in row] for row in r["grid"]])
    assert np.nanmedian(np.abs(G)) < 0.05
    assert np.nanmax(G) > 0.5
    only = S.scan_heightmap(stepped, "Scan", grid=False, path=str(tmp_path) + "/")
    assert "grid" not in only and os.path.exists(only["picture"])
    with pytest.raises(ValueError):
        S.scan_heightmap(stepped, "Scan", of="deviation")


def test_heightmap_deviation_against_body(tmp_path):
    d = scan_like(tmp_path, "dev", lambda d: d.box("B", 20, 20, 10), noise=0)
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), "20 mm", "20 mm")
    d.extrude("blk", s, 9.5)
    h = S.scan_heightmap(d, "Scan", of="deviation", cell=2)
    assert abs(h["min"] - 0.5) < 0.05 and abs(h["max"] - 0.5) < 0.05


def test_outline_rounds_and_circle(tmp_path):
    def rounded(d):
        s = d.sketch("s", "XY")
        s.rect_center((0, 0), "60 mm", "40 mm")
        d.extrude("E", s, 6)
        d.fillet("F", d.edges().parallel("Z"), 5)
        s2 = d.sketch("s2", "XY")
        s2.circle((10, 5), d="12 mm")
        d.extrude("C", s2, 6, op="cut")
    d = scan_like(tmp_path, "outline", rounded)
    o = S.scan_outline(d, "Scan", picture=True, path=str(tmp_path / "outline.png"))
    assert os.path.exists(o["picture"])
    outer, hole = o["loops"][:2]
    assert not outer["hole"] and hole["hole"]
    assert len(outer["points"]) == 4 and len(outer["rounds"]) == 4, outer
    assert all(abs(r["radius"] - 5) < 0.25 for r in outer["rounds"])
    corners = np.abs(np.array(outer["points"]))
    assert np.allclose(corners, [30, 20], atol=0.15)
    assert outer["worst"] <= 0.2 and "worstAt" not in outer
    c = hole["circle"]
    assert abs(c["radius"] - 6) < 0.05 and np.allclose(c["center"], [10, 5], atol=0.05)
    assert abs(outer["area"] - (2400 - (4 - math.pi) * 25)) < 15
    o2 = S.scan_outline(d, "Scan", box={"min": [-40, -40, 2], "max": [40, 40, 4]})
    assert len(o2["loops"]) == 2 and abs(o2["loops"][0]["area"] - outer["area"]) < 15


def test_pattern_counts_holes(tmp_path):
    def disk(d):
        s = d.sketch("s", "XY")
        s.circle((0, 0), d="60 mm")
        s.circle((0, 0), d="16 mm")
        for i in range(8):
            a = math.radians(22.5 + 45 * i)
            s.circle((20 * math.cos(a), 20 * math.sin(a)), d="6 mm")
        d.extrude("E", s, 5)
    d = scan_like(tmp_path, "disk", disk)
    p = S.scan_pattern(d, "Scan", "Z", at=[2.5])
    h = p["heights"][0]
    assert p["count"] == 8 and h["count"] == 8 and h["score"] > 0.9, h
    assert abs(h["pitchDeg"] - 45) < 1e-6 and abs(h["phaseDeg"] - 22.5) < 0.5
    assert abs(h["betweenDeg"] - 45) < 0.5
    assert len(h["instances"]) == 8
    assert all(abs(i["radius"] - 20) < 0.3 and abs(i["share"] - 0.125) < 0.01 for i in h["instances"])
    rings = sorted(r["radius"] for r in h["rings"])
    assert np.allclose(rings, [8, 30], atol=0.05)
    p = S.scan_pattern(d, "Scan", {"origin": [0, 0, 0], "dir": [0, 0, 1]}, at=[[5, 5, 2.5]], radius={"min": 12, "max": 28}, instances=False)
    assert p["heights"][0]["count"] == 8 and "instances" not in p["heights"][0]
    q = S.scan_pattern(scan_like(tmp_path, "plain", lambda d: d.cylinder("C", 40, 5)), "Scan", "Z", at=[2.5])
    assert q["count"] == 1 and q["heights"][0]["rings"]


# ---- threads: an open tube rho(t, theta) about Z, written as a scan

def _tube(rfun, L=20, nth=96, nt=70, outward=True, noise=0.005, seed=0):
    tt = np.linspace(-L / 2, L / 2, nt)
    th = np.linspace(0, 2 * np.pi, nth, endpoint=False)
    T, H = np.meshgrid(tt, th, indexing="ij")
    rho = rfun(T, H)
    V = np.c_[(rho * np.cos(H)).ravel(), (rho * np.sin(H)).ravel(), T.ravel()]
    V += np.random.default_rng(seed).normal(0, noise, V.shape)
    i, j = np.meshgrid(np.arange(nt - 1), np.arange(nth), indexing="ij")
    a = (i * nth + j).ravel()
    b = (i * nth + (j + 1) % nth).ravel()
    F = np.r_[np.c_[a, b, b + nth], np.c_[a, b + nth, a + nth]]
    return V, (F if outward else F[:, ::-1])


def _thread(r_min=2.45, depth=0.55, pitch=1.0, hand=1, internal=False, L=10, noise=0.01):
    def rf(T, H):
        u = T / pitch - hand * H / (2 * np.pi)
        f = u - np.floor(u)
        return r_min + depth * np.clip(1.6 - 3.2 * np.abs(f - 0.5), 0, 1)
    return _tube(rf, L=L, nth=120, nt=int(L / pitch * 14), outward=not internal, noise=noise)


def test_thread_read_boss_bore_hand_and_plain(tmp_path):
    ax = {"origin": (0, 0, 0), "dir": (0, 0, 1), "radius": 2.75, "length": 9}
    d = from_arrays(tmp_path, "m6", *_thread())
    r = S.thread_read(d, "Scan", ax)
    assert r["thread"] and abs(r["pitch"] - 1.0) < 0.01 and r["hand"] == "right", r
    assert not r["internal"] and r["suggested"]["size"] == "M6"
    assert r["feature"]["kind"] == "thread" and r["feature"]["size"] == "M6"
    assert abs(r["major"] - 6.0) < 0.1 and r["agree"] >= 2
    d = from_arrays(tmp_path, "m6l", *_thread(hand=-1, internal=True, r_min=2.5))
    r = S.thread_read(d, "Scan", ax)
    assert r["thread"] and r["leftHanded"] and r["internal"] and r["feature"]["leftHanded"]
    assert r["suggested"]["size"] == "M6"
    d = from_arrays(tmp_path, "plain", *_thread(depth=0.0))
    r = S.thread_read(d, "Scan", dict(ax, radius=2.45))
    assert not r["thread"] and r["suggested"] is None
    d = from_arrays(tmp_path, "rings", *_thread(hand=0))
    r = S.thread_read(d, "Scan", ax)
    assert not r["thread"] and r["mode"] == "rings"


def test_thread_read_from_cylinder_element(tmp_path):
    d = from_arrays(tmp_path, "m5", *_thread(r_min=2.0, depth=0.45, pitch=0.8, L=8))
    C.put_element(d, {"name": "Stud", "kind": "cylinder", "center": [0, 0, 0], "axis": [0, 0, 1], "radius": 2.25, "length": 7.5,
                      "side": "outside", "source": {"tool": "test", "mesh": d.body("Scan")["id"]}})
    r = S.thread_read(d, "Scan", "Stud", profile=True)
    assert r["thread"] and abs(r["pitch"] - 0.8) < 0.01
    assert r["suggested"]["size"] == "M5" and len(r["profile"]["diameter"]) == 200


def test_help_names_every_tool():
    assert set(S.MAPS_HELP) == {n for n in S.__all__ if n.startswith(("scan_", "thread_"))}

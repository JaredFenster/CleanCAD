'CleanCAD regression coverage.'
import math
import os
import struct

import numpy as np
import pytest

import cleancad as cc
from cleancad import _scan_common as C

scan = cc.scan


def write_stl(path, v, f):
    with open(path, "wb") as out:
        out.write(b"\0" * 80)
        out.write(struct.pack("<I", len(f)))
        for t in f:
            out.write(struct.pack("<3f", 0, 0, 0))
            for k in t:
                out.write(struct.pack("<3f", *v[k]))
            out.write(struct.pack("<H", 0))


def mesh_design(tmp_path, V, F, name="scan", noise=0.0, seed=0, transform=None):
    """A design holding (V, F) as the mesh body "Scan", jiggled along its normals by `noise` and moved by a 4 x 4 `transform`."""
    V = np.asarray(V, float)
    if noise:
        vn = C.Mesh("x", V, F).vn
        V = V + vn * np.random.default_rng(seed).normal(0, noise, len(V))[:, None]
    if transform is not None:
        T = np.asarray(transform, float)
        V = V @ T[:3, :3].T + T[:3, 3]
    p = tmp_path / (name + ".stl")
    write_stl(p, V, F)
    d = cc.Design(name, show=False)
    made = d.import_file(str(p))
    d.rename_body(made["bodies"][0], "Scan")
    return d


def cad_scan(tmp_path, build, L=1.5, noise=0.01, name="scan", seed=0, transform=None):
    src = cc.Design("truth", show=False)
    build(src)
    assert not src.errors, src.errors
    src.tessellate("T", deflection=0.01)
    v, f = scan.arrays(src, src.bodies[0]["id"])
    v, f = C.refine(v, f, L)
    return mesh_design(tmp_path, v, f, name, noise, seed, transform)


def plate(d):
    """60 x 40 x 10 on Z = 0, a 10 hole through the middle, a 12 boss 4 high at (18, 0) on top."""
    s = d.sketch("sk", "XY")
    s.rect((-30, -20), (30, 20))
    s.circle((0, 0), d="10 mm")
    d.extrude("E", s, 10)
    d.plane("top", base="XY", offset=10)
    t = d.sketch("boss", "top")
    t.circle((18, 0), d="12 mm")
    d.extrude("B", t, 4, op="join")


def block(d):
    """60 x 40 x 15, a hole of 8 at (10, 5)."""
    s = d.sketch("sk", "XY")
    s.rect((-30, -20), (30, 20))
    s.circle((10, 5), d="8 mm")
    d.extrude("E", s, 15)


def tube(rfun, L=20, nth=96, nt=70, outward=True):
    """An open tube rho = rfun(t, theta) about Z (normals away from the axis for a boss, towards it for a bore)."""
    tt = np.linspace(-L / 2, L / 2, nt)
    th = np.linspace(0, 2 * np.pi, nth, endpoint=False)
    T, H = np.meshgrid(tt, th, indexing="ij")
    rho = rfun(T, H)
    V = np.c_[(rho * np.cos(H)).ravel(), (rho * np.sin(H)).ravel(), T.ravel()]
    i, j = np.meshgrid(np.arange(nt - 1), np.arange(nth), indexing="ij")
    a = (i * nth + j).ravel()
    b = (i * nth + (j + 1) % nth).ravel()
    F = np.r_[np.c_[a, b, b + nth], np.c_[a, b + nth, a + nth]]
    return V, (F if outward else F[:, ::-1])


def grid(zfun, nx=61, ny=41):
    x, y = np.linspace(-20, 20, nx), np.linspace(-15, 15, ny)
    X, Y = np.meshgrid(x, y, indexing="ij")
    Z = zfun(X, Y)
    i, j = np.meshgrid(np.arange(nx - 1), np.arange(ny - 1), indexing="ij")
    a = (i * ny + j).ravel()
    F = np.r_[np.c_[a, a + ny, a + ny + 1], np.c_[a, a + ny + 1, a + 1]]
    return np.c_[X.ravel(), Y.ravel(), Z.ravel()], F


def rotation(rx, ry, rz, t=(0, 0, 0)):
    cx, sx, cy, sy, cz, sz = (f(math.radians(a)) for a in (rx, ry, rz) for f in (math.cos, math.sin))
    Rx = np.array([[1, 0, 0], [0, cx, -sx], [0, sx, cx]])
    Ry = np.array([[cy, 0, sy], [0, 1, 0], [-sy, 0, cy]])
    Rz = np.array([[cz, -sz, 0], [sz, cz, 0], [0, 0, 1]])
    T = np.eye(4)
    T[:3, :3] = Rz @ Ry @ Rx
    T[:3, 3] = t
    return T


@pytest.fixture(scope="module")
def plate_scan(tmp_path_factory):
    return cad_scan(tmp_path_factory.mktemp("plate"), plate)


# --------------------------------------------------------------------------- before modelling

def test_refine_is_conforming():
    d = cc.Design("t", show=False)
    d.box("B", 30, 20, 10)
    d.tessellate("T")
    v, f = scan.arrays(d, "Body1")
    V2, F2 = C.refine(v, f, 1.5)
    m = C.Mesh("r", V2, F2)
    assert (m.edges[1] == 2).all()                       # still closed and manifold
    A, B, Cc = (V2[F2[:, i]] for i in range(3))
    assert abs(np.einsum("ij,ij->i", A, np.cross(B, Cc)).sum() / 6) == pytest.approx(6000, abs=1e-6)
    assert np.allclose(V2[:len(v)], v)
    E = m.edges[0]
    assert np.linalg.norm(V2[E[:, 0]] - V2[E[:, 1]], axis=1).max() <= 1.5 + 1e-9


def test_qa_noise_rims_thickness(plate_scan):
    q = scan.scan_qa(plate_scan, "Scan")
    assert q["rims"]["count"] == 0
    assert 0.004 < q["noise"]["median"] < 0.03                   # 0.01 of jitter
    t = q["thickness"]
    assert t["axis"].startswith("z")
    assert abs(t["p50"] - 10) < 0.1 and t["tiltDeg"] < 0.1
    assert any("closed skin" in n for n in q["notes"])
    med, p90 = scan.noise_level(plate_scan, "Scan")
    assert med == pytest.approx(q["noise"]["median"], abs=1e-4) and p90 >= med


def test_qa_tilted_faces_and_open_rims(tmp_path):
    src = cc.Design("truth", show=False)
    src.box("B", 60, 40, 10)
    src.tessellate("T")
    v, f = scan.arrays(src, "Body1")
    v, f = C.refine(v, f, 1.5)
    lo = v.min(0)
    v = v - [lo[0] + 30, lo[1] + 20, lo[2]]                      # centred on the origin, on Z = 0
    top = v[:, 2] > 9.99
    v = v.copy()
    v[top, 2] += np.tan(np.radians(0.5)) * v[top, 0]           # the top leans 0.5 deg towards +x
    cen = v[f].mean(1)
    hole = (cen[:, 2] < 0.01) & (np.hypot(cen[:, 0] - 10, cen[:, 1]) < 6)   # a round patch of the bottom taken out
    d = mesh_design(tmp_path, v, f[~hole])
    q = scan.scan_qa(d, "Scan", axis="z")
    t = q["thickness"]
    assert abs(t["tiltDeg"] - 0.5) < 0.05
    assert t["thickensToward"][0] > 0.99
    assert abs(t["faces"]["topDeg"] - 0.5) < 0.05 and t["faces"]["bottomDeg"] < 0.05
    assert q["rims"]["count"] == 1
    rim = q["rims"]["longest"][0]
    assert 30 < rim["length"] < 60 and abs(rim["center"][0] - 10) < 1.5
    assert any("parallel" in n for n in q["notes"])
    assert len(scan.rims(d, "Scan")) == 1
    # a circle on the rim, numbered as scan_qa numbers them
    r = scan.element_fit(d, "Scan", "circle", rim=1)
    assert abs(r["element"]["radius"] - 6) < 1.0 and r["rim"]["index"] == 1


def test_nearest_and_query_with_marks(plate_scan):
    m = C.mesh(plate_scan, "Scan")
    r = scan.scan_nearest(plate_scan, "Scan", {"point": [0, 10, 10.5]})
    assert abs(r["point"][2] - 10) < 0.05 and r["normal"][2] > 0.95
    assert abs(r["surfaceDistance"] - 0.5) < 0.05
    assert r["vertex"] in m.F[r["triangle"]]
    assert scan.scan_nearest(plate_scan, "Scan", {"vertex": r["vertex"]})["distance"] == 0
    q = scan.scan_query(plate_scan, "Scan", box={"min": [-30, -20, 9.5], "max": [30, 20, 10.5]},
                        normal={"dir": [0, 0, 1], "withinDeg": 20}, limit=50)
    assert q["matched"] > 200 and q["returned"] <= 50 and len(q["points"]) == q["returned"]
    assert q["meanNormal"][2] > 0.99 and abs(q["centroid"][2] - 10) < 0.02
    q2 = scan.scan_query(plate_scan, "Scan", near={"at": [-20, 0, 10], "radius": 3}, mark=True)
    assert "points" not in q2 and q2["marked"] == q2["matched"] > 5
    assert len(scan.marks(plate_scan, "Scan")) == q2["matched"]
    scan.clear_marks(plate_scan)
    assert len(scan.marks(plate_scan, "Scan")) == 0


def test_inspect_says_more(plate_scan):
    info = scan.inspect(plate_scan, "Scan")
    assert info["closed"] and info["watertight"] and info["pieces"] == 1
    assert info["units"] == "plausible mm" and info["open_edges"] == 0
    assert info["volume_mm3"] == pytest.approx(60 * 40 * 10 - math.pi * 25 * 10 + math.pi * 36 * 4, rel=0.01)
    assert info["size"][2] == pytest.approx(14, abs=0.1)
    assert scan.inspect_mesh is scan.inspect


def test_find_planes_holes_slices_and_sections(plate_scan):
    pl = scan.find_planes(plate_scan, "Scan")
    z = sorted({round(p["at"]) for p in pl if p.get("axis") in ("+Z", "-Z")})
    assert z[:2] == [0, 10]
    walls = {p["axis"]: p["at"] for p in pl if p.get("axis") in ("+X", "-X", "+Y", "-Y")}
    assert walls.get("+X") == pytest.approx(30, abs=0.05) and walls.get("-Y") == pytest.approx(-20, abs=0.05)
    holes = scan.find_holes(plate_scan, "Scan", "Z", n=12)
    h = [x for x in holes if x["kind"] == "hole"][0]
    assert abs(h["d"] - 10) < 0.1 and np.allclose(h["center"], [0, 0], atol=0.05)
    boss = [x for x in holes if x["kind"] == "boss" and abs(x["d"] - 12) < 0.2]
    assert boss and np.allclose(boss[0]["center"], [18, 0], atol=0.05) and boss[0]["from"] > 9.5
    rows = scan.slice_stats(plate_scan, "Scan", "Z", n=5, quiet=True)    # (levels off the faces: 2.33, 4.67, ...)
    low = [r for r in rows if r[0] < 10]
    assert all(abs(r[1] - (2400 - math.pi * 25)) < 5 for r in low)
    high = [r for r in rows if r[0] > 10]
    assert all(abs(r[1] - math.pi * 36) < 3 for r in high) and all(r[4] == 1 for r in high)
    P = scan.section_points(plate_scan, "Scan", "XY", offset=5, box=((-6, -6), (6, 6)))
    c = scan.fit_primitive(P, "circle")
    assert abs(c["r"] - 5) < 0.03 and np.allclose(c["center"], [0, 0], atol=0.03) and c["p90_mm"] < 0.05
    line = scan.fit_primitive(scan.section_points(plate_scan, "Scan", "XZ", box=((-25, 9), (-12, 11))), "line")
    assert abs(line["angle_deg"] % 180) < 0.5 or abs(line["angle_deg"] - 180) < 0.5
    e = np.c_[12 * np.cos(np.linspace(0, 6.28, 200)), 5 * np.sin(np.linspace(0, 6.28, 200))] @ np.array([[0.8, 0.6], [-0.6, 0.8]]) + [3, 1]
    el = scan.fit_primitive(e, "ellipse")
    assert el["a"] == pytest.approx(12, abs=1e-3) and el["b"] == pytest.approx(5, abs=1e-3)
    assert el["angle_deg"] == pytest.approx(math.degrees(math.atan2(0.6, 0.8)), abs=0.1)
    pic = scan.plot_sections(plate_scan, "Scan", "Z", levels=[5, 12])
    assert os.path.exists(pic["path"]) and open(pic["path"], "rb").read(4) == b"\x89PNG"


def test_symmetry_planes(plate_scan):
    sym = scan.symmetry_planes(plate_scan, "Scan")
    best = sym[0]
    # Y = 0 is the only mirror plane (the boss is off to +X)
    assert abs(abs(best["normal"][1]) - 1) < 1e-3 and abs(best["d"]) < 0.05
    assert best["p90_mm"] < 0.5


# --------------------------------------------------------------------------- elements

def test_cylinder_bore_and_boss(tmp_path):
    d = mesh_design(tmp_path, *tube(lambda T, H: 4.0 + 0 * T, outward=False), noise=0.005)
    r = scan.element_fit(d, "Scan", "cylinder", at=(0, 4.0, 2.0), side="inside", sigma=2, assumed=8.0)
    el = r["element"]
    assert abs(el["radius"] - 4.0) < 0.01 and el["side"] == "inside"
    assert abs(abs(el["axis"][2]) - 1) < 1e-4
    assert r["fit"]["coverage"]["arcDeg"] == 360 and r["fit"]["coverage"]["length"] > 18
    assert el["diameter_min"] < 8.0 < el["diameter_max"]
    assert abs(r["nominal"]["off"]) < 0.02 and "warning" not in r
    assert set(r["seeds"][0]) >= {"inRegion", "offMm", "deg"}
    assert {"area", "box", "normalSpreadDeg", "fill"} <= set(r["region"])
    with pytest.raises(scan.ElementRefused):          # a bore isn't asked for as a shaft
        scan.element_fit(d, "Scan", "cylinder", at=(0, 4.0, 2.0), side="outside")
    with pytest.raises(scan.ElementRefused) as ex:     # the axis it found is named
        scan.element_fit(d, "Scan", "cylinder", at=(0, 4.0, 2.0), axis=(1, 0, 0))
    assert "axis found" in str(ex.value)
    with pytest.raises(scan.ElementRefused) as ex:
        scan.element_fit(d, "Scan", "cylinder", at=(0, 4.0, 2.0), radius={"min": 6})
    assert "4.0" in str(ex.value)


def test_sphere_cone_torus(tmp_path):
    d = cad_scan(tmp_path, lambda d: d.sphere("S", 12, center=(1, 2)), L=1.0, noise=0.005, name="sphere")
    r = scan.element_fit(d, "Scan", "sphere", at=(1, 2, 6), side="outside")
    assert np.allclose(r["element"]["center"], [1, 2, 0], atol=0.02)
    assert abs(r["element"]["radius"] - 6) < 0.02
    # a cone of radius 8 at Z = 0 to its apex at Z = 16
    V, F = tube(lambda T, H: 8 * (1 - (T + 8) / 16) + 0.05, L=16, nth=96, nt=40)
    V[:, 2] += 8
    dc = mesh_design(tmp_path, V, F, name="cone")
    r = scan.element_fit(dc, "Scan", "cone", at=(3.5, 0, 9))
    el = r["element"]
    assert abs(el["half_angle_deg"] - math.degrees(math.atan(0.5))) < 0.2
    assert np.allclose(el["apex"], [0, 0, 16.1], atol=0.15)
    dt = cad_scan(tmp_path, lambda d: d.torus("Ring", 20, 6), L=1.0, noise=0.0, name="torus")
    r = scan.element_fit(dt, "Scan", "torus", at=(13, 0, 0))
    el = r["element"]
    assert abs(el["radius"] - 10) < 0.1 and abs(el["minor_radius"] - 3) < 0.1
    assert abs(abs(el["axis"][2]) - 1) < 1e-3


def test_plane_warnings_two_surfaces_and_crown(tmp_path):
    d = mesh_design(tmp_path, *grid(lambda X, Y: 0 * X), noise=0.02, name="flat")
    r = scan.element_fit(d, "Scan", "plane", at=(-5, 0, 0), mark=True)
    assert "warning" not in r and abs(abs(r["element"]["normal"][2]) - 1) < 1e-3
    assert r["region"]["fill"] > 0.9 and len(scan.marks(d, "Scan")) == r["region"]["points"]
    # a 0.12 mm step under 0.03 of noise: the seed's own face, or a two-surfaces warning
    d = mesh_design(tmp_path, *grid(lambda X, Y: np.where(X > 3, 0.12, 0.0)), noise=0.03, name="step")
    r = scan.element_fit(d, "Scan", "plane", at=(-5, 0, 0))
    if r["region"]["box"]["max"][0] > 5:
        assert "second" in r["region"] and "two surfaces" in r["warning"]
    else:
        assert r["region"]["box"]["max"][0] < 4.5
    r = scan.element_fit(d, "Scan", "plane", at=[(-5, 0, 0), (10, 0, 0.12)])
    assert "another surface" in r["warning"] and r["seeds"][1].get("otherSurface")
    d = mesh_design(tmp_path, *grid(lambda X, Y: -0.002 * (X ** 2 + Y ** 2)), noise=0.01, name="dome")
    r = scan.element_fit(d, "Scan", "plane", at=(0, 0, 0))
    assert "crown" in r["warning"] and r["region"]["sagitta"] > 0.05


def test_wall_drafted_both_ways(tmp_path):
    d = mesh_design(tmp_path, *tube(lambda T, H: 5 + np.abs(T) * math.tan(math.radians(1.5))), noise=0.01)
    r = scan.element_fit(d, "Scan", "cylinder", at=(5.1, 0, -3), side="outside")
    sec = r["region"].get("second")
    assert sec and sec.get("double") and abs(sec["parting"]["at"]) < 2.0
    assert sec["leanDeg"][0] * sec["leanDeg"][1] < 0


def test_circle_point_marked_and_rim(tmp_path):
    d = mesh_design(tmp_path, *tube(lambda T, H: 3.0 + 0 * T, outward=True))
    r = scan.element_fit(d, "Scan", "circle", rim=1)
    assert abs(r["element"]["radius"] - 3.0) < 1e-3 and r["rim"]["points"] == 96
    r = scan.element_fit(d, "Scan", "circle", at=[(3, 0, 10), (0, 3, 10), (-3, 0, 10)], name="Mouth")
    assert abs(r["element"]["radius"] - 3.0) < 0.05 and r["element"]["name"] == "Mouth"
    r = scan.element_fit(d, "Scan", "point", at=(3, 0, 0))
    assert abs(r["element"]["center"][0] - 3) < 0.3
    r = scan.element_fit_marked(d, "Scan", "cylinder", box=((-5, -5, -5), (5, 5, 5)), normal={"dir": (1, 0, 0), "withinDeg": 60})
    assert abs(r["element"]["radius"] - 3.0) < 0.01 and r["took"] > 50
    scan.element_fit(d, "Scan", "cylinder", at=(3, 0, 0), mark=True, name="Wall")
    r = scan.element_fit_marked(d, "Scan", "cylinder", marked=True, sigma=0)
    assert abs(r["element"]["radius"] - 3.0) < 0.01


def test_closed_bore_and_orient(tmp_path):
    def cavity(d):
        d.plane("low", base="XY", offset=-15)
        d.plane("mid", base="XY", offset=-6)
        d.box("B", 30, 30, 30, plane="low")
        d.cylinder("C", 10, 12, plane="mid", op="cut")
    d = cad_scan(tmp_path, cavity, L=1.5, noise=0.0)
    r = scan.element_fit(d, "Scan", "cylinder", at=(5, 0, 0), side="inside", orient={"to": "XY", "relation": "normal"})
    assert abs(r["closed"]["from"]["at"] + 6) < 0.05 and abs(r["closed"]["to"]["at"] - 6) < 0.05
    el = r["element"]
    assert el["axis"] in ([0, 0, 1], [0, 0, -1]) and "measured_axis" in el
    assert el["oriented"]["offDeg"] < 0.5


def test_constructions_and_bookkeeping():
    d = cc.Design("construct", show=False)

    def make(*a, **k):
        return scan.element_construct(d, *a, **k)["element"]
    make("point", "point-coords", params=[0, 0, 0], name="A")
    make("point", "point-coords", params={"x": 10, "y": 0, "z": 0}, name="B")
    make("point", "point-coords", params=[0, 10, 0], name="Cp")
    assert np.allclose(make("point", "point-midpoint", refs=["A", "B"])["center"], [5, 0, 0])
    ln = make("line", "line-two-points", refs=["A", "B"], name="L")
    assert np.allclose(ln["axis"], [1, 0, 0]) and ln["length"] == 10
    pl = make("plane", "plane-three-points", refs=["A", "B", "Cp"], name="P0")
    assert np.allclose(pl["normal"], [0, 0, 1])
    make("plane", "plane-offset", refs=["P0"], params=[5], name="P5")
    mid = scan.element_construct(d, "plane", "plane-midplane", refs=["P0", "P5"])
    assert abs(mid["element"]["center"][2] - 2.5) < 1e-9 and mid["distance"] == 5
    make("plane", "plane-coords", params=[1, 0, 0, 3, 0, 0], name="X3")
    x = make("line", "line-plane-plane", refs=["X3", "XY"], name="Cross")
    assert abs(abs(x["axis"][1]) - 1) < 1e-9 and abs(x["center"][0] - 3) < 1e-9
    p = make("point", "point-line-plane", refs=["L", "X3"])
    assert np.allclose(p["center"], [3, 0, 0])
    make("circle", "circle-coords", params={"d": 6, "cx": 1, "cy": 2, "cz": 3}, name="Ci")
    C.put_element(d, {"name": "S", "kind": "sphere", "center": [0, 0, 0], "radius": 5.0})
    cs = make("circle", "circle-plane-sphere", refs=["S", "P0"])
    assert abs(cs["radius"] - 5) < 1e-9
    C.put_element(d, {"name": "Cyl", "kind": "cylinder", "center": [1, 1, 0], "axis": [0, 0, 1], "radius": 2.0})
    c2 = make("circle", "circle-plane-cylinder", refs=["Cyl", "P5"])
    assert np.allclose(c2["center"], [1, 1, 5]) and c2["radius"] == 2
    C.put_element(d, {"name": "Lean", "kind": "cylinder", "center": [0, 0, 0], "axis": [0, math.sin(0.2), math.cos(0.2)], "radius": 2.0})
    with pytest.raises(ValueError):
        make("circle", "circle-plane-cylinder", refs=["Lean", "P0"])
    scan.element_rename(d, "P0", "Floor")
    assert scan.element_get(d, "P5")["source"]["refs"] == ["Floor"]
    gone = scan.element_remove(d, "Floor")["removed"]
    assert "P5" in gone and "Floor" in gone
    assert any(r["name"] == "L" for r in scan.element_list(d))


def has_extras():
    """Does the native keep extras with a design (op design.extra)? An older build holds them for the session only."""
    try:
        cc.Design("probe", show=False)._op("design.extra", key="probe", value=1)
        return True
    except Exception:       # noqa: BLE001
        return False


@pytest.mark.skipif(not has_extras(), reason="this native has no op design.extra: elements are for the session")
def test_elements_are_kept_with_the_design(tmp_path):
    d = cc.Design("kept", show=False)
    d.box("B", 10, 10, 10)
    scan.element_construct(d, "plane", "plane-coords", params=[0, 0, 1, 0, 0, 7], name="Top")
    path = str(tmp_path / "kept.ccd")
    d.save(path)
    e = cc.open(path)
    assert scan.element_get(e, "Top")["center"] == [0, 0, 7]
    d.undo()                                    # the element was one undo step
    assert not scan.element_list(d)


def test_element_to_datum():
    d = cc.Design("datum", show=False)
    scan.element_construct(d, "plane", "plane-coords", params=[0, 0, 1, 0, 0, 7], name="Top")
    C.put_element(d, {"name": "Bore", "kind": "cylinder", "center": [5, 0, 0], "axis": [0, 0, 1], "radius": 2.0, "length": 8})
    assert scan.element_to_datum(d, "Top", "top")["kind"] == "plane"
    assert scan.element_to_datum(d, "Bore", "bore_axis")["kind"] == "axis"
    s = d.sketch("on_top", "top")
    s.circle((0, 0), d="4 mm")
    d.extrude("disc", s, 2)
    assert not d.errors, d.errors
    assert d.bodies[0]["bbox"][0][2] == pytest.approx(7, abs=1e-6)
    ax = [a for a in d.info()["axes"] if a["name"] == "bore_axis"][0]
    assert ax["origin"][0] == pytest.approx(5) and abs(ax["direction"][2]) == pytest.approx(1)


# --------------------------------------------------------------------------- alignment

def test_align_auto_datum_clear(tmp_path):
    T = rotation(20, -35, 50, (5, -7, 30))
    d = cad_scan(tmp_path, block, L=2.0, noise=0.0, transform=T)
    hole = T[:3, :3] @ np.array([14.0, 5, 7.5]) + T[:3, 3]
    scan.element_fit(d, "Scan", "cylinder", at=tuple(hole), side="inside", name="Hole")
    a = scan.align_auto(d, "Scan")
    assert a["moved"] == 1 and a["square"]["largest"]["tiltDeg"] < 0.5
    lo, hi = (np.array(x) for x in d.bodies[0]["bbox"])
    assert np.allclose(hi - lo, [60, 40, 15], atol=0.3) and abs(lo[2]) < 0.05
    h = scan.element_get(d, "Hole")
    assert abs(abs(h["axis"][2]) - 1) < 1e-3 and abs(abs(h["center"][0]) - 10) < 0.1
    # 3-2-1 on measured elements: the base down, an end face's normal on +x, the hole as the origin
    scan.element_fit(d, "Scan", "plane", at=(0, 15 * np.sign(h["center"][1] or 1), 0), name="Base")
    end_x = 30 * (1 if h["center"][0] > 0 else -1)
    scan.element_fit(d, "Scan", "plane", at=(end_x, 0, 7), name="End")
    r = scan.align_datum(d, "Scan", primary="Base", secondary="End", secondary_axis="x+", origin="Hole")
    assert r["origin"]["set"] == ["y"] and "note" in r["origin"]
    assert abs(scan.element_get(d, "End")["center"][0]) < 0.05
    assert np.allclose(scan.element_get(d, "End")["normal"], [1, 0, 0], atol=1e-3)
    assert abs(scan.element_get(d, "Base")["center"][2]) < 0.05
    assert abs(scan.element_get(d, "Hole")["center"][1]) < 1e-6
    r = scan.align_datum(d, "Scan", origin="Hole")
    assert np.allclose(r["origin"]["at"], 0, atol=1e-6)
    moves = [t for t in d.timeline() if t[1] == "move"]
    assert len(moves) == 1, "each alignment folds into the one move feature while it ends the timeline"
    scan.align_clear(d, "Scan")
    assert not [t for t in d.timeline() if t[1] == "move"]
    h = scan.element_get(d, "Hole")
    assert np.allclose(np.abs(h["axis"]), np.abs(T[:3, 2]), atol=1e-3)
    assert np.allclose(h["center"], T[:3, :3] @ np.array([10.0, 5, 7.5]) + T[:3, 3], atol=0.1)


def test_align_rotated_scan_and_undo(tmp_path):
    T = rotation(31, 12, -64, (5, -7, 11))
    d = cad_scan(tmp_path, block, L=2.0, noise=0.01, transform=T)
    r = scan.align_mesh(d, "Scan")
    lo, hi = (np.array(x) for x in d.bodies[0]["bbox"])
    assert np.allclose(np.sort(hi - lo), [15, 40, 60], atol=0.2)
    assert abs(lo[2]) < 0.1 and r["base_normal"] is not None
    d.undo()                                   # one undo step
    assert not [t for t in d.timeline() if t[1] == "move"]
    r = scan.align(d, "Scan", mirror=True)
    assert r["mirror"] is None or r["mirror"]["plane"] == "YZ"


def test_symmetry_plane_and_align_symmetry(tmp_path):
    def box(d):
        d.box("B", 30, 20, 10, center=(2.5, 0))
    c, s = math.cos(0.1), math.sin(0.1)
    rot = np.eye(4)
    rot[:3, :3] = [[c, -s, 0], [s, c, 0], [0, 0, 1]]
    d = cad_scan(tmp_path, box, L=1.5, noise=0.0, transform=rot)
    r = scan.element_construct(d, "plane", "plane-symmetry", mesh="Scan", seed="YZ")
    n = np.array(r["element"]["normal"])
    assert abs(abs(n @ [c, s, 0]) - 1) < 1e-3 and r["symmetry"]["rms"] < 0.1
    a = scan.align_symmetry(d, "Scan")
    assert a["plane"] in ("YZ", "XZ")
    el = scan.element_get(d, r["element"]["name"])
    k = {"YZ": 0, "XZ": 1}[a["plane"]]
    assert abs(abs(el["normal"][k]) - 1) < 1e-4 and abs(el["center"][k]) < 0.02


# --------------------------------------------------------------------------- the plan

def test_plan_set_tick_verdict(tmp_path):
    d = cad_scan(tmp_path, block, L=2.0, noise=0.01)
    regions = [{"name": "base", "function": "seats it", "route": "outline extruded", "at": [0, 0, 7]},
               {"name": "bore", "route": "hole", "at": {"min": [5, 0, 0], "max": [15, 10, 15]}, "inferred": True}]
    p = scan.plan_set(d, "plate", regions, tolerance=0.3)
    assert p["target"] == {"withinT": 90, "side": "scan", "tolerance": 0.3} and p["open"] == ["base", "bore"]
    assert p["mesh"] == d.body("Scan")["id"]
    with pytest.raises(ValueError):
        scan.plan_set(d, "blob", regions)
    with pytest.raises(ValueError):
        scan.plan_set(d, "plate", [{"name": "x", "colour": "red"}])
    with pytest.raises(ValueError):
        scan.plan_set(d, "plate", [{"name": "x", "at": [0, 0, 0], "inferred": True}])
    v = scan.plan_verdict(d)
    assert not v["met"] and "no comparison yet" in v["next"]
    s = d.sketch("sk", "XY")
    s.rect((-30, -20), (30, 20))
    d.extrude("Base", s, 15)
    assert scan.plan_tick(d, "base", feature="Base")["open"] == ["bore"]
    with pytest.raises(KeyError):
        scan.plan_tick(d, "base", feature="Nothing")
    v = scan.plan_verdict(d)
    assert not v["met"] and "bore" in v["next"] and v["got"] is not None
    t = d.sketch("hole", "XY")
    t.circle((10, 5), d="8 mm")
    d.extrude("Bore", t, 15, op="cut")
    scan.plan_tick(d, "bore", feature="Bore")
    v = scan.plan_verdict(d)
    assert v["got"] > 90 and v["met"], v
    assert v["regions"]["ticked"] == [{"name": "base", "feature": "Base"}, {"name": "bore", "feature": "Bore"}]
    # set again: the ticks stay; skipping says why
    scan.plan_set(d, "plate", regions + [{"name": "chamfer"}])
    r = scan.plan_tick(d, "chamfer", skip="not on the scan")
    assert r["open"] == []
    assert scan.plan_verdict(d, score={"withinT": 50, "T": 0.3})["met"] is False
    scan.plan_update(d, "bore", route="hole feature")
    assert [x for x in scan.plan_get(d)["regions"] if x["name"] == "bore"][0]["route"] == "hole feature"
    # kept with the design
    if has_extras():
        path = str(tmp_path / "planned.ccd")
        d.save(path)
        e = cc.open(path)
        assert scan.plan_get(e)["regions"][0]["ticked"] == "Base"


def test_plan_replace_a_failed_fillet(tmp_path):
    d = cc.Design("replace", show=False)
    s = d.sketch("sk", "XY")
    s.rect((-10, -10), (10, 10))
    d.extrude("E", s, 5)
    scan.plan_set(d, "machined", [{"name": "body"}])
    d.fillet("F", d.edges().parallel("Z"), "50 mm")       # far too big: fails
    assert d.timeline()[-1][2] == "error"
    scan.plan_get(d)
    scan.plan_verdict(d, score={"withinT": 99})
    d.delete("F")
    v = scan.plan_verdict(d, score={"withinT": 99})
    assert v["removed"] == ["F"]
    t2 = d.sketch("disc", "XY")
    t2.circle((0, 0), r="2 mm")
    d.extrude("Round", t2, 5, op="join")
    with pytest.raises(ValueError):
        scan.plan_replace(d, "F", by="Round", reason="drawn in the sketch")    # R2 is no R50
    d.fillet("F2", d.edges().parallel("Z"), "1 mm")
    r = scan.plan_replace(d, "F", by="F2", reason="a smaller round")
    assert r["unbuilt"] == []
    assert scan.plan_verdict(d, score={"withinT": 99})["removed"] == []


def test_tools_are_documented():
    for name in ("scan_qa", "element_fit", "align_auto", "align_datum", "plan_set", "plan_verdict", "find_holes"):
        assert name in scan.ANALYSIS_HELP and callable(getattr(scan, name))
    from cleancad import scan_analysis
    for name in scan_analysis.__all__:
        assert hasattr(scan, name), name


def test_align_on_its_mirror_plane(tmp_path):
    def bracket(d):            # symmetric about X = 0 (two lugs), not about Y = 0 (a step at the back)
        s = d.sketch("sk", "XY")
        s.rect((-25, -10), (25, 10))
        s.circle((-15, 0), d="6 mm")
        s.circle((15, 0), d="6 mm")
        d.extrude("E", s, 6)
        d.plane("top", base="XY", offset=6)
        t = d.sketch("back", "top")
        t.rect((-25, 4), (25, 10))
        d.extrude("B", t, 8, op="join")
    T = rotation(0, 0, 33, (4, -3, 0))
    d = cad_scan(tmp_path, bracket, L=1.5, noise=0.005, transform=T)
    r = scan.align(d, "Scan", mirror=True)
    assert r["mirror"] and r["mirror"]["plane"] == "YZ" and r["mirror"]["p90_mm"] < 0.5
    v, _ = scan.arrays(d, "Scan")
    assert abs(v[:, 0].max() + v[:, 0].min()) < 0.1          # centred on the mirror plane
    assert abs(v[:, 2].min()) < 0.05











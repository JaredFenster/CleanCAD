'CleanCAD regression coverage.'
import math
import os
import tempfile
import time

import numpy as np

from . import _scan_common as C
from ._scan_common import unit, perp, rnd, deg, mesh as _mesh

__all__ = []


def _public(fn):
    __all__.append(fn.__name__)
    return fn


class ElementRefused(ValueError):
    """A fit that found nothing as asked; .evidence holds what it saw."""

    def __init__(self, msg, evidence=None):
        super().__init__(msg)
        self.evidence = evidence or {}


__all__.append("ElementRefused")


def _all_bodies_mesh(d, exclude=()):
    """The design's solid / surface bodies (not meshes), as Mesh objects."""
    out = []
    for b in d.bodies:
        if b["id"] in exclude or b.get("kind") == "mesh":
            continue
        try:
            out.append(_mesh(d, b["id"]))
        except Exception:       # noqa: BLE001
            pass
    return out


# =========================================================================== sections (any plane)

def _section(m, origin, u, v):
    """Where the plane through origin spanned by u, v cuts the mesh: [(loop (k, 2) in (u, v), closed)], longest first."""
    n = np.cross(u, v)
    h = (m.V - origin) @ n
    s = h > 0
    F = m.F
    cut = (s[F[:, 0]] != s[F[:, 1]]) | (s[F[:, 1]] != s[F[:, 2]])
    T = F[cut]
    if not len(T):
        return []
    n = len(m.V)
    keys, cross = [], []
    for (i, j) in ((0, 1), (1, 2), (2, 0)):
        a, b = T[:, i], T[:, j]
        keys.append(np.minimum(a, b) * n + np.maximum(a, b))
        cross.append(s[a] != s[b])
    keys = np.stack(keys, 1)
    cross = np.stack(cross, 1)
    # each cut triangle crosses exactly two of its edges
    two = cross.sum(1) == 2
    keys, cross = keys[two], cross[two]
    first = np.argmax(cross, 1)
    second = 2 - np.argmax(cross[:, ::-1], 1)
    k0 = keys[np.arange(len(keys)), first]
    k1 = keys[np.arange(len(keys)), second]
    if not len(k0):
        return []
    allk = np.unique(np.r_[k0, k1])
    a, b = allk // n, allk % n
    ta = h[a] / (h[a] - h[b])
    Pw = m.V[a] + ta[:, None] * (m.V[b] - m.V[a]) - origin
    UV = dict(zip(allk.tolist(), np.c_[Pw @ u, Pw @ v].tolist()))

    def point(e):
        return UV[e]
    nb = {}
    for e0, e1 in zip(k0.tolist(), k1.tolist()):
        nb.setdefault(e0, []).append(e1)
        nb.setdefault(e1, []).append(e0)
    seen = set()
    loops = []
    for start in list(nb):
        if start in seen:
            continue
        # walk one way to an end (open) or back round (closed)
        chain = [start]
        seen.add(start)
        closed = False
        for direction in (0, 1):
            cur = start
            prev = None
            while True:
                nxt = [x for x in nb[cur] if x != prev and x not in seen]
                if not nxt:
                    if direction == 0 and len(chain) > 2 and start in nb[cur] and cur != start:
                        closed = True
                    break
                prev, cur = cur, nxt[0]
                seen.add(cur)
                if direction == 0:
                    chain.append(cur)
                else:
                    chain.insert(0, cur)
            if closed:
                break
        P = np.array([point(e) for e in chain])
        if closed:
            P = np.vstack([P, P[:1]])
        loops.append((P, closed))
    loops.sort(key=lambda L: -len(L[0]))
    return loops


def _loop_area(L):
    x, y = L[:, 0], L[:, 1]
    return 0.5 * float(np.dot(x[:-1], y[1:]) - np.dot(y[:-1], x[1:]))


def _in_loop(pts, L):
    """Even-odd: which of the 2D points lie inside the closed polyline L."""
    pts = np.atleast_2d(pts)
    x, y = pts[:, 0][:, None], pts[:, 1][:, None]
    A, B = L[:-1], L[1:]
    cond = (A[:, 1] > y) != (B[:, 1] > y)
    with np.errstate(divide="ignore", invalid="ignore"):
        xs = A[:, 0] + (y - A[:, 1]) * (B[:, 0] - A[:, 0]) / (B[:, 1] - A[:, 1])
    return (np.sum(cond & (x < xs), axis=1) % 2) == 1


def _section_area(loops):
    """The material's area in a slice: each closed loop's area, less where it's a hole (inside an odd number of others)."""
    closed = [L for L, c in loops if c and len(L) > 3]
    areas = [abs(_loop_area(L)) for L in closed]
    order = np.argsort(areas)[::-1]
    big = [closed[i] for i in order[:40]]       # a slice through a noisy face has hundreds of crumbs: nest in the largest only
    total = 0.0
    for i in order:
        L = closed[i]
        depth = sum(1 for L2 in big if L2 is not L and abs(_loop_area(L2)) > areas[i] and _in_loop(L[:1], L2)[0])
        total += areas[i] * (-1 if depth % 2 else 1)
    return total


def _axis_plane(axis):
    k = "XYZ".index(axis.upper())
    a = np.eye(3)[k]
    u, v = np.eye(3)[(k + 1) % 3], np.eye(3)[(k + 2) % 3]
    return k, a, u, v


# =========================================================================== looking at it

@_public
def inspect(d, body):
    'CleanCAD inspect.'
    from . import scan as S
    info = d.mesh_info(body)
    m = _mesh(d, body)
    n = S.noise(d, body)
    E, cnt = m.edges
    lo, hi = m.bounds
    size = hi - lo
    diag = float(np.linalg.norm(size))
    units = ("looks like metres (x1000 for mm)" if diag < 2 else "looks like inches? (x25.4 for mm)" if diag < 15 else
             "plausible mm" if diag < 3000 else "huge: check units")
    lab = C.components(len(m.V), E[:, 0], E[:, 1])
    tl = lab[m.F[:, 0]]
    _, piece_sizes = np.unique(tl, return_counts=True)
    P, _ = m.samples(20000)
    c, axes, sd = C.pca(P)
    out = {"triangles": info["triangles"], "size": size.tolist(), "closed": info["closed"], "holes": info["holes"],
           "components": info["components"], "noise": n, "planes": S.planes(d, body)[:12], "tolerance": max(0.1, 3 * n["median"]),
           "vertices": int(len(m.V)), "bbox_min": rnd(lo, 3), "bbox_max": rnd(hi, 3), "units": units,
           "area_mm2": round(float(m.tri_areas.sum()), 1), "open_edges": int((cnt == 1).sum()), "nonmanifold_edges": int((cnt > 2).sum()),
           "watertight": bool((cnt == 2).all()), "pieces": int(len(piece_sizes)),
           "piece_triangles": sorted(piece_sizes.tolist(), reverse=True)[:6], "centroid": rnd(c, 3),
           "principal_axes": rnd(axes, 4), "principal_extent_sd": rnd(sd, 3), "median_edge_mm": round(m.median_edge, 3)}
    if out["watertight"]:
        A, B, Cc = (m.V[m.F[:, i]] for i in range(3))
        out["volume_mm3"] = round(abs(float(np.einsum("ij,ij->i", A, np.cross(B, Cc)).sum() / 6)), 1)
    return out


inspect_mesh = inspect
__all__.append("inspect_mesh")


@_public
def noise_level(d, mesh):
    """(median, p90) rms of small plane fits over the scan (each vertex's 2-ring), mm: sigma_scan. Near 0: a CAD tessellation."""
    m = _mesh(d, mesh)
    return m.noise, m.noise_p90


def _rim_circle(m, L, noise):
    P = m.V[L]
    if len(P) < 6:
        return None
    c, n, flat = C.plane_fit(P)
    u, v = perp(n)
    Q = np.c_[(P - c) @ u, (P - c) @ v]
    cen, r, rms, mx = C.circle2(Q)
    if r <= 0 or rms > max(2.5 * noise, 0.03 * r, 0.02) or flat > max(3 * noise, 0.05 * r):
        return None
    Cw = c + cen[0] * u + cen[1] * v
    if n @ m.vn[L].mean(0) < 0:
        n = -n
    return {"center": rnd(Cw, 3), "axis": rnd(n, 4), "radius": rnd(r, 3), "rms": rnd(rms, 4)}


@_public
def rims(d, mesh, listed=None):
    """The scan's open rims, longest first: [{"rim" (its number, 1 the longest), "length", "center", "size", "points", "circle"?
    {center, axis, radius, rms} where it's round}]. listed: how many (all)."""
    m = _mesh(d, mesh)
    out = []
    for i, (L, ln) in enumerate(m.rims[:listed]):
        P = m.V[L]
        e = {"rim": i + 1, "length": rnd(ln, 2), "center": rnd(P.mean(0), 3), "size": rnd(P.max(0) - P.min(0), 2), "points": int(len(L))}
        circ = _rim_circle(m, L, m.noise)
        if circ:
            e["circle"] = circ
        out.append(e)
    return out


def _raster(U, Vv, H, F, u0, v0, cell, cols, rows, chunk=3_000_000):
    """Every crossing of rays square to the (u, v) grid with the triangles: (cell index r * cols + c, height h, triangle). Ray centres
    are nudged a little so none runs exactly along a shared edge."""
    e1, e2 = 1.3711e-4 * cell, 2.7183e-4 * cell
    tris = np.arange(len(F))
    TU, TV, TH = U[F], Vv[F], H[F]
    ilo = np.maximum(np.ceil((TU.min(1) - u0 - e1) / cell - 0.5).astype(np.int64), 0)
    ihi = np.minimum(np.floor((TU.max(1) - u0 - e1) / cell - 0.5).astype(np.int64), cols - 1)
    jlo = np.maximum(np.ceil((TV.min(1) - v0 - e2) / cell - 0.5).astype(np.int64), 0)
    jhi = np.minimum(np.floor((TV.max(1) - v0 - e2) / cell - 0.5).astype(np.int64), rows - 1)
    ni, nj = ihi - ilo + 1, jhi - jlo + 1
    cnt = np.where((ni > 0) & (nj > 0), ni * nj, 0)
    keep = np.flatnonzero(cnt)
    out_c, out_h, out_t = [], [], []
    csum = np.cumsum(cnt[keep])
    start = 0
    while start < len(keep):
        base = csum[start - 1] if start else 0
        stop = max(int(np.searchsorted(csum, base + chunk, side="right")), start + 1)
        sel = keep[start:stop]
        start = stop
        c = cnt[sel]
        tot = int(c.sum())
        rep = np.repeat(np.arange(len(sel)), c)
        off = np.arange(tot) - np.repeat(np.cumsum(c) - c, c)
        s = sel[rep]
        i = ilo[s] + off // nj[s]
        j = jlo[s] + off % nj[s]
        pu = u0 + (i + 0.5) * cell + e1
        pv = v0 + (j + 0.5) * cell + e2
        au, bu, cu = TU[s, 0], TU[s, 1], TU[s, 2]
        av, bv, cv = TV[s, 0], TV[s, 1], TV[s, 2]
        den = (bv - cv) * (au - cu) + (cu - bu) * (av - cv)
        ok = np.abs(den) > 1e-18
        den = np.where(ok, den, 1.0)
        l1 = ((bv - cv) * (pu - cu) + (cu - bu) * (pv - cv)) / den
        l2 = ((cv - av) * (pu - cu) + (au - cu) * (pv - cv)) / den
        l3 = 1 - l1 - l2
        ins = ok & (l1 >= 0) & (l2 >= 0) & (l3 >= 0)
        h = l1 * TH[s, 0] + l2 * TH[s, 1] + l3 * TH[s, 2]
        out_c.append((j * cols + i)[ins])
        out_h.append(h[ins])
        out_t.append(tris[s[ins]])
    if not out_c:
        z = np.zeros(0, np.int64)
        return z, np.zeros(0), z
    return np.concatenate(out_c), np.concatenate(out_h), np.concatenate(out_t)


def _aligned(d, mid):
    return bool((C.extra_get(d, ALIGN, {}) or {}).get(mid, {}).get("features"))


def _default_axis(d, m):
    if _aligned(d, m.name):
        return np.array([0, 0, 1.0]), "z (aligned)"
    N, a = m.tri_normals, m.tri_areas
    share = [(a * (np.abs(N[:, k]) > 0.94)).sum() for k in range(3)]
    k = int(np.argmax(share))
    return np.eye(3)[k], "xyz"[k] + " (most surface faces it)"


def _thickness(d, m, axis, noise):
    if axis is None:
        a, label = _default_axis(d, m)
    elif isinstance(axis, str):
        a, label = np.eye(3)["xyz".index(axis.lower())], axis.lower()
    else:
        a = unit(axis)
        label = rnd(a, 4)
    k = int(np.argmax(np.abs(a)))
    if abs(a[k]) > 0.99:
        u, v = np.eye(3)[[(1, 2), (0, 2), (0, 1)][k][0]], np.eye(3)[[(1, 2), (0, 2), (0, 1)][k][1]]
    else:
        u, v = perp(a)
    U, V, H = m.V @ u, m.V @ v, m.V @ a
    wu, wv = U.max() - U.min(), V.max() - V.min()
    cell = max(math.sqrt(max(wu * wv, 1e-12) / 6000), 1e-3)
    cols, rows = int(math.ceil(wu / cell)) + 1, int(math.ceil(wv / cell)) + 1
    u0, v0 = U.min() - cell / 2, V.min() - cell / 2
    ci, h, _ = _raster(U, V, H, m.F, u0, v0, cell, cols, rows)
    if len(ci) == 0:
        return {"axis": label, "cells": 0}
    order = np.lexsort((h, ci))
    ci, h = ci[order], h[order]
    first = np.r_[True, ci[1:] != ci[:-1]]
    idx = np.flatnonzero(first)
    has2 = np.r_[idx[1:] - idx[:-1], len(ci) - idx[-1]] >= 2
    i0 = idx[has2]
    cells = ci[i0]
    bot, top = h[i0], h[i0 + 1]
    t = top - bot
    out = {"axis": label, "direction": rnd(a, 4), "cells": int(len(t)), "cell": rnd(cell, 2)}
    if len(t) < 10:
        return out
    p5, p50, p95 = np.percentile(t, [5, 50, 95])
    out.update(p5=rnd(p5, 3), p50=rnd(p50, 3), p95=rnd(p95, 3))
    band = max(0.1 * p50, 3 * noise, 0.05)
    sel = np.abs(t - p50) <= band
    cu = u0 + (cells % cols + 0.5) * cell
    cv = v0 + (cells // cols + 0.5) * cell
    if sel.sum() < 12:
        return out
    X = np.c_[np.ones(sel.sum()), cu[sel], cv[sel]]

    def robust(y):
        keep = np.ones(len(y), bool)
        co = np.zeros(3)
        for _ in range(3):
            co = np.linalg.lstsq(X[keep], y[keep], rcond=None)[0]
            res = y - X @ co
            s = max(np.sqrt(np.mean(res[keep] ** 2)), 1e-6)
            keep = np.abs(res) < 3 * s
        return co
    cb, ct = robust(bot[sel]), robust(top[sel])

    def tilt(co):
        return math.degrees(math.atan(math.hypot(co[1], co[2])))
    nb = unit([-cb[1], -cb[2], 1])
    nt = unit([-ct[1], -ct[2], 1])
    out["usualCells"] = int(sel.sum())
    out["tiltDeg"] = rnd(math.degrees(math.acos(min(1.0, abs(nb @ nt)))), 3)
    g = np.array([ct[1] - cb[1], ct[2] - cb[2]])
    gn = float(np.linalg.norm(g))
    if gn > 1e-9:
        dirw = unit(g[0] * u + g[1] * v)
        proj = cu[sel] * g[0] / gn + cv[sel] * g[1] / gn
        run = float(proj.max() - proj.min())
        out["thickensToward"] = rnd(dirw, 3)
        out["run"] = rnd(run, 1)
        out["over"] = rnd(gn * run, 3)
    out["faces"] = {"bottomDeg": rnd(tilt(cb), 3), "topDeg": rnd(tilt(ct), 3)}
    if sel.mean() < 0.3:
        out["note"] = ("thickness along %s varies (only %.0f%% of cells near the usual %.2f mm): not a plate along this axis"
                       % (label, 100 * sel.mean(), p50))
    return out


@_public
def scan_qa(d, mesh, axis=None, rims_listed=6, circles_listed=10):
    """Check a scan before modelling: open rims, noise (sigma_scan), thickness along an axis, and plain notes on what looks wrong.
    rims: count, totalLength, the longest few (rim, length, center, size, points, circle where round) and circles (more round rims:
    holes the scanner didn't see into). noise: median / p90 rms of small plane fits, mm (near 0: a CAD tessellation). thickness: rays
    along `axis` ('x' | 'y' | 'z' or a vector; default z once aligned, else the world axis most of the surface faces): p5 / p50 / p95
    of the first wall, and on the cells near the usual thickness tiltDeg between its faces (past ~0.3 deg on faces the part has
    parallel: the scan or its alignment), thickensToward, run, over, faces {topDeg, bottomDeg}. T = max(process tolerance, 3 sigma)."""
    m = _mesh(d, mesh)
    diag = m.diag
    med, p90 = m.noise, m.noise_p90
    notes = []
    rl = m.rims
    total = float(sum(L for _, L in rl))
    listed, circles = [], []
    for i, (L, ln) in enumerate(rl):
        circ = _rim_circle(m, L, med) if len(circles) < circles_listed or i < rims_listed else None
        if i < rims_listed:
            P = m.V[L]
            e = {"rim": i + 1, "length": rnd(ln, 2), "center": rnd(P.mean(0), 3), "size": rnd(P.max(0) - P.min(0), 2), "points": int(len(L))}
            if circ:
                e["circle"] = circ
            listed.append(e)
        elif circ and len(circles) < circles_listed:
            circles.append(dict(rim=i + 1, **circ))
    rim_out = {"count": len(rl), "totalLength": rnd(total, 1), "longest": listed}
    if circles:
        rim_out["circles"] = circles
    thick = _thickness(d, m, axis, med)
    if not rl:
        if med > 0.004:
            notes.append("closed skin, no open rims: a scanned skin with no rims is a wrap that bridged any hole it did not see "
                         "through - read holes from both ends (scan_heightmap from +axis and -axis)")
    elif rl[0][1] < 0.03 * diag:
        notes.append("only pinholes (longest rim %.1f mm): the wrap bridged the openings it did not see through; small rims are "
                     "scan gaps, not features" % rl[0][1])
    else:
        nround = sum(1 for e in listed if "circle" in e) + len(circles)
        notes.append("%d open rim(s), %.0f mm in all; %d round (holes not seen into?)" % (len(rl), total, nround))
    if med < 0.003:
        notes.append("noise near 0 (%.4f mm): a CAD tessellation, not a scan" % med)
    elif p90 > 4 * med:
        notes.append("noise uneven: p90 %.3f mm is %.1fx the median - some areas (edges, rough patches) are much rougher; trust "
                     "nothing finer than ~3 sigma" % (p90, p90 / med))
    _, cnt = m.edges
    if (cnt > 2).any():
        notes.append("%d non-manifold edges" % int((cnt > 2).sum()))
    if m.pieces > 1:
        notes.append("%d separate pieces (shells or floating bits)" % m.pieces)
    if thick and thick.get("tiltDeg") is not None and thick["tiltDeg"] > 0.3:
        notes.append("the main faces along %s are %.2f deg out of parallel (thickens toward %s): on a machined or moulded part "
                     "that is the scan or its alignment, not the part - say so before modelling"
                     % (thick["axis"], thick["tiltDeg"], thick.get("thickensToward")))
    if thick and thick.get("note"):
        notes.append(thick.pop("note"))
    return {"mesh": m.name, "vertices": int(len(m.V)), "triangles": int(len(m.F)), "rims": rim_out,
            "noise": {"median": rnd(med, 4), "p90": rnd(p90, 4)}, "thickness": thick, "notes": notes,
            "tolerance": rnd(max(0.1, 3 * med), 4)}


# =========================================================================== points

@_public
def scan_nearest(d, mesh, at):
    """Where a place lands on the scan: at = {"point": [x, y, z]} (the nearest vertex), {"vertex": i} or a bare point. Returns vertex,
    point, normal (outward), a triangle it's a corner of, distance from the point asked about, and the nearest surface point
    (surface, surfaceDistance signed, + outside): check a point lies on the surface before fitting there."""
    m = _mesh(d, mesh)
    if isinstance(at, dict) and "vertex" in at:
        vi = int(at["vertex"])
        if not 0 <= vi < len(m.V):
            raise ValueError("vertex %d: the scan has %d" % (vi, len(m.V)))
        p = m.V[vi]
    else:
        p = np.asarray(at["point"] if isinstance(at, dict) else at, float)
        vi, _ = m.nearest_vertex(p)
    hit = np.flatnonzero((m.F == vi).any(1))
    out = {"vertex": vi, "point": rnd(m.V[vi], 4), "normal": rnd(m.vn[vi], 4), "triangle": int(hit[0]) if len(hit) else None,
           "distance": rnd(np.linalg.norm(m.V[vi] - p), 4)}
    Q, _, sd = m.closest(p)
    out["surface"] = rnd(Q, 4)
    out["surfaceDistance"] = rnd(sd, 4)
    return out


@_public
def scan_query(d, mesh, box=None, near=None, normal=None, limit=1000, mark=False, fields=None):
    """The scan's vertices in a box ({"min", "max"}) or a ball (near={"at", "radius"}), optionally only those facing normal={"dir",
    "withinDeg" (30)}. Returns matched, step (every k-th returned, at most limit), the box round them, centroid, meanNormal and per
    fields: 'count' (numbers only; the default with mark), 'ids', 'all' (+ points and normals; the default). mark=True marks every
    matching vertex (for element_fit_marked(marked=True))."""
    m = _mesh(d, mesh)
    vn = m.vn
    if near is not None:
        idx = np.flatnonzero(np.linalg.norm(m.V - np.asarray(near["at"], float), axis=1) <= float(near["radius"]))
    elif box is not None:
        idx = np.flatnonzero(C.in_box(m.V, C.box(box)))
    else:
        idx = np.arange(len(m.V))
    nf = C.normal_filter(normal)
    if nf is not None and len(idx):
        dd, dg = nf
        idx = idx[vn[idx] @ dd >= math.cos(math.radians(dg))]
    fields = fields or ("count" if mark else "all")
    limit = int(min(max(limit, 1), 20000))
    out = {"matched": int(len(idx))}
    if mark:
        out["marked"] = C.set_marks(d, m.name, idx)
    if len(idx) == 0:
        return out
    P = m.V[idx]
    out["box"] = {"min": rnd(P.min(0), 3), "max": rnd(P.max(0), 3)}
    out["centroid"] = rnd(P.mean(0), 3)
    mn = vn[idx].sum(0)
    out["meanNormal"] = rnd(mn / max(np.linalg.norm(mn), 1e-300), 4)
    step = max(1, int(math.ceil(len(idx) / limit)))
    out["step"] = step
    if fields in ("ids", "all"):
        sub = idx[::step]
        out["returned"] = int(len(sub))
        out["ids"] = sub.tolist()
        if fields == "all":
            out["points"] = rnd(m.V[sub], 3)
            out["normals"] = rnd(vn[sub], 4)
    return out


# =========================================================================== planes, symmetry, holes

@_public
def find_planes(d, mesh, angle_tol=3.0, dist_tol=None, min_area=None, max_planes=12, min_triangles=8, show=False):
    """Flat regions of a mesh (neighbouring triangles within angle_tol, then a least-squares plane per region), largest first:
    "axis" / "at" when the normal is within 8 deg of a world axis (axis '-X', at -22.4: the face sits at x = -22.4), normal (out of
    the material), d (n.x = d), area, centroid, extent along the plane, rms_mm, triangles. show=True calls each out in the view."""
    m = _mesh(d, mesh)
    A, Cn = m.tri_areas, m.centroids
    # A scan's triangle normals scatter by its noise; its smoothed normals (creases kept) don't, so the regions don't break up.
    # Neighbours join when their own normals agree, or (a noisy scan) their smoothed ones do and their own are near.
    N = m.tri_normals
    SN = m.smooth_normals[0][m.F].sum(1)
    SN = SN / np.maximum(np.linalg.norm(SN, axis=1), 1e-300)[:, None]
    diag = m.diag
    dist_tol = dist_tol or max(0.05, diag * 2e-4)
    min_area = min_area or (diag * 0.03) ** 2
    # triangles sharing an edge
    F = m.F
    E = np.r_[F[:, [0, 1]], F[:, [1, 2]], F[:, [2, 0]]]
    E.sort(1)
    tri = np.tile(np.arange(len(F)), 3)
    order = np.lexsort((E[:, 1], E[:, 0]))
    Es, ts = E[order], tri[order]
    same = np.all(Es[1:] == Es[:-1], axis=1)
    adj = np.c_[ts[:-1][same], ts[1:][same]]
    raw = (N[adj[:, 0]] * N[adj[:, 1]]).sum(1)
    smooth = (SN[adj[:, 0]] * SN[adj[:, 1]]).sum(1)
    ok = (raw > math.cos(math.radians(angle_tol))) | ((smooth > math.cos(math.radians(angle_tol))) & (raw > math.cos(math.radians(4 * angle_tol))))
    a = adj[ok]
    lab = C.components(len(F), a[:, 0], a[:, 1])
    lab, ncomp = C.relabel(lab)
    area_by = np.bincount(lab, weights=A, minlength=ncomp)
    planes = []
    for r in np.argsort(area_by)[::-1]:
        if area_by[r] < min_area or len(planes) >= max_planes:
            break
        idx = np.flatnonzero(lab == r)
        if len(idx) < min_triangles:      # a few huge triangles: a scanner's hole fill
            continue
        w = A[idx]
        c = (Cn[idx] * w[:, None]).sum(0) / w.sum()
        n = unit((N[idx] * w[:, None]).sum(0))
        pts = m.V[np.unique(F[idx])]
        _, ax, _ = C.pca(pts)
        n2 = ax[2] if ax[2] @ n > 0 else -ax[2]
        dev = (pts - c) @ n2
        if np.sqrt(np.mean(dev ** 2)) > 3 * dist_tol:
            continue
        u = ax[0]
        v = np.cross(n2, u)
        uv = np.c_[(pts - c) @ u, (pts - c) @ v]
        k = int(np.argmax(np.abs(n2)))
        info = {}
        if abs(n2[k]) > 0.99:
            info = {"axis": ("+" if n2[k] > 0 else "-") + "XYZ"[k], "at": round(float(c[k]), 3)}
        planes.append(dict(info, normal=rnd(n2, 5), d=round(float(c @ n2), 4), area=round(float(w.sum()), 2), centroid=rnd(c, 3),
                           extent=rnd(uv.max(0) - uv.min(0), 2), rms_mm=round(float(np.sqrt(np.mean(dev ** 2))), 4), triangles=int(len(idx))))
    if show:
        from . import view
        for i, p in enumerate(planes):
            view.annotate(d, p["centroid"], "plane %d" % (i + 1), color="#1971c2")
    return planes


def _sym_dist(S, n, dd, grid, reach=None):
    R = S - 2 * ((S @ n) - dd)[:, None] * n
    dist, _ = grid.nearest(R, reach)
    return dist


@_public
def symmetry_planes(d, mesh, candidates=None, refine=True):
    'CleanCAD symmetry planes.'
    m = _mesh(d, mesh)
    P, T = m.samples(60000)
    NP = m.tri_normals[T]
    grid = C.Grid(P)
    rng = np.random.default_rng(0)
    S = P[rng.choice(len(P), min(len(P), 3000), replace=False)]
    c, axes, _ = C.pca(S)
    cands = [unit(a) for a in (candidates or list(axes))]
    out = []
    for n0 in cands:
        d0 = float(c @ n0)
        if refine:
            # point-to-plane ICP of the mirror image (normal and offset), robust
            n, dd, _ = _mirror_icp(S, P, NP, grid, n0, d0, 15, 0.1 * m.diag)
            if not np.all(np.isfinite(n)):
                n, dd = n0, d0
        else:
            n, dd = n0, d0
        dist = _sym_dist(S, n, dd, grid)
        k = int(np.argmax(np.abs(n)))
        if n[k] < 0:
            n, dd = -n, -dd
        out.append({"normal": rnd(n, 5), "d": round(float(dd), 4), "rms_mm": round(float(np.sqrt(np.mean(dist ** 2))), 4),
                    "p90_mm": round(float(np.percentile(dist, 90)), 4)})
    return sorted(out, key=lambda r: r["p90_mm"])


@_public
def find_holes(d, mesh, axis="Z", n=24, max_d=None, tol=None, show=False):
    """Round holes and bosses along a world axis: sections at n levels, circle fits on the loops, grouped across levels:
    [{"kind": "hole" | "boss", "center" (the two coordinates across the axis, center_axes names them), "d", "from", "to" (along
    the axis), "levels", "rms_mm"}], larger first. show=True calls each out in the view."""
    m = _mesh(d, mesh)
    k, a, u, v = _axis_plane(axis)
    lo, hi = m.bounds[0][k], m.bounds[1][k]
    diag = m.diag
    max_d = max_d or diag
    tol = tol or max(0.05, diag * 3e-4) * 4
    found = []
    for h in np.linspace(lo, hi, n + 2)[1:-1]:
        loops = [L for L, closed in _section(m, a * h, u, v) if closed]
        for L in loops:
            Q = L[:-1]
            if len(Q) < 8:
                continue
            A_ = np.c_[2 * Q, np.ones(len(Q))]
            sol = np.linalg.lstsq(A_, (Q ** 2).sum(1), rcond=None)[0]
            r = math.sqrt(max(sol[2] + sol[0] ** 2 + sol[1] ** 2, 0))
            if not 0 < 2 * r <= max_d:
                continue
            res = np.abs(np.linalg.norm(Q - sol[:2], axis=1) - r)
            if np.sqrt(np.mean(res ** 2)) > tol:
                continue
            depth = sum(1 for L2, _ in [(x, 1) for x in loops] if L2 is not L and _in_loop(Q[:1], L2)[0])
            found.append((h, sol[0], sol[1], 2 * r, float(np.sqrt(np.mean(res ** 2))), "hole" if depth % 2 else "boss"))
    groups = []
    for h, cu, cv, dd, rms, kind in found:
        for g in groups:
            if g["kind"] == kind and math.hypot(g["cu"] - cu, g["cv"] - cv) < tol * 3 + 0.02 * dd and abs(g["d"] - dd) < 0.05 * dd + tol:
                g["levels"].append(h)
                g["ds"].append(dd)
                g["rms"].append(rms)
                break
        else:
            groups.append({"cu": cu, "cv": cv, "d": dd, "kind": kind, "levels": [h], "ds": [dd], "rms": [rms]})
    step = (hi - lo) / (n + 1)
    out = []
    for g in groups:
        out.append({"kind": g["kind"], "center": [round(float(g["cu"]), 3), round(float(g["cv"]), 3)],
                    "center_axes": ["XYZ"[(k + 1) % 3], "XYZ"[(k + 2) % 3]], "d": round(float(np.median(g["ds"])), 3),
                    "from": round(float(min(g["levels"]) - step / 2), 2), "to": round(float(max(g["levels"]) + step / 2), 2),
                    "levels": len(g["levels"]), "rms_mm": round(float(np.mean(g["rms"])), 4)})
    out.sort(key=lambda h: -h["d"])
    if show:
        from . import view
        for h in out:
            p0 = h["center"][0] * u + h["center"][1] * v + a * (h["from"] + h["to"]) / 2
            view.annotate(d, p0, "%s %.2f" % (h["kind"], h["d"]), color="#2f9e44")
    return out


# =========================================================================== sections

@_public
def slice_stats(d, mesh, axis="Z", n=30, quiet=False):
    """Numbers per level along a world axis: (level, section area, size across in the next two axes, loop count). Where the area
    jumps are junctions; steps, tapers and necks show without a picture. Printed as a table unless quiet; returned as rows."""
    m = _mesh(d, mesh)
    k, a, u, v = _axis_plane(axis)
    lo, hi = m.bounds[0][k], m.bounds[1][k]
    rows = []
    for h in np.linspace(lo, hi, n + 2)[1:-1]:
        loops = _section(m, a * h, u, v)
        if not loops:
            rows.append((round(float(h), 2), 0.0, 0.0, 0.0, 0))
            continue
        P = np.concatenate([L for L, _ in loops])
        area = _section_area(loops)
        w = P.max(0) - P.min(0)
        rows.append((round(float(h), 2), round(float(area), 1), round(float(w[0]), 2), round(float(w[1]), 2), len(loops)))
    if not quiet:
        print("%8s %10s %8s %8s %5s" % (axis.upper(), "area", "XYZ"[(k + 1) % 3] + "-size", "XYZ"[(k + 2) % 3] + "-size", "loops"))
        for r in rows:
            print("%8.2f %10.1f %8.2f %8.2f %5d" % r)
    return rows


def _plane_frame(d, plane, offset=0.0):
    o, n, u = C.get_plane(d, plane)
    if u is None or abs(unit(u) @ n) > 0.999:
        u = np.eye(3)[0] if abs(n[0]) < 0.9 else np.eye(3)[1]
    u = unit(u - (u @ n) * n)
    v = np.cross(n, u)
    return o + n * float(offset), u, v, n


@_public
def section_points(d, mesh, plane, box=None, loop=None, offset=0.0):
    """Points (k, 2) of a slice of the scan in the plane's (u, v) mm (XY / YZ / XZ, a plane element, a construction plane, {origin,
    normal, u?}; offset along its normal), optionally only those in box=((umin, vmin), (umax, vmax)) - the top curve of a dome - for
    fit_primitive or your own fits. loop: keep one loop (index, longest first)."""
    m = _mesh(d, mesh)
    o, u, v, _ = _plane_frame(d, plane, offset)
    loops = [L for L, _ in _section(m, o, u, v)]
    if loop is not None:
        loops = [loops[loop]]
    P = np.concatenate(loops) if loops else np.zeros((0, 2))
    if box is not None:
        lo, hi = np.asarray(box[0], float), np.asarray(box[1], float)
        P = P[np.all((P >= lo) & (P <= hi), axis=1)]
    return P


def _fit_ellipse(P):
    """Fitzgibbon's direct least squares ellipse: (centre, a, b, angle_deg)."""
    x, y = P[:, 0] - P[:, 0].mean(), P[:, 1] - P[:, 1].mean()
    D1 = np.c_[x * x, x * y, y * y]
    D2 = np.c_[x, y, np.ones_like(x)]
    S1, S2, S3 = D1.T @ D1, D1.T @ D2, D2.T @ D2
    T = -np.linalg.solve(S3, S2.T)
    M = S1 + S2 @ T
    M = np.array([M[2] / 2, -M[1], M[0] / 2])
    w, vec = np.linalg.eig(M)
    vec = vec.real
    cond = 4 * vec[0] * vec[2] - vec[1] ** 2
    a1 = vec[:, int(np.argmax(cond))]
    A, B, Cc = a1
    Dd, E, Fc = T @ a1
    den = B * B - 4 * A * Cc
    cx = (2 * Cc * Dd - B * E) / den
    cy = (2 * A * E - B * Dd) / den
    num = 2 * (A * E * E + Cc * Dd * Dd - B * Dd * E + den * Fc)
    s = math.sqrt((A - Cc) ** 2 + B * B)
    aa = -math.sqrt(abs(num * (A + Cc + s))) / den
    bb = -math.sqrt(abs(num * (A + Cc - s))) / den
    ang = 0.5 * math.atan2(-B, Cc - A)
    a_, b_ = abs(aa), abs(bb)
    if b_ > a_:
        a_, b_, ang = b_, a_, ang + math.pi / 2
    return np.array([cx + P[:, 0].mean(), cy + P[:, 1].mean()]), a_, b_, math.degrees(ang) % 180


def _ellipse_residual(P, c, a, b, ang_deg, n=720):
    t = np.linspace(0, 2 * math.pi, n, endpoint=False)
    ca, sa = math.cos(math.radians(ang_deg)), math.sin(math.radians(ang_deg))
    E = np.c_[a * np.cos(t), b * np.sin(t)] @ np.array([[ca, sa], [-sa, ca]]) + c
    g = C.Grid(np.c_[E, np.zeros(len(E))], cell=max(a, b) / 40)
    dist, _ = g.nearest(np.c_[P, np.zeros(len(P))])
    return dist


@_public
def fit_primitive(points, kind="circle"):
    """One primitive through 2D points: 'line' -> {point, direction, angle_deg}, 'circle' (an arc too) -> {center, r}, 'ellipse' ->
    {center, a, b, angle_deg}; with residuals (median / p90 / max mm, n). For measuring the scan to draw clean sketches by hand."""
    P = np.asarray(points, float)
    if kind == "line":
        c = P.mean(0)
        w, v = np.linalg.eigh(np.cov((P - c).T))
        dvec = v[:, 1]
        res = np.abs((P - c) @ v[:, 0])
        out = {"point": rnd(c, 4), "direction": rnd(dvec, 5), "angle_deg": round(math.degrees(math.atan2(dvec[1], dvec[0])) % 180, 3)}
    elif kind == "circle":
        c, r, _, _ = C.circle2(P, refine=False)
        x = C.lm(lambda x: np.linalg.norm(P - x[:2], axis=1) - x[2], np.r_[c, r], loss="soft_l1", f_scale=0.2)
        res = np.abs(np.linalg.norm(P - x[:2], axis=1) - x[2])
        out = {"center": rnd(x[:2], 4), "r": round(float(abs(x[2])), 4)}
    elif kind == "ellipse":
        c, a, b, ang = _fit_ellipse(P)
        res = _ellipse_residual(P, c, a, b, ang)
        out = {"center": rnd(c, 4), "a": round(a, 4), "b": round(b, 4), "angle_deg": round(ang % 180, 3)}
    else:
        raise ValueError("kind: line / circle / ellipse")
    out.update(median_mm=round(float(np.median(res)), 4), p90_mm=round(float(np.percentile(res, 90)), 4),
               max_mm=round(float(res.max()), 4), n=len(P))
    return out


def _picture_path(d, kind, path=None):
    if path:
        if str(path).endswith("/") or os.path.isdir(path):
            os.makedirs(path, exist_ok=True)
            return os.path.join(path, "%s-%s.png" % (d.name if hasattr(d, "name") else "scan", kind))
        os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
        return str(path)
    folder = os.path.join(tempfile.gettempdir(), "cleancad-scan")
    os.makedirs(folder, exist_ok=True)
    return os.path.join(folder, "%s-%s.png" % (getattr(d, "name", "scan"), kind))


@_public
def plot_sections(d, mesh, axis="Z", levels=None, n=6, bodies=True, path=None, extra=None, size=420):
    """A PNG (its path returned; Read it) of slices of the scan across a world axis at several levels, the model's slices over them
    (bodies=True): grey the scan, orange the model, equal scale, a light grid (its step in "grid_mm"). extra: {label: (k, 2) arrays}
    drawn dashed blue. Returns {"path", "levels", "grid_mm"}."""
    m = _mesh(d, mesh)
    k, a, u, v = _axis_plane(axis)
    lo, hi = m.bounds[0][k], m.bounds[1][k]
    if levels is None:
        levels = np.linspace(lo, hi, n + 2)[1:-1]
    levels = [float(x) for x in levels]
    models = _all_bodies_mesh(d, exclude=(m.name,)) if bodies else []
    tiles = []
    step = None
    blo = np.array([(m.V @ u).min(), (m.V @ v).min()])
    bhi = np.array([(m.V @ u).max(), (m.V @ v).max()])
    for h in levels:
        cv = C.Canvas(blo, bhi, size=size)
        step = cv.grid()
        for L, _ in _section(m, a * h, u, v):
            cv.line(L, "#868e96", 3)
        for bm in models:
            for L, _ in _section(bm, a * h, u, v):
                cv.line(L, "#e8590c", 1)
        for _, Q in (extra or {}).items():
            cv.line(np.asarray(Q, float), "#1971c2", 1)
        tiles.append(cv.img)
    cols = min(3, len(tiles))
    rows = int(math.ceil(len(tiles) / cols))
    th, tw = tiles[0].shape[:2]
    sheet = np.full((rows * (th + 6), cols * (tw + 6), 3), 200, np.uint8)
    for i, t in enumerate(tiles):
        r, c = divmod(i, cols)
        sheet[r * (th + 6): r * (th + 6) + th, c * (tw + 6): c * (tw + 6) + tw] = t
    p = _picture_path(d, "sections-%s" % axis.upper(), path)
    C.write_png(p, sheet)
    return {"path": p, "levels": [round(x, 3) for x in levels], "grid_mm": step, "across": ["XYZ"[(k + 1) % 3], "XYZ"[(k + 2) % 3]]}


# =========================================================================== elements: region growing on the mesh

def _out_edges(m, front):
    indptr, indices = m.adj
    s, e = indptr[front], indptr[front + 1]
    cnt = e - s
    tot = int(cnt.sum())
    if not tot:
        z = np.zeros(0, np.int64)
        return z, z
    off = np.arange(tot) - np.repeat(np.cumsum(cnt) - cnt, cnt)
    return np.repeat(front, cnt), indices[np.repeat(s, cnt) + off]


def _bfs(m, seeds, ok):
    """Vertices reachable from the seeds through vertices with ok (the seeds themselves only if ok)."""
    n = len(m.V)
    reg = np.zeros(n, bool)
    seeds = np.unique(np.asarray(seeds, np.int64))
    reg[seeds] = ok[seeds]
    done = np.zeros(n, bool)
    done[seeds] = True
    front = seeds
    while front.size:
        nb = np.unique(m.neighbours(front))
        nb = nb[~done[nb]]
        done[nb] = True
        nb = nb[ok[nb]]
        reg[nb] = True
        front = nb
    return reg


def _bfs_smooth(m, VN, seeds, mask, cos_step):
    """The seed patch: grows through `mask` while neighbouring normals turn less than the step."""
    reg = np.zeros(len(m.V), bool)
    seeds = np.unique(np.asarray(seeds, np.int64))
    reg[seeds] = True
    front = seeds
    while front.size:
        src, dst = _out_edges(m, front)
        keep = mask[dst] & ~reg[dst] & ((VN[src] * VN[dst]).sum(1) > cos_step)
        nxt = np.unique(dst[keep])
        reg[nxt] = True
        front = nxt
    return reg


def _circle2d(UV):
    A = np.c_[2 * UV, np.ones(len(UV))]
    sol = np.linalg.lstsq(A, (UV ** 2).sum(1), rcond=None)[0]
    return sol[:2], math.sqrt(max(sol[2] + sol[0] ** 2 + sol[1] ** 2, 1e-18))


def _radial(P, c, a):
    D = P - c
    t = D @ a
    R = D - t[:, None] * a
    rho = np.linalg.norm(R, axis=1)
    return t, rho, R / np.maximum(rho, 1e-300)[:, None]


def _eval(kind, prm, P):
    """(signed residual, unit normal the surface has there, oriented as the scan's)."""
    s = prm.get("s", 1.0)
    if kind == "plane":
        return (P - prm["c"]) @ prm["n"], np.broadcast_to(prm["n"], P.shape)
    if kind == "sphere":
        D = P - prm["c"]
        dd = np.linalg.norm(D, axis=1)
        return dd - prm["r"], s * D / np.maximum(dd, 1e-300)[:, None]
    if kind == "cylinder":
        _, rho, er = _radial(P, prm["c"], prm["a"])
        return rho - prm["r"], s * er
    if kind == "cone":
        a, th = prm["a"], prm["th"]
        t, rho, er = _radial(P, prm["c"], a)
        n = (er - math.tan(th) * a) * math.cos(th)
        return (rho - (prm["r"] + t * math.tan(th))) * math.cos(th), s * n
    if kind == "torus":
        t, rho, er = _radial(P, prm["c"], prm["a"])
        D = P - (prm["c"] + prm["R"] * er)
        dd = np.linalg.norm(D, axis=1)
        return dd - prm["r"], s * D / np.maximum(dd, 1e-300)[:, None]
    raise ValueError(kind)


def _side_sign(kind, prm, P, N):
    if kind == "plane":
        return 1.0
    _, n = _eval(kind, dict(prm, s=1.0), P)
    return 1.0 if np.mean((n * N).sum(1)) >= 0 else -1.0


def _fit_plane(P, N, init=None):
    c = P.mean(0)
    w, v = np.linalg.eigh(np.cov((P - c).T))
    n = v[:, 0]
    if N is not None and (N @ n).sum() < 0:
        n = -n
    return {"c": c, "n": n}


def _fit_sphere(P, N, init=None, fixed_r=None):
    if init is not None:
        c0, r0 = np.asarray(init["c"], float), float(init["r"])
    else:
        A = np.c_[2 * P, np.ones(len(P))]
        sol = np.linalg.lstsq(A, (P ** 2).sum(1), rcond=None)[0]
        c0 = sol[:3]
        r0 = math.sqrt(max(sol[3] + c0 @ c0, 1e-18))
    if fixed_r:
        c = C.lm(lambda x: np.linalg.norm(P - x, axis=1) - fixed_r, c0)
        return {"c": c, "r": float(fixed_r)}
    x = C.lm(lambda x: np.linalg.norm(P - x[:3], axis=1) - x[3], np.r_[c0, r0])
    return {"c": x[:3], "r": abs(float(x[3]))}


def _fit_cylinder(P, N, init=None, hint=None, fixed_axis=False):
    if init is not None and "a" in init:
        a0, c0, r0 = np.asarray(init["a"], float), np.asarray(init["c"], float), float(init["r"])
        if fixed_axis and hint is not None:
            a0 = unit(hint) * (1 if unit(hint) @ a0 >= 0 else -1)
    else:
        if hint is not None:
            a0 = unit(hint)
        else:
            w, v = np.linalg.eigh(N.T @ N)
            a0 = v[:, 0]
        u, v = perp(a0)
        mm = P.mean(0)
        cc, r0 = _circle2d(np.c_[(P - mm) @ u, (P - mm) @ v])
        c0 = mm + cc[0] * u + cc[1] * v
    u, v = perp(a0)
    fa = 0.0 if fixed_axis else 1.0

    def unpack(x):
        a = a0 + fa * (x[0] * u + x[1] * v)
        return a / np.linalg.norm(a), c0 + x[2] * u + x[3] * v, x[4]

    def res(x):
        a, c, r = unpack(x)
        return _radial(P, c, a)[1] - r
    if fixed_axis:
        y = C.lm(lambda y: res(np.r_[0, 0, y]), [0, 0, r0], max_iter=200)
        x = np.r_[0, 0, y]
    else:
        x = C.lm(res, [0, 0, 0, 0, r0], max_iter=200)
    a, c, r = unpack(x)
    t = (P - c) @ a
    c = c + 0.5 * (t.min() + t.max()) * a
    return {"a": a, "c": c, "r": abs(float(r))}


def _fit_cone(P, N, init=None, hint=None, fixed_axis=False):
    if init is not None and "th" in init:
        a0, c0, r0, th0 = np.asarray(init["a"], float), np.asarray(init["c"], float), float(init["r"]), float(init["th"])
        if fixed_axis and hint is not None and unit(hint) @ a0 < 0:
            a0, th0 = -a0, -th0
        if fixed_axis and hint is not None:
            a0 = unit(hint) * (1 if unit(hint) @ a0 >= 0 else -1)
    else:
        cy = _fit_cylinder(P, N, hint=hint, fixed_axis=fixed_axis)
        a0, c0, r0 = cy["a"], cy["c"], cy["r"]
        _, _, er = _radial(P, c0, a0)
        s = 1.0 if np.mean((er * N).sum(1)) >= 0 else -1.0
        th0 = -s * math.asin(float(np.clip(np.mean(N @ a0), -0.99, 0.99)))
    u, v = perp(a0)
    fa = 0.0 if fixed_axis else 1.0

    def unpack(x):
        a = a0 + fa * (x[0] * u + x[1] * v)
        return a / np.linalg.norm(a), c0 + x[2] * u + x[3] * v, x[4], x[5]

    def res(x):
        a, c, r, th = unpack(x)
        t, rho, _ = _radial(P, c, a)
        return (rho - (r + t * math.tan(th))) * math.cos(th)
    big = 1e18
    if fixed_axis:
        y = C.lm(lambda y: res(np.r_[0, 0, y]), [0, 0, r0, th0], lo=[-big, -big, -big, -1.45], hi=[big, big, big, 1.45], max_iter=200)
        x = np.r_[0, 0, y]
    else:
        x = C.lm(res, [0, 0, 0, 0, r0, th0], lo=[-big] * 5 + [-1.45], hi=[big] * 5 + [1.45], max_iter=200)
    a, c, r, th = unpack(x)
    if th < 0:
        a, th = -a, -th
    t = (P - c) @ a
    tm = 0.5 * (t.min() + t.max())
    return {"a": a, "c": c + tm * a, "r": float(r + tm * math.tan(th)), "th": float(th)}


def _normal_axes(P, N):
    """Candidate axes of a surface of revolution: the line every normal line meets (least squares over their Plucker coordinates),
    and the principal directions of the normals."""
    out = []
    mm = P.mean(0)
    sc = max(float(np.linalg.norm(P.max(0) - P.min(0))), 1e-9)
    Q = (P - mm) / sc
    M = np.c_[np.cross(Q, N), N]
    w, v = np.linalg.eigh(M.T @ M)
    for k in range(2):
        a = v[:3, k]
        if np.linalg.norm(a) > 0.3:
            out.append(unit(a))
    w, v = np.linalg.eigh(N.T @ N)
    out += [v[:, k] for k in range(3)]
    uniq = []
    for a in out:
        if all(abs(a @ b) < math.cos(math.radians(2)) for b in uniq):
            uniq.append(a)
    return uniq


def _torus_lsq(P, a0, x0, fixed_axis):
    """Orthogonal torus fit from axis a0 and x0 = (c, R, r); R >= 0 (no lemon branch)."""
    u, v = perp(a0)
    fa = 0.0 if fixed_axis else 1.0

    def unpack(x):
        a = a0 + fa * (x[0] * u + x[1] * v)
        return a / np.linalg.norm(a), x[2:5], x[5], x[6]

    def res(x):
        a, c, R, r = unpack(x)
        t, rho, _ = _radial(P, c, a)
        return np.sqrt((rho - R) ** 2 + t ** 2) - r
    x0 = np.r_[0, 0, x0].astype(float)
    x0[5], x0[6] = max(x0[5], 0.0), max(x0[6], 1e-6)
    big = 1e18
    lo = np.r_[-big, -big, -big, -big, -big, 0.0, 1e-9]
    hi = np.full(7, big)
    if fixed_axis:
        y = C.lm(lambda y: res(np.r_[0, 0, y]), x0[2:], lo=lo[2:], hi=hi[2:], max_iter=60)
        x = np.r_[0, 0, y]
    else:
        x = C.lm(res, x0, lo=lo, hi=hi, max_iter=60)
    a, c, R, r = unpack(x)
    e = res(x)
    return float(np.sqrt(np.mean(e ** 2))), {"a": a, "c": np.asarray(c, float), "R": float(R), "r": float(r)}


def _torus_seeds(P, N, a):
    span = float(np.linalg.norm(P.max(0) - P.min(0)))
    u, vv = perp(a)
    best = []
    for s in np.r_[-np.geomspace(span / 100, span * 3, 24), np.geomspace(span / 100, span * 3, 24)]:
        Q = P - s * N
        cq = Q.mean(0)
        UV = np.c_[(Q - cq) @ u, (Q - cq) @ vv]
        cc, R = _circle2d(UV)
        h = (Q - cq) @ a
        h = h - h.mean()
        e = np.sqrt(h ** 2 + (np.linalg.norm(UV - cc, axis=1) - R) ** 2)
        best.append((float(np.sqrt(np.mean(e ** 2))), np.r_[cq + cc[0] * u + cc[1] * vv, R, abs(s)]))
    best.sort(key=lambda b: b[0])
    seeds = [b[1] for b in best[:2]]
    try:
        sp = _fit_sphere(P, N)
        seeds.append(np.r_[sp["c"], 0.02 * sp["r"], sp["r"]])
    except Exception:       # noqa: BLE001
        pass
    return seeds


def _fit_torus(P, N, init=None, hint=None, fixed_axis=False):
    if init is not None and "R" in init:
        a0 = unit(hint) if (fixed_axis and hint is not None) else np.asarray(init["a"], float)
        _, prm = _torus_lsq(P, a0, np.r_[init["c"], init["R"], init["r"]], fixed_axis)
        return prm
    if len(P) > 2000:
        k = np.random.default_rng(0).choice(len(P), 2000, replace=False)
        Ps, Ns = P[k], N[k]
    else:
        Ps, Ns = P, N
    axes = [unit(hint)] if hint is not None else []
    if hint is None or not fixed_axis:
        axes += [a for a in _normal_axes(Ps, Ns) if hint is None or abs(a @ unit(hint)) < math.cos(math.radians(2))]
    tried = []
    for a in axes:
        for x0 in _torus_seeds(Ps, Ns, a):
            try:
                rms, prm = _torus_lsq(Ps, a, x0, True)
                if not fixed_axis:
                    rms, prm = _torus_lsq(Ps, prm["a"], np.r_[prm["c"], prm["R"], prm["r"]], False)
            except Exception:       # noqa: BLE001
                continue
            if np.isfinite(rms):
                tried.append((rms, prm))
    if not tried:
        raise ValueError("no torus start converged")
    tried.sort(key=lambda t: t[0])
    if hint is not None and not fixed_axis:
        near = [t for t in tried if deg(abs(t[1]["a"] @ unit(hint))) < 20]
        if near and near[0][0] <= 1.25 * tried[0][0] + 1e-9:
            tried = near
    prm = tried[0][1]
    _, prm = _torus_lsq(P, prm["a"], np.r_[prm["c"], prm["R"], prm["r"]], fixed_axis)
    return prm


def _fit(kind, P, N, init=None, hint=None, fixed_r=None, fixed_axis=False):
    if kind == "plane":
        prm = _fit_plane(P, N)
    elif kind == "sphere":
        prm = _fit_sphere(P, N, init, fixed_r)
    elif kind == "cylinder":
        prm = _fit_cylinder(P, N, init, hint, fixed_axis and hint is not None)
    elif kind == "cone":
        prm = _fit_cone(P, N, init, hint, fixed_axis and hint is not None)
    elif kind == "torus":
        prm = _fit_torus(P, N, init, hint, fixed_axis and hint is not None)
    else:
        raise ValueError("kind: plane / sphere / cylinder / cone / torus")
    prm["s"] = _side_sign(kind, prm, P, N)
    return prm


def _sub(idx, n=20000, seed=0):
    if len(idx) <= n:
        return idx
    return np.sort(np.random.default_rng(seed).choice(idx, n, replace=False))


def _sigma_cut(kind, V, VN, idx, prm, k, hint=None, fixed_r=None, fixed_axis=False):
    """Gaussian fit with an outlier cut at k sigma (0: all points) -> prm, used idx, res, sig."""
    use = idx
    for _ in range(5):
        res = _eval(kind, prm, V[idx])[0]
        sig = float(np.sqrt(np.mean(res[np.isin(idx, use)] ** 2)))
        if not k:
            break
        new = idx[np.abs(res) <= k * sig + 1e-12]
        if len(new) == len(use) or len(new) < 6:
            break
        use = new
        f = _sub(use)
        prm = _fit(kind, V[f], VN[f], init=prm, hint=hint, fixed_r=fixed_r, fixed_axis=fixed_axis)
    res = _eval(kind, prm, V[use])[0]
    return prm, use, res, float(np.sqrt(np.mean(res ** 2)))


def _region_area(m, mask):
    full = mask[m.F[:, 0]] & mask[m.F[:, 1]] & mask[m.F[:, 2]]
    return float(m.tri_areas[full].sum()), full


def _hull_area(UV):
    P = np.unique(np.round(np.asarray(UV, float), 9), axis=0)
    if len(P) < 3:
        return 0.0
    P = P[np.lexsort((P[:, 1], P[:, 0]))]

    def half(pts):
        h = []
        for p in pts:
            while len(h) >= 2 and ((h[-1][0] - h[-2][0]) * (p[1] - h[-2][1]) - (h[-1][1] - h[-2][1]) * (p[0] - h[-2][0])) <= 0:
                h.pop()
            h.append(p)
        return h
    lower, upper = half(P), half(P[::-1])
    H = np.array(lower[:-1] + upper[:-1])
    x, y = H[:, 0], H[:, 1]
    return 0.5 * abs(float(np.dot(x, np.roll(y, -1)) - np.dot(y, np.roll(x, -1))))


def _homophily(m, region_mask, lab_mask):
    idx = np.flatnonzero(lab_mask)
    if not len(idx):
        return 0.0
    inreg = m.neighbour_sum(region_mask.astype(float))[idx]
    same = m.neighbour_sum(lab_mask.astype(float))[idx]
    ok = inreg > 0
    return float(np.mean(same[ok] / inreg[ok])) if ok.any() else 0.0


def _two_means_1d(x):
    xs = np.sort(x)
    n = len(xs)
    if n < 20:
        return None
    cs, cs2 = np.cumsum(xs), np.cumsum(xs ** 2)
    i = np.arange(int(n * 0.05), int(n * 0.95))
    left = cs2[i] - cs[i] ** 2 / (i + 1)
    rs, rs2 = cs[-1] - cs[i], cs2[-1] - cs2[i]
    right = rs2 - rs ** 2 / (n - i - 1)
    j = i[np.argmin(left + right)]
    return 0.5 * (xs[j] + xs[j + 1])


def _smooth_on(m, idx, region_mask, f, passes=2):
    """A per-vertex value of a region averaged over each vertex's 2-ring inside the region (passes times)."""
    ip, ix = m.rings2
    rows = m._get("rows2", lambda: np.repeat(np.arange(len(m.V)), np.diff(ip)))
    w = region_mask.astype(float)
    den = np.bincount(rows, weights=w[ix], minlength=len(m.V))[idx] + 1
    for _ in range(passes):
        full = np.zeros(len(m.V))
        full[idx] = f
        s = np.bincount(rows, weights=(full * w)[ix], minlength=len(m.V))[idx]
        f = (s + f) / den
    return f


def _change_point(t, f, nb=40):
    if np.ptp(t) <= 0:
        return None
    e = np.linspace(t.min(), t.max(), nb + 1)
    k = np.clip(np.digitize(t, e) - 1, 0, nb - 1)
    cnt = np.bincount(k, minlength=nb).astype(float)
    sm = np.bincount(k, weights=f, minlength=nb)
    sq = np.bincount(k, weights=f * f, minlength=nb)
    best = None
    for j in range(2, nb - 1):
        cost = 0.0
        for sl in (slice(0, j), slice(j, nb)):
            n = cnt[sl].sum()
            if n < 10:
                cost = np.inf
                break
            cost += sq[sl].sum() - sm[sl].sum() ** 2 / n
        if best is None or cost < best[0]:
            best = (cost, e[j])
    return None if best is None or not np.isfinite(best[0]) else float(best[1])


def _two_surfaces(m, kind, prm, idx, region_mask, hint=None, prm0=None):
    """A second surface inside a fitted region? -> dict for region.second or None. Splits the region on (smoothed) residual and
    normal direction, refits each part, and keeps a split whose parts are each one patch and fit clearly better apart."""
    V, VN = m.V, m.vn
    P, N = V[idx], VN[idx]
    res = _eval(kind, prm, P)[0]
    sig_all = float(np.sqrt(np.mean(res ** 2)))
    fk = "plane" if kind == "plane" else "cone"
    if kind == "plane":
        g = N - np.outer(N @ prm["n"], prm["n"])
        u, v = perp(prm["n"])
        feats = [res, g @ u, g @ v]
    else:
        feats = [res, N @ prm["a"]]
    if prm0 is not None:
        feats.insert(0, np.abs(_eval(kind, prm0, P)[0]))
    feats = [_smooth_on(m, idx, region_mask, f) for f in feats]
    if kind != "plane":
        tt = (P - prm["c"]) @ prm["a"]
        splits = [tt > tc for tc in (_change_point(tt, f) for f in feats[-2:]) if tc is not None]
    else:
        splits = []
        for f in feats:
            th = _two_means_1d(f)
            if th is not None:
                splits.append(f > th)
    best = None
    for lab in splits:
        pa = pb = None
        for _ in range(4):
            if min(lab.sum(), (~lab).sum()) < max(12, 0.06 * len(lab)):
                break
            A, B = idx[~lab], idx[lab]
            try:
                sa, sb = _sub(A, 3000), _sub(B, 3000)
                pa = _fit(fk, V[sa], VN[sa], init=prm if fk == kind else None, hint=hint)
                pb = _fit(fk, V[sb], VN[sb], init=pa, hint=hint)
            except Exception:       # noqa: BLE001
                pa = None
                break
            if kind != "plane":
                break
            ra = np.abs(_eval(fk, pa, P)[0])
            rb = np.abs(_eval(fk, pb, P)[0])
            new = _smooth_on(m, idx, region_mask, rb - ra) < 0
            if (new != lab).sum() < 0.002 * len(lab):
                lab = new
                break
            lab = new
        if pa is None or min(lab.sum(), (~lab).sum()) < max(12, 0.06 * len(lab)):
            continue
        if lab.sum() > (~lab).sum():
            lab = ~lab
            pa, pb = pb, pa
        A, B = idx[~lab], idx[lab]
        mA = np.zeros(len(V), bool)
        mA[A] = True
        mB = np.zeros(len(V), bool)
        mB[B] = True
        if _homophily(m, region_mask, mB) < 0.75 or _homophily(m, region_mask, mA) < 0.75:
            continue
        ra, rb = _eval(fk, pa, V[A])[0], _eval(fk, pb, V[B])[0]
        pooled = math.sqrt((np.sum(ra ** 2) + np.sum(rb ** 2)) / (len(A) + len(B)))
        ratio = sig_all / max(pooled, 1e-12)
        if fk == "plane":
            ang = deg(abs(pa["n"] @ pb["n"]))
            off = float((V[B].mean(0) - pa["c"]) @ pa["n"])
            sep = ang > 1.5 or abs(off) > 2 * pooled
        else:
            ang = deg(abs(pa["a"] @ pb["a"]))
            lean = [float(np.degrees(np.arcsin(np.clip(np.mean(VN[S] @ prm["a"]), -1, 1)))) for S in (A, B)]
            sep = abs(lean[0] - lean[1]) > 1.0 or abs(pa["r"] - pb["r"]) > 3 * pooled or ang > 1.5
        if ratio < 1.25 or not sep:
            continue
        if best is None or ratio > best[0]:
            best = (ratio, A, B, pa, pb)
    if best is None:
        return None
    ratio, A, B, pa, pb = best
    PB = V[B]
    out = {"share": round(len(B) / len(idx), 3), "centroid": rnd(PB.mean(0), 3), "box": {"min": rnd(PB.min(0), 3), "max": rnd(PB.max(0), 3)},
           "sigma_ratio": round(ratio, 2)}
    if kind == "plane":
        out["angle"] = round(deg(abs(pa["n"] @ pb["n"])), 3)
        out["offset"] = round(float((PB.mean(0) - pa["c"]) @ pa["n"]), 4)
    else:
        a = prm["a"]
        tA, tB = (V[A] - prm["c"]) @ a, (PB - prm["c"]) @ a
        sgn = -prm.get("s", 1)
        leanA = float(np.degrees(np.arcsin(np.clip(np.mean(VN[A] @ a), -1, 1)))) * sgn
        leanB = float(np.degrees(np.arcsin(np.clip(np.mean(VN[B] @ a), -1, 1)))) * sgn
        out.update(band=[round(float(tB.min()), 3), round(float(tB.max()), 3)], axisAngle=round(deg(abs(pa["a"] @ pb["a"])), 3),
                   radii=[round(pa["r"], 4), round(pb["r"], 4)], leanDeg=[round(leanA, 3), round(leanB, 3)], taperDeg=round(leanB - leanA, 3))
        overlap = min(tA.max(), tB.max()) - max(tA.min(), tB.min())
        if leanA * leanB < 0 and min(abs(leanA), abs(leanB)) > 0.25 and overlap < 0.2 * (np.ptp(tA) + np.ptp(tB)):
            cut = float(tB.min() if np.median(tB) > np.median(tA) else tB.max())
            out["double"] = True
            out["parting"] = {"at": round(cut, 3), "point": rnd(prm["c"] + cut * a, 3), "note": "the wall is drafted both ways from here: a parting line"}
    return out


def _crown(prm, P):
    """A plane region's quadric: sagitta, and whether it's the crown of a bead / round."""
    n, c = prm["n"], prm["c"]
    u, v = perp(n)
    D = P - c
    U, W, h = D @ u, D @ v, D @ n
    A = np.c_[U * U, U * W, W * W, U, W, np.ones(len(U))]
    k = np.linalg.lstsq(A, h, rcond=None)[0]
    q = A[:, :3] @ k[:3] + A[:, 3:5] @ k[3:5]
    sag = float(q.max() - q.min())
    sq = float(np.sqrt(np.mean((h - A @ k) ** 2)))
    sp = float(np.sqrt(np.mean(h ** 2)))
    H = np.array([[2 * k[0], k[1]], [k[1], 2 * k[2]]])
    ev = np.linalg.eigvalsh(H)
    crown = bool(sp > 1.5 * sq and sag > 4 * max(sq, 1e-9) and ev.max() < 0)
    return sag, crown, {"curvature": rnd(ev, 5), "quadric_sigma": round(sq, 4)}


def _rays(m, o, dvec, rmax):
    """Hits (t along d, triangle) of the line o + t d with the mesh's triangles within rmax of it."""
    A, B, Cc = (m.V[m.F[:, i]] for i in range(3))
    G = (A + B + Cc) / 3 - o
    off = np.linalg.norm(G - np.outer(G @ dvec, dvec), axis=1)
    sel = np.flatnonzero(off < rmax)
    if not len(sel):
        return np.zeros(0), np.zeros(0, int)
    A, B, Cc = A[sel], B[sel], Cc[sel]
    e1, e2 = B - A, Cc - A
    p = np.cross(dvec, e2)
    det = (e1 * p).sum(1)
    ok = np.abs(det) > 1e-14
    inv = np.where(ok, 1 / np.where(ok, det, 1), 0)
    s = o - A
    uu = (s * p).sum(1) * inv
    q = np.cross(s, e1)
    vv = (q @ dvec) * inv
    t = (e2 * q).sum(1) * inv
    hit = ok & (uu >= 0) & (vv >= 0) & (uu + vv <= 1)
    return t[hit], sel[hit]


def _closed_ends(m, prm, tlo, thi):
    """A bore: does the skin close it beyond the region's ends?"""
    a, c, r = prm["a"], prm["c"], prm["r"]
    t, tri = _rays(m, c, a, max(r, 1e-6) * 1.2)
    e = m.median_edge
    reach = max(2 * r, 0.5 * (thi - tlo)) + e
    out = {}
    tn = m.tri_normals
    for key, sel in (("from", (t < tlo + e) & (t > tlo - reach)), ("to", (t > thi - e) & (t < thi + reach))):
        if sel.any():
            j = np.argmax(t[sel]) if key == "from" else np.argmin(t[sel])
            tt, tr = t[sel][j], tri[sel][j]
            out[key] = {"at": round(float(tt), 3), "point": rnd(c + tt * a, 3), "facing": round(float(tn[tr] @ a), 3)}
    if not out:
        return None
    if len(out) == 2:
        gap = out["to"]["at"] - out["from"]["at"]
        out["note"] = "closed at both ends, caps %.2f mm apart%s" % (
            gap, " (closer than the bore's diameter: the skin's bridge, not the part's floor?)" if gap < 2 * r else "")
    else:
        out["note"] = "closed at one end: a blind bore's floor, or the skin bridged it"
    return out


def _plane_ref(d, ref):
    """A plane-like element: an element name, 'XY' / 'YZ' / 'XZ', or an element dict."""
    if isinstance(ref, dict):
        return ref
    key = str(ref).upper().lstrip("+")
    std = {"XY": [0, 0, 1], "YZ": [1, 0, 0], "XZ": [0, 1, 0], "ZX": [0, 1, 0]}
    els = C.elements(d)
    if key in std and ref not in els:
        return {"name": key, "kind": "plane", "center": [0.0, 0.0, 0.0], "normal": std[key]}
    return C.element(d, ref)


def _el_point(el):
    if "center" not in el:
        raise ValueError("%s %s has no point" % (el["kind"], el.get("name")))
    return np.asarray(el["center"], float)


def _el_dir(el):
    for k in ("axis", "normal"):
        if k in el:
            return unit(el[k])
    raise ValueError("%s %s has no direction" % (el["kind"], el.get("name")))


def _orient(d, el, orient, warnings):
    """An element's direction turned onto a plane's relation (normal / inPlane), about its centre."""
    if not orient:
        return
    to = orient.get("to") if isinstance(orient, dict) else orient
    rel = orient.get("relation", "normal") if isinstance(orient, dict) else "normal"
    pl = _plane_ref(d, to)
    pn = _el_dir(pl)
    key = "axis" if "axis" in el else "normal"
    dv = unit(el[key])
    if rel == "normal":
        new = pn if dv @ pn >= 0 else -pn
    else:
        new = dv - (dv @ pn) * pn
        if np.linalg.norm(new) < 1e-9:
            raise ValueError("the direction is the plane's normal: it can't lie in it")
        new = unit(new)
    off = deg(abs(new @ dv)) if rel == "normal" else deg(np.linalg.norm(dv - (dv @ pn) * pn))
    el["measured_" + key] = rnd(dv, 6)
    el[key] = rnd(new, 6)
    el["oriented"] = {"to": pl.get("name"), "relation": rel, "offDeg": round(off, 3)}
    if off > 2:
        warnings.append("aligned %.2f deg off the measurement: the wrong reference or relation?" % off)


def _assumed(el, assumed, sigma, warnings):
    if not assumed:
        return None
    if "radius" not in el:
        raise ValueError("assumed is a diameter: for spheres, cylinders, cones, circles, tori")
    meas = 2 * el["radius"]
    off = meas - float(assumed)
    el["assumed_diameter"] = float(assumed)
    nom = {"measured": round(meas, 4), "nominal": float(assumed), "off": round(off, 4), "sigmas": round(off / sigma, 2) if sigma else None}
    if abs(off) > max(0.5, 0.05 * float(assumed)):
        warnings.append("assumed diameter %g is %.3f mm off the measured %.3f: a typo?" % (assumed, off, meas))
    return nom


def _element_from(kind, prm, P, res, sig, extra=None):
    el = {"kind": kind, "sigma": round(sig, 5), "form_error": round(float(np.ptp(res)), 5), "points": int(len(P))}
    if kind == "plane":
        el.update(center=rnd(P.mean(0) - ((P.mean(0) - prm["c"]) @ prm["n"]) * prm["n"], 5), normal=rnd(prm["n"], 7))
    elif kind == "sphere":
        el.update(center=rnd(prm["c"], 5), radius=round(prm["r"], 5))
    elif kind in ("cylinder", "cone"):
        a = prm["a"]
        t = (P - prm["c"]) @ a
        el.update(center=rnd(prm["c"], 5), axis=rnd(a, 7), radius=round(prm["r"], 5), length=round(float(np.ptp(t)), 4),
                  ends=[rnd(prm["c"] + t.min() * a, 5), rnd(prm["c"] + t.max() * a, 5)])
        if kind == "cone":
            th = prm["th"]
            el["half_angle_deg"] = round(math.degrees(th), 4)
            if th > 1e-6:
                el["apex"] = rnd(prm["c"] - a * prm["r"] / math.tan(th), 5)
    elif kind == "torus":
        el.update(center=rnd(prm["c"], 5), axis=rnd(prm["a"], 7), radius=round(prm["R"], 5), minor_radius=round(prm["r"], 5))
    if kind in ("sphere", "cylinder", "cone", "torus"):
        el["side"] = "outside" if prm.get("s", 1) > 0 else "inside"
    if kind in ("sphere", "cylinder"):
        el["diameter_min"] = round(2 * (prm["r"] + float(res.min())), 4)
        el["diameter_max"] = round(2 * (prm["r"] + float(res.max())), 4)
    if extra:
        el.update(extra)
    return el


def _coverage(kind, prm, P):
    if kind in ("cylinder", "cone"):
        t, _, er = _radial(P, prm["c"], prm["a"])
        u, v = perp(prm["a"])
        ang = np.degrees(np.arctan2(er @ v, er @ u)) % 360
        return {"length": round(float(np.ptp(t)), 3), "arcDeg": int(5 * len(np.unique((ang // 5).astype(int))))}
    if kind == "sphere":
        mean = np.mean(P - prm["c"], 0)
        D = unit(mean) if np.linalg.norm(mean) > 1e-9 else np.array([0, 0, 1.0])
        E = (P - prm["c"]) / np.linalg.norm(P - prm["c"], axis=1)[:, None]
        return {"spanDeg": round(2 * deg(float((E @ D).min())), 2)}
    if kind == "torus":
        t, rho, er = _radial(P, prm["c"], prm["a"])
        u, v = perp(prm["a"])
        ring = np.unique((np.degrees(np.arctan2(er @ v, er @ u)) % 360 // 5).astype(int))
        tube = np.degrees(np.arctan2(t, rho - prm["R"])) % 360
        return {"ringArcDeg": int(5 * len(ring)), "tubeArcDeg": int(5 * len(np.unique((tube // 5).astype(int))))}
    if kind == "plane":
        u, v = perp(prm["n"])
        UV = np.c_[(P - prm["c"]) @ u, (P - prm["c"]) @ v]
        return {"extent": rnd(np.ptp(UV, 0), 3)}
    return {}


def _radius_of(kind, prm):
    return prm.get("r") if kind != "torus" else prm.get("R")


def _check(kind, prm, side, radius, axis, diag):
    """None if the fit is what was asked for, else why not."""
    if kind != "plane" and side:
        got = "outside" if prm["s"] > 0 else "inside"
        if got != side:
            return "side %s, not %s" % (got, side)
    if radius and kind in ("sphere", "cylinder", "cone", "torus"):
        r = prm["r"]
        lo, hi = radius.get("min"), radius.get("max")
        if (lo and r < lo) or (hi and r > hi):
            return "radius %.3f outside %s..%s" % (r, lo, hi)
    if axis is not None and kind in ("cylinder", "cone", "torus"):
        off = deg(abs(unit(axis) @ prm["a"]))
        if off > 20:
            return "axis %.1f deg off the one given" % off
    if kind in ("sphere", "cylinder", "cone") and prm["r"] > diag:
        return "radius %.1f is larger than the scan: nearly flat, not a %s" % (prm["r"], kind)
    if kind == "torus" and prm["R"] > 5 * diag:
        return "spine radius %.0f is past 5 x the scan's diagonal" % prm["R"]
    if not all(np.all(np.isfinite(np.asarray(v, float))) for v in prm.values()):
        return "no convergence"
    return None


def _ball(m, seeds, R0):
    dist = np.full(len(m.V), np.inf)
    for s in np.atleast_1d(seeds):
        dist = np.minimum(dist, np.linalg.norm(m.V - m.V[s], axis=1))
    return dist < R0


def _seed_fit(m, kind, seeds, R0, allowed, axis, fixed_r, fixed_axis=False):
    V, VN = m.V, m.vn
    mask = _ball(m, seeds, R0) & allowed
    idx = np.flatnonzero(_bfs_smooth(m, VN, seeds, mask, math.cos(math.radians(25))))
    if len(idx) < (6 if kind == "plane" else 10):
        return None
    try:
        prm = _fit(kind, V[idx], VN[idx], hint=None if axis is None else unit(axis), fixed_r=fixed_r, fixed_axis=fixed_axis)
    except Exception:       # noqa: BLE001
        return None
    res = _eval(kind, prm, V[idx])[0]
    return prm, idx, float(np.sqrt(np.mean(res ** 2)))


def _floor(m):
    return max(2.5 * m.noise, 0.02, 0.03 * m.median_edge)


def _fit_region(m, kind, seeds, R0, side, radius, axis, allowed, k_sigma, fixed_r, fixed_axis=False):
    V, VN = m.V, m.vn
    floor = _floor(m)
    hint = None if axis is None else unit(axis)
    mask = _ball(m, seeds, R0) & allowed
    if hint is not None and kind in ("cylinder", "cone"):
        mask &= np.abs(VN @ hint) < math.sin(math.radians(40))
    init = np.flatnonzero(_bfs_smooth(m, VN, seeds, mask, math.cos(math.radians(25))))
    rough = False
    if kind != "plane":
        ball = np.flatnonzero(_bfs(m, seeds, mask))
        if len(init) < 0.3 * len(ball):        # a rough wall (a thread, knurling): all of it
            init, rough = ball, True
    if len(init) < (3 if kind == "plane" else 7):
        return None, "too few points round the seed (%d)" % len(init)
    try:
        prm = _fit(kind, V[init], VN[init], hint=hint, fixed_r=fixed_r, fixed_axis=fixed_axis)
    except Exception as e:      # noqa: BLE001
        return None, "initial fit failed: %s" % e
    prm0 = dict(prm)
    res = _eval(kind, prm, V[init])[0]
    sig0 = 1.4826 * float(np.median(np.abs(res - np.median(res))))
    dtol = max(3 * sig0, floor)
    dev0 = np.degrees(np.arccos(np.clip((VN[init] * _eval(kind, prm, V[init])[1]).sum(1), -1, 1)))
    atol_deg = float(np.clip(np.percentile(dev0, 90) + 10, 30, 75)) if rough or kind != "plane" else 30.0
    atol = math.cos(math.radians(atol_deg))
    reg = None
    for _ in range(10):
        r_all, n_all = _eval(kind, prm, V)
        ok = (np.abs(r_all) < dtol) & ((VN * n_all).sum(1) > atol) & allowed
        new = _bfs(m, seeds, ok)
        n = int(new.sum())
        if n < (3 if kind == "plane" else 7):
            return None, "the region did not grow (%d points)" % n
        if reg is not None and (new ^ reg).sum() <= 0.002 * n:
            reg = new
            break
        reg = new
        idx = _sub(np.flatnonzero(reg), 5000)
        prm = _fit(kind, V[idx], VN[idx], init=prm, hint=hint, fixed_r=fixed_r, fixed_axis=fixed_axis)
    # the rim peeled back while its normals turn away more than the surface's own noise
    for _ in range(4):
        idx = np.flatnonzero(reg)
        dev = np.degrees(np.arccos(np.clip((VN[idx] * _eval(kind, prm, V[idx])[1]).sum(1), -1, 1)))
        out_n = m.neighbour_sum((~reg).astype(float))[idx]
        bnd = out_n > 0
        if bnd.sum() == 0 or (~bnd).sum() < 10:
            break
        inner = np.median(dev[~bnd])
        if np.mean(dev[bnd]) > 2 * inner + 2:
            reg[idx[bnd & (dev > inner + 2)]] = False
        else:
            break
    idx = np.flatnonzero(reg)
    f = _sub(idx)
    prm = _fit(kind, V[f], VN[f], init=prm, hint=hint, fixed_r=fixed_r, fixed_axis=fixed_axis)
    prm, use, res, sig = _sigma_cut(kind, V, VN, idx, prm, k_sigma, hint, fixed_r, fixed_axis)
    return {"prm": prm, "region": reg, "use": use, "res": res, "sigma": sig, "R0": R0, "prm0": prm0}, None


def _place(m, p):
    """A place -> (vertex index, the point given): a vertex index, {"vertex"}, {"point"} or (x, y, z)."""
    if isinstance(p, dict):
        if "vertex" in p:
            p = int(p["vertex"])
        elif "point" in p:
            p = p["point"]
        else:
            raise ValueError("a place is {'vertex': i} or {'point': [x, y, z]}")
    if isinstance(p, (int, np.integer)):
        return int(p), m.V[int(p)].copy()
    q = np.asarray(p, float)
    i, _ = m.nearest_vertex(q)
    return i, q


def _places(at):
    if at is None:
        return []
    if isinstance(at, (dict, int, np.integer)):
        return [at]
    at = list(at)
    if len(at) == 3 and all(isinstance(v, (int, float, np.integer, np.floating)) for v in at):
        return [at]
    return at


def _box_mask(P, within):
    if within is None:
        return np.ones(len(P), bool)
    return C.in_box(P, C.box(within))


def _snap_axis(kind, V, VN, idx, prm, sig, k, max_deg, tol=1.03):
    """A torus axis the points pin down poorly (a dome patch), taken along the world axis it lies within max_deg of when that fits
    as well (sigma within tol): the scan is aligned, the part was made square."""
    if kind != "torus" or not max_deg:
        return None
    a = prm["a"]
    j = int(np.argmax(np.abs(a)))
    off = deg(abs(a[j]))
    if off < 1e-3 or off > max_deg:
        return None
    w = np.zeros(3)
    w[j] = 1.0 if a[j] > 0 else -1.0
    f = _sub(idx)
    try:
        p2 = _fit(kind, V[f], VN[f], init=prm, hint=w, fixed_axis=True)
        p2, use, res, s2 = _sigma_cut(kind, V, VN, idx, p2, k, w, None, True)
    except Exception:       # noqa: BLE001
        return None
    if not np.isfinite(s2) or s2 > tol * sig + 1e-9:
        return None
    info = {"to": "XYZ"[j], "freeAxis": rnd(a, 6), "offDeg": round(off, 3), "freeSigma": round(sig, 5), "sigma": round(s2, 5),
            "freeRadius": round(prm["R"], 4), "freeMinorRadius": round(prm["r"], 4)}
    return p2, use, res, s2, info


def _fit_circle_el(d, m, places, rim, name, assumed, orient):
    warnings = []
    if rim is not None:
        loops = m.rims
        if not 1 <= rim <= len(loops):
            raise ValueError("rim %d: the scan has %d open rims (numbered from 1, as scan_qa gives them)" % (rim, len(loops)))
        idx = np.asarray(loops[rim - 1][0])
        src = {"tool": "element_fit", "mesh": m.name, "kind": "circle", "rim": int(rim)}
    else:
        if len(places) < 3:
            raise ValueError("a circle goes through 3 places or more (or give rim=)")
        idx = np.array([_place(m, p)[0] for p in places])
        src = {"tool": "element_fit", "mesh": m.name, "kind": "circle", "seed_points": [rnd(p, 5) for p in m.V[idx]]}
    P = m.V[idx]
    c0 = P.mean(0)
    if len(P) == 3:
        n = unit(np.cross(P[1] - P[0], P[2] - P[0]))
    else:
        n = np.linalg.eigh(np.cov((P - c0).T))[1][:, 0]
    u, v = perp(n)
    UV = np.c_[(P - c0) @ u, (P - c0) @ v]
    cc, r = _circle2d(UV)
    if len(P) > 3:
        x = C.lm(lambda x: np.linalg.norm(UV - x[:2], axis=1) - x[2], np.r_[cc, r])
        cc, r = x[:2], abs(float(x[2]))
    ctr = c0 + cc[0] * u + cc[1] * v
    res = np.linalg.norm(UV - cc, axis=1) - r
    off = (P - c0) @ n
    if rim is not None:
        n = n if (m.V.mean(0) - ctr) @ n < 0 else -n
    sig = float(np.sqrt(np.mean(res ** 2))) if len(P) > 3 else 0.0
    el = {"kind": "circle", "center": rnd(ctr, 5), "normal": rnd(n, 7), "radius": round(float(r), 5), "sigma": round(sig, 5),
          "form_error": round(float(np.ptp(res)), 5), "points": int(len(P)), "diameter_min": round(2 * (r + float(res.min())), 4),
          "diameter_max": round(2 * (r + float(res.max())), 4), "source": src}
    _orient(d, el, orient, warnings)
    nominal = _assumed(el, assumed, sig, warnings)
    el["name"] = name
    el = C.put_element(d, el)
    out = {"element": el, "fit": {"radius": round(float(r), 5), "diameter": round(2 * float(r), 5), "sigma": round(sig, 5),
                                  "flatness": round(float(np.ptp(off)), 4), "used": int(len(P))}}
    if rim is not None:
        out["rim"] = {"index": int(rim), "points": int(len(P)), "rms": round(sig, 5)}
    if nominal:
        out["nominal"] = nominal
    if warnings:
        out["warning"] = warnings[0]
        out["warnings"] = warnings
    return out


@_public
def element_fit(d, mesh, kind, at=None, side=None, radius=None, axis=None, within=None, sigma=3, known_diameter=None, assumed=None,
                orient=None, extend=None, rim=None, name=None, mark=False, axis_fixed=None, axis_snap=5):
    """A measured element (plane / sphere / cylinder / cone / torus / point / circle) on the scan, grown from the place(s) in `at`:
    (x, y, z) mm (the nearest vertex taken), a vertex index, {"point"} or {"vertex"}; several places on broken patches feed one fit.
    Say what you mean so a seed near an edge doesn't take the wrong surface: side="inside" (bore, cup) | "outside" (boss, ball);
    radius={"min", "max"} or (lo, hi); axis=(x, y, z) (cylinder / cone: a hint within 20 deg, so a seed at a hole's centre finds its
    wall; torus: held, position free; axis_fixed overrides); axis_snap (deg): a torus axis found free within it of a world axis is
    taken along it when that fits as well; within=box keeps the region in. sigma: the outlier cut (3 / 2 / 1 / 0 all).
    known_diameter: a sphere of that size (a gauge ball). assumed: the designed diameter -> nominal {measured, nominal, off,
    sigmas}. orient={"to": plane element | "XY", "relation": "normal" | "inPlane"}. circle: through 3 places or more, or rim=n (an
    open rim, numbered as scan_qa gives them). mark=True leaves the region marked. The element is kept with the design.
    Returns {"element", "fit" (radius, sigma, form_error, coverage, used, noise), "seeds" (inRegion, offMm, deg each), "region"
    (area, box, normalSpreadDeg, fill, sagitta, second), "warning" / "warnings" (two surfaces? the crown of a bead? a seed off the
    surface?), "closed" (a bore the skin closes)}. Refuses (ElementRefused, .evidence) when nothing fits as asked, naming the radii /
    axis it saw."""
    m = _mesh(d, mesh)
    kind = kind.lower()
    places = _places(at)
    warnings = []
    if kind == "point":
        if len(places) != 1:
            raise ValueError("a point takes one place")
        vi, q = _place(m, places[0])
        p = m.V[vi]
        el = C.put_element(d, {"kind": "point", "center": rnd(p, 5), "name": name,
                               "source": {"tool": "element_fit", "mesh": m.name, "seed_points": [rnd(p, 5)]}})
        return {"element": el, "seeds": [{"vertex": vi, "offMm": round(float(np.linalg.norm(q - p)), 4)}]}
    if kind == "circle":
        return _fit_circle_el(d, m, places, rim, name, assumed, orient)
    if kind not in ("plane", "sphere", "cylinder", "cone", "torus"):
        raise ValueError("kind: plane sphere cylinder cone torus point circle")
    if not places:
        raise ValueError("at: one place or more")
    if isinstance(radius, (tuple, list)):
        radius = {"min": radius[0], "max": radius[1]}
    seeds, given = zip(*[_place(m, p) for p in places])
    seeds = np.array(seeds)
    allowed = _box_mask(m.V, within)
    fixed_r = known_diameter / 2 if (known_diameter and kind == "sphere") else None
    fixed_axis = axis is not None and (kind == "torus" if axis_fixed is None else bool(axis_fixed))
    diag, edge = m.diag, m.median_edge
    if radius and radius.get("max"):
        base = float(radius["max"])
        R0s = [0.6 * base, 1.2 * base, 2.0 * base]
    else:
        sc = max(5 * edge, 0.012 * diag)
        R0s = [sc, 2.5 * sc, 6 * sc]
    R0s = [max(r, 4 * edge) for r in R0s]
    cands, seen = [], []
    for R0 in R0s:
        c, why = _fit_region(m, kind, seeds, R0, side, radius, axis, allowed, sigma, fixed_r, fixed_axis)
        if c is None:
            seen.append({"patch_mm": round(R0, 2), "why": why})
            continue
        bad = _check(kind, c["prm"], side, radius, axis, diag)
        info = {"patch_mm": round(R0, 2), "points": int(len(c["use"])), "sigma": round(c["sigma"], 4)}
        if kind != "plane":
            info["radius"] = round(_radius_of(kind, c["prm"]), 4)
            info["side"] = "outside" if c["prm"]["s"] > 0 else "inside"
        if kind in ("cylinder", "cone", "torus"):
            info["axis"] = rnd(c["prm"]["a"], 4)
            info["axis_point"] = rnd(c["prm"]["c"], 3)
            if axis is not None:
                info["offDeg"] = round(deg(abs(unit(axis) @ c["prm"]["a"])), 2)
        if bad:
            info["why"] = bad
            seen.append(info)
            continue
        cands.append((c, info))
    if not cands:
        radii = sorted({s["radius"] for s in seen if "radius" in s})
        msg = "no %s fits as asked at the seed" % kind
        if radii:
            msg += "; radii seen: %s" % ", ".join("%.3f" % r for r in radii)
        ax = [s for s in seen if "offDeg" in s and s["offDeg"] > 20]
        if axis is not None and kind in ("cylinder", "cone") and not ax:
            free, _ = _fit_region(m, kind, seeds, R0s[1], side, radius, None, allowed, sigma, fixed_r)
            if free is not None and _check(kind, free["prm"], side, radius, None, diag) is None:
                fp = free["prm"]
                ax = [{"axis": rnd(fp["a"], 4), "axis_point": rnd(fp["c"], 3), "offDeg": round(deg(abs(unit(axis) @ fp["a"])), 2),
                       "points": int(len(free["use"])), "radius": round(fp["r"], 4)}]
                seen.append(dict(ax[0], why="fitted without the axis given"))
        if ax:
            s = ax[-1]
            msg += "; the axis found is %s through %s, %.1f deg off the one given (%d points): give that as axis, or drop axis" % (
                s["axis"], s["axis_point"], s["offDeg"], s["points"])
        raise ElementRefused(msg, {"seen": seen})
    nmax = max(len(c["use"]) for c, _ in cands)
    big = [(c, i) for c, i in cands if len(c["use"]) >= max(0.1 * nmax, 12)]
    smin = min(c["sigma"] for c, _ in big)
    good = [(c, i) for c, i in big if c["sigma"] <= 1.25 * smin + 1e-9]
    c, info = max(good, key=lambda ci: len(ci[0]["use"]))
    prm_seed = cands[0][0]["prm0"]
    prm, use, res, sig = c["prm"], c["use"], c["res"], c["sigma"]
    reg = c["region"]
    V, VN = m.V, m.vn
    axsnap = None if axis is not None else _snap_axis(kind, V, VN, np.flatnonzero(reg), prm, sig, sigma, axis_snap)
    if axsnap:
        prm, use, res, sig, axsnap = axsnap
    P = V[use]
    el = _element_from(kind, prm, P, res, sig)
    area, _ = _region_area(m, reg)
    ridx = np.flatnonzero(reg)
    ndev = np.degrees(np.arccos(np.clip((VN[ridx] * _eval(kind, prm, V[ridx])[1]).sum(1), -1, 1)))
    region = {"points": int(reg.sum()), "area": round(area, 3), "box": {"min": rnd(V[ridx].min(0), 3), "max": rnd(V[ridx].max(0), 3)},
              "normalSpreadDeg": round(float(np.percentile(ndev, 95)), 3)}
    if kind == "plane":
        u, v = perp(prm["n"])
        UV = np.c_[(V[ridx] - prm["c"]) @ u, (V[ridx] - prm["c"]) @ v]
        region["fill"] = round(min(1.0, area / max(_hull_area(UV), 1e-12)), 3)
        sag, crown, qinfo = _crown(prm, V[ridx])
        region["sagitta"] = round(sag, 4)
        el["area"] = round(area, 3)
        if crown:
            warnings.append("the crown of a bead or round, not a face? the region bows %.3f mm (sagitta) where a face would be flat "
                            "within its noise" % sag)
            region["crown"] = qinfo
    elif kind in ("cylinder", "cone"):
        cov = _coverage(kind, prm, P)
        full = 2 * math.pi * prm["r"] * cov["arcDeg"] / 360 * max(cov["length"], 1e-9)
        region["fill"] = round(min(1.0, area / max(full, 1e-12)), 3)
    second = _two_surfaces(m, kind, prm, ridx, reg, hint=None if axis is None else unit(axis), prm0=prm_seed) \
        if kind in ("plane", "cylinder", "cone") and not region.get("crown") else None
    if second:
        region["second"] = second
        if kind == "plane":
            warnings.append("two surfaces? %.0f%% of the region lies %.3f mm off / %.2f deg from the rest (region.second): shrink "
                            "within away from it or move the seed" % (100 * second["share"], second["offset"], second["angle"]))
        else:
            warnings.append("two surfaces? %.0f%% of the wall (band %s along the axis) leans %s deg vs %s: fit each, or the cylinder "
                            "with a wall limiter" % (100 * second["share"], second["band"], second["leanDeg"][1], second["leanDeg"][0]))
    seed_out = []
    for vi, q in zip(seeds, given):
        r_, _ = _eval(kind, prm, np.atleast_2d(np.asarray(q, float)))
        _, n2 = _eval(kind, prm, V[vi:vi + 1])
        s = {"vertex": int(vi), "inRegion": bool(reg[vi]), "offMm": round(abs(float(r_[0])), 4), "deg": round(deg(float(VN[vi] @ n2[0])), 2)}
        snapd = float(np.linalg.norm(V[vi] - np.asarray(q, float)))
        if snapd > 3 * edge:
            s["snappedMm"] = round(snapd, 3)
            warnings.append("the nearest scan vertex is %.2f mm from the place given (%s): the surface there has few vertices, or the "
                            "place is off it" % (snapd, rnd(q, 3)))
        seed_out.append(s)
    if len(seed_out) > 1:
        ref = _seed_fit(m, kind, seeds[:1], R0s[0], allowed, axis, fixed_r, fixed_axis)
        for i, s in enumerate(seed_out):
            if i == 0 or ref is None:
                continue
            own = _seed_fit(m, kind, seeds[i:i + 1], R0s[0], allowed, axis, fixed_r, fixed_axis)
            if own is None:
                continue
            off = float(np.median(np.abs(_eval(kind, ref[0], V[own[1]])[0])))
            s["patchOffMm"] = round(off, 4)
            if off > max(3 * ref[2], 3 * own[2], 2.5 * m.noise):
                s["otherSurface"] = True
        bad = [i for i, s in enumerate(seed_out) if not s["inRegion"] or s["deg"] > 30 or s.get("otherSurface")]
        if bad:
            warnings.append("seed(s) %s are on another surface: fit each alone" % bad)
    elif not seed_out[0]["inRegion"] and (seed_out[0]["offMm"] > 4 * sig + 1e-9 or seed_out[0]["deg"] > 30):
        warnings.append("the seed itself is not on the fitted surface (%.3f mm, %.1f deg off)" % (seed_out[0]["offMm"], seed_out[0]["deg"]))
    closed = None
    if kind == "cylinder" and prm["s"] < 0:
        t = (P - prm["c"]) @ prm["a"]
        closed = _closed_ends(m, prm, float(t.min()), float(t.max()))
    fit = {"sigma": round(sig, 5), "form_error": round(float(np.ptp(res)), 5), "used": int(len(use)), "of": int(reg.sum()),
           "cut_sigma": sigma, "residual": {"min": round(float(res.min()), 4), "max": round(float(res.max()), 4)},
           "coverage": _coverage(kind, prm, P), "noise": round(m.noise, 4)}
    if kind != "plane":
        fit["radius"] = round(_radius_of(kind, prm), 5)
        fit["diameter"] = round(2 * _radius_of(kind, prm), 5)
    if kind in ("sphere", "cylinder"):
        fit["diameter_min"], fit["diameter_max"] = el["diameter_min"], el["diameter_max"]
    if kind == "torus":
        fit["minor_radius"] = round(prm["r"], 5)
    if axsnap:
        fit["axis_snap"] = axsnap
    _orient(d, el, orient, warnings)
    nominal = _assumed(el, assumed, sig, warnings)
    if extend:
        el["extend"] = dict(extend)
    el["source"] = {"tool": "element_fit", "mesh": m.name, "kind": kind, "seed_points": [rnd(V[s], 5) for s in seeds],
                    "options": {k: v for k, v in dict(side=side, radius=radius, axis=rnd(axis), within=None if within is None else [rnd(x, 4) for x in C.box(within)],
                                                      sigma=sigma, known_diameter=known_diameter,
                                                      axis_fixed=fixed_axis if axis is not None else None).items() if v is not None}}
    if closed:
        el["closed"] = closed
    el["name"] = name
    el = C.put_element(d, el)
    if mark:
        C.set_marks(d, m.name, ridx)
    out = {"element": el, "fit": fit, "seeds": seed_out, "region": region}
    if nominal:
        out["nominal"] = nominal
    if closed:
        out["closed"] = closed
    if warnings:
        out["warning"] = warnings[0]
        out["warnings"] = warnings
    return out


def _marked_attempt(kind, V, VN, idx, sigma, hint, fixed_r, fixed_axis, start):
    f = _sub(idx)
    try:
        prm = _fit(kind, V[f], VN[f], hint=hint, fixed_r=fixed_r, fixed_axis=fixed_axis)
        prm, use, res, sig = _sigma_cut(kind, V, VN, idx, prm, sigma, hint, fixed_r, fixed_axis)
    except Exception as e:      # noqa: BLE001
        return {"start": start, "why": "failed: %s" % e}
    return {"start": start, "prm": prm, "use": use, "res": res, "sig": sig}


def _marked_verdict(kind, att, V, VN, side, radius, axis, fixed_axis, diag, max_sig):
    """None if an attempt is a sound fit, else why not: a curved element worse than a simpler surface through the same points has
    diverged."""
    if "prm" not in att:
        return att["why"]
    prm, sig = att["prm"], att["sig"]
    if not np.isfinite(sig):
        return "no convergence"
    bad = _check(kind, prm, side, radius, None if fixed_axis else axis, diag)
    if bad:
        return bad
    if kind == "torus" and (prm["R"] < 0 or prm["r"] <= 0):
        return "degenerate torus (ring %.3f, tube %.3f)" % (prm["R"], prm["r"])
    if kind == "torus" and prm["R"] < 0.01 * prm["r"]:
        return "degenerate torus: ring radius %.3f vs tube %.3f - a sphere, not a torus%s" % (
            prm["R"], prm["r"], " about the axis given" if fixed_axis else "")
    P = V[_sub(att["use"], 5000)]
    refs = []
    if kind in ("sphere", "torus") or (kind in ("cylinder", "cone") and not fixed_axis):
        pl = _fit_plane(P, None)
        refs.append(("plane", float(np.sqrt(np.mean(((P - pl["c"]) @ pl["n"]) ** 2)))))
    if kind == "torus":
        try:
            sp = _fit_sphere(P, None)
            refs.append(("sphere", float(np.sqrt(np.mean((np.linalg.norm(P - sp["c"], axis=1) - sp["r"]) ** 2)))))
        except Exception:       # noqa: BLE001
            pass
    sig_here = float(np.sqrt(np.mean(_eval(kind, prm, P)[0] ** 2)))
    for what, ref in refs:
        if sig_here > 1.05 * ref + 1e-6:
            return "diverged: sigma %.4f is worse than a %s through the same points (%.4f)" % (sig_here, what, ref)
    if sig > max_sig:
        return "sigma %.4f is past max_sigma %.4f (10 x the scan's noise floor unless given): not one %s here" % (sig, max_sig, kind)
    return None


def _att_info(kind, att, why):
    info = {"start": att["start"]}
    if "prm" in att:
        prm = att["prm"]
        info["sigma"] = round(att["sig"], 5)
        info["used"] = int(len(att["use"]))
        if kind != "plane":
            info["radius"] = round(_radius_of(kind, prm), 4)
        if kind == "torus":
            info["minor_radius"] = round(prm["r"], 4)
        if kind in ("cylinder", "cone", "torus"):
            info["axis"] = rnd(prm["a"], 4)
            info["axis_point"] = rnd(prm["c"], 3)
    if why:
        info["why"] = why
    return info


@_public
def element_fit_marked(d, mesh, kind, vertices=None, marked=False, box=None, normal=None, sigma=3, known_diameter=None, assumed=None,
                       orient=None, extend=None, name=None, axis=None, axis_fixed=True, radius=None, side=None, max_sigma=None, axis_snap=5):
    """A plane / sphere / cylinder / cone / torus fitted to exactly the vertices given, no search: vertices=[i, ...], marked=True (what
    scan_query / element_fit(mark=True) left marked), or box with normal=(dir) / {"dir", "withinDeg"}. Steering as element_fit's: axis
    (held unless axis_fixed=False: a hint), radius, side. Never returned diverged: degenerate, worse than a simpler surface through the
    same points, or sigma past max_sigma (10 x the noise floor) tries other starts (axes from the normals), else ElementRefused names
    what each gave (.evidence["attempts"]). Returns {"element", "fit", "took"}."""
    m = _mesh(d, mesh)
    kind = kind.lower()
    V, VN = m.V, m.vn
    if vertices is not None:
        idx = np.unique(np.asarray(vertices, np.int64))
        how = "vertices"
    elif marked:
        idx = C.marks(d, m.name)
        how = "marked"
        if not len(idx):
            raise ValueError("nothing is marked on %s" % m.name)
    elif box is not None:
        sel = _box_mask(V, box)
        nf = C.normal_filter(normal)
        if nf is not None:
            sel &= VN @ nf[0] > math.cos(math.radians(nf[1]))
        idx = np.flatnonzero(sel)
        how = "box"
    else:
        raise ValueError("give vertices, marked=True or box")
    if kind not in ("plane", "sphere", "cylinder", "cone", "torus"):
        raise ValueError("kind: plane sphere cylinder cone torus")
    if len(idx) < (3 if kind == "plane" else 7):
        raise ElementRefused("only %d vertices to fit" % len(idx))
    if isinstance(radius, (tuple, list)):
        radius = {"min": radius[0], "max": radius[1]}
    if axis is not None and kind not in ("cylinder", "cone", "torus"):
        raise ValueError("axis is for a cylinder / cone / torus")
    fixed_r = known_diameter / 2 if (known_diameter and kind == "sphere") else None
    hint = None if axis is None else unit(axis)
    fixed_axis = hint is not None and bool(axis_fixed)
    diag = m.diag
    max_sig = float(max_sigma) if max_sigma else 10 * _floor(m)
    atts = [_marked_attempt(kind, V, VN, idx, sigma, hint, fixed_r, fixed_axis, "axis given" if hint is not None else "default")]
    whys = [_marked_verdict(kind, atts[0], V, VN, side, radius, axis, fixed_axis, diag, max_sig)]
    if whys[0] and kind in ("cylinder", "cone", "torus") and not fixed_axis:
        f = _sub(idx, 4000)
        for a in _normal_axes(V[f], VN[f]):
            if hint is not None and deg(abs(a @ hint)) > 20:
                continue
            att = _marked_attempt(kind, V, VN, idx, sigma, a, fixed_r, False, "axis from normals %s" % rnd(a, 3))
            atts.append(att)
            whys.append(_marked_verdict(kind, att, V, VN, side, radius, axis, False, diag, max_sig))
    good = [(att, w) for att, w in zip(atts, whys) if not w]
    if not good:
        raise ElementRefused("no sound %s fit to the %d vertices given: %s" % (kind, len(idx), whys[0]),
                             {"attempts": [_att_info(kind, a_, w) for a_, w in zip(atts, whys)], "noise": round(m.noise, 5),
                              "max_sigma": round(max_sig, 5)})
    att = min(good, key=lambda aw: aw[0]["sig"])[0]
    prm, use, res, sig = att["prm"], att["use"], att["res"], att["sig"]
    snap = None if hint is not None else _snap_axis(kind, V, VN, idx, prm, sig, sigma, axis_snap)
    if snap:
        prm, use, res, sig, snap = snap
    warnings = []
    if len(atts) > 1:
        warnings.append("the first start gave %s; refitted from %s" % (whys[0], att["start"]))
    el = _element_from(kind, prm, V[use], res, sig)
    if kind == "plane":
        mk = np.zeros(len(V), bool)
        mk[idx] = True
        el["area"] = round(_region_area(m, mk)[0], 3)
    _orient(d, el, orient, warnings)
    nominal = _assumed(el, assumed, sig, warnings)
    if extend:
        el["extend"] = dict(extend)
    el["source"] = {"tool": "element_fit_marked", "mesh": m.name, "kind": kind, "how": how, "vertices": idx.tolist()}
    opts = {k: v for k, v in dict(axis=rnd(axis), axis_fixed=fixed_axis if axis is not None else None, radius=radius, side=side,
                                  max_sigma=max_sigma).items() if v is not None}
    if opts:
        el["source"]["options"] = opts
    el["name"] = name
    el = C.put_element(d, el)
    fit = {"sigma": round(sig, 5), "form_error": round(float(np.ptp(res)), 5), "used": int(len(use)), "of": int(len(idx)), "cut_sigma": sigma,
           "coverage": _coverage(kind, prm, V[use]), "noise": round(m.noise, 4)}
    if kind != "plane":
        fit["radius"] = round(_radius_of(kind, prm), 5)
    if kind == "torus":
        fit["minor_radius"] = round(prm["r"], 5)
    if snap:
        fit["axis_snap"] = snap
    out = {"element": el, "fit": fit, "took": int(len(idx))}
    if nominal:
        out["nominal"] = nominal
    if warnings:
        out["warning"] = warnings[0]
        out["warnings"] = warnings
    return out


# =========================================================================== the mirror plane

def _mirror_icp(S, P, NP, grid, n, dd, iters, reach):
    """Point-to-plane ICP of the mirror image of S onto the scan: refines (n, d)."""
    n = unit(n)
    stats = (np.inf, 0, 0.0)
    for _ in range(iters):
        R = S - 2 * ((S @ n) - dd)[:, None] * n
        dist, j = grid.nearest(R, reach, approx=True)
        ok = np.isfinite(dist)
        if ok.sum() < 20:
            return n, dd, (np.inf, int(ok.sum()), np.inf)
        med = float(np.median(dist[ok]))
        ok &= dist <= max(3 * med, 1e-9)
        Sk, Q, NQ = S[ok], P[j[ok]], NP[j[ok]]
        u, v = perp(n)

        def res(x, Sk=Sk, Q=Q, NQ=NQ, u=u, v=v, n=n, dd=dd):
            nn = unit(n + x[0] * u + x[1] * v)
            Rk = Sk - 2 * ((Sk @ nn) - (dd + x[2]))[:, None] * nn
            return ((Rk - Q) * NQ).sum(1)
        x = C.lm(res, [0, 0, 0], loss="soft_l1", f_scale=max(med, 1e-6), max_iter=20)
        n_new = unit(n + x[0] * u + x[1] * v)
        d_new = dd + x[2]
        moved = deg(abs(n_new @ n)) + abs(x[2])
        n, dd = n_new, d_new
        reach = max(4 * med, 1e-3)
        e = res([0, 0, 0], Sk, Q, NQ, *perp(n), n, dd)
        stats = (float(np.sqrt(np.mean(e ** 2))), int(ok.sum()), med)
        if moved < 1e-6:
            break
    return n, dd, stats


def symmetry_plane(m, seed=None, vertices=None, n_samples=4000):
    """The mirror plane of a Mesh (element_construct's plane-symmetry): seed (normal, d) to start from, else the principal planes are
    tried. -> (normal, d, {"rms", "matched", "sampled", "p90"})."""
    P, T = m.samples(60000)
    if vertices is not None:
        mk = np.zeros(len(m.V), bool)
        mk[np.asarray(vertices, np.int64)] = True
        sel = mk[m.F].all(1)[T]
        if sel.sum() < 50:
            raise ValueError("the vertices given hold too little surface (%d samples)" % sel.sum())
        P, T = P[sel], T[sel]
    NP = m.tri_normals[T]
    grid = C.Grid(P)
    rng = np.random.default_rng(0)
    S = P[rng.choice(len(P), min(n_samples, len(P)), replace=False)]
    c = S.mean(0)
    w, ax = np.linalg.eigh(np.cov((S - c).T))
    diag = float(np.linalg.norm(S.max(0) - S.min(0)))
    cands = []
    if seed is not None:
        n0 = unit(seed[0])
        d0 = float(seed[1])
        if abs(d0 - c @ n0) > 0.5 * diag:
            d0 = float(c @ n0)
        cands.append((n0, d0))
    else:
        cands += [(ax[:, k], float(c @ ax[:, k])) for k in range(3)]
    small = S[:max(300, len(S) // 6)]
    scored = []
    for n0, d0 in cands:
        n1, d1, st = _mirror_icp(small, P, NP, grid, n0, d0, 10, 0.08 * diag)
        frac = st[1] / len(small)
        scored.append((st[0] / max(frac, 1e-3) ** 2, n1, d1))
    scored.sort(key=lambda s: s[0])
    best = None
    for sc, n1, d1 in (scored[:2] if len(scored) > 1 and scored[1][0] < 1.3 * scored[0][0] else scored[:1]):
        n2, d2, st = _mirror_icp(S, P, NP, grid, n1, d1, 30, 0.02 * diag)
        if best is None or st[0] < best[2][0]:
            best = (n2, d2, st)
    n, dd, st = best
    k = int(np.argmax(np.abs(n)))
    if n[k] < 0:
        n, dd = -n, -dd
    R = S - 2 * ((S @ n) - dd)[:, None] * n
    dist, j = grid.nearest(R, approx=True)
    dist = np.abs(((R - P[j]) * NP[j]).sum(1))      # across the surface, not to the nearest sample
    thr = max(5 * m.noise, 0.001 * diag, 0.05)
    return n, float(dd), {"rms": round(st[0], 4), "matched": int((dist < thr).sum()), "sampled": int(len(S)),
                          "p90": round(float(np.percentile(dist, 90)), 4)}


# =========================================================================== constructions

def _params(params, keys):
    if params is None:
        return {}
    if isinstance(params, dict):
        return {k: float(v) for k, v in params.items()}
    return {k: float(v) for k, v in zip(keys, list(params))}


def _line_of(el):
    if el["kind"] in ("line", "cylinder", "cone", "torus"):
        return _el_point(el), unit(el["axis"])
    if el["kind"] == "circle":
        return _el_point(el), unit(el["normal"])
    raise ValueError("%s %s is not an axis" % (el["kind"], el.get("name")))


def _plane_of(el):
    if el["kind"] in ("plane", "circle"):
        return _el_point(el), unit(el["normal"])
    raise ValueError("%s %s is not a plane" % (el["kind"], el.get("name")))


@_public
def element_construct(d, kind, method, refs=(), params=None, mesh=None, seed=None, vertices=None, assumed=None, orient=None, name=None):
    """An element made from others and typed-in numbers, kept with the design. refs: element names (or 'XY' / 'YZ' / 'XZ' for a
    plane; a sphere / circle stands in for a point, a cylinder / cone / circle for an axis); params: numbers in order or by key.
    point-coords (x, y, z) | point-centroid (mesh, vertices=) | point-midpoint (2 points) | point-line-plane; line-two-points |
    line-axis | line-plane-plane; plane-three-points | plane-offset (offset) | plane-midplane | plane-coords (nx, ny, nz, px, py, pz)
    | plane-symmetry (mesh, seed= a plane, vertices=; answers symmetry {rms, matched, sampled, p90}); circle-plane-cylinder |
    circle-plane-sphere | circle-coords (d, cx, cy, cz, nx, ny, nz). Returns {"element", ...}."""
    kind, method = kind.lower(), method.lower()
    if not method.startswith(kind + "-"):
        raise ValueError("method %s doesn't make a %s" % (method, kind))
    els = [(_plane_ref(d, r) if isinstance(r, str) else r) for r in refs]
    src = {"tool": "element_construct", "method": method, "refs": [e.get("name") for e in els]}
    for e in els:
        mm = (e.get("source") or {}).get("mesh")
        if mm:
            src["mesh"] = mm
            break
    out, warnings = {}, []
    el = {"kind": kind}

    def need(n):
        if len(els) != n:
            raise ValueError("%s takes %d refs, got %d" % (method, n, len(els)))
    if method == "point-coords":
        p = _params(params, ["x", "y", "z"])
        el["center"] = [p["x"], p["y"], p["z"]]
        src["params"] = p
    elif method == "point-centroid":
        m = _mesh(d, mesh)
        src["mesh"] = m.name
        A, B, Cc = (m.V[m.F[:, i]] for i in range(3))
        if vertices is not None:
            mk = np.zeros(len(m.V), bool)
            mk[np.asarray(vertices, np.int64)] = True
            sel = mk[m.F].all(1)
            A, B, Cc = A[sel], B[sel], Cc[sel]
            src["vertices"] = [int(v) for v in vertices]
        closed = vertices is None and bool((m.edges[1] == 2).all())
        if closed:
            vol = np.einsum("ij,ij->i", A, np.cross(B, Cc)) / 6
            cen = ((A + B + Cc) / 4 * vol[:, None]).sum(0) / vol.sum()
            out["of"] = "volume"
        else:
            ar = np.linalg.norm(np.cross(B - A, Cc - A), axis=1) / 2
            cen = ((A + B + Cc) / 3 * ar[:, None]).sum(0) / ar.sum()
            out["of"] = "surface"
            if vertices is None:
                warnings.append("the scan doesn't close: the centre of its surface")
        el["center"] = rnd(cen, 5)
    elif method == "point-midpoint":
        need(2)
        el["center"] = rnd((_el_point(els[0]) + _el_point(els[1])) / 2, 6)
    elif method == "point-line-plane":
        need(2)
        a, b = els
        if a["kind"] == "plane":
            a, b = b, a
        p, dvec = _line_of(a)
        q, n = _plane_of(b)
        den = dvec @ n
        if abs(den) < math.sin(math.radians(1)):
            raise ValueError("the line runs along the plane (%.2f deg)" % math.degrees(math.asin(abs(den))))
        el["center"] = rnd(p + ((q - p) @ n) / den * dvec, 6)
    elif method == "line-two-points":
        need(2)
        p0, p1 = _el_point(els[0]), _el_point(els[1])
        el.update(center=rnd((p0 + p1) / 2, 6), axis=rnd(unit(p1 - p0), 8), length=round(float(np.linalg.norm(p1 - p0)), 5), ends=[rnd(p0, 6), rnd(p1, 6)])
    elif method == "line-axis":
        need(1)
        p, dvec = _line_of(els[0])
        el.update(center=rnd(p, 6), axis=rnd(dvec, 8))
        for k in ("length", "ends"):
            if k in els[0]:
                el[k] = els[0][k]
    elif method == "line-plane-plane":
        need(2)
        (p1, n1), (p2, n2) = _plane_of(els[0]), _plane_of(els[1])
        dvec = np.cross(n1, n2)
        if np.linalg.norm(dvec) < math.sin(math.radians(1)):
            raise ValueError("the planes are parallel")
        dvec = unit(dvec)
        A = np.array([n1, n2, dvec])
        b = np.array([n1 @ p1, n2 @ p2, dvec @ ((p1 + p2) / 2)])
        el.update(center=rnd(np.linalg.solve(A, b), 6), axis=rnd(dvec, 8))
    elif method == "plane-three-points":
        need(3)
        p0, p1, p2 = (_el_point(e) for e in els)
        n = np.cross(p1 - p0, p2 - p0)
        if np.linalg.norm(n) < 1e-9:
            raise ValueError("the three points are on a line")
        el.update(center=rnd((p0 + p1 + p2) / 3, 6), normal=rnd(unit(n), 8))
    elif method == "plane-offset":
        need(1)
        p = _params(params, ["offset"])
        q, n = _plane_of(els[0])
        el.update(center=rnd(q + p["offset"] * n, 6), normal=rnd(n, 8))
        src["params"] = p
    elif method == "plane-midplane":
        need(2)
        (p1, n1), (p2, n2) = _plane_of(els[0]), _plane_of(els[1])
        n = unit(n1 + (n2 if n1 @ n2 >= 0 else -n2))
        el.update(center=rnd((p1 + p2) / 2, 6), normal=rnd(n, 8))
        out["angleDeg"] = round(deg(abs(n1 @ n2)), 4)
        out["distance"] = round(float(abs((p2 - p1) @ n)), 5)
    elif method == "plane-coords":
        p = _params(params, ["nx", "ny", "nz", "px", "py", "pz"])
        el.update(center=[p.get("px", 0.0), p.get("py", 0.0), p.get("pz", 0.0)], normal=rnd(unit([p["nx"], p["ny"], p["nz"]]), 8))
        src["params"] = p
    elif method == "plane-symmetry":
        m = _mesh(d, mesh)
        src["mesh"] = m.name
        sd = None
        if seed is not None:
            sp = _plane_ref(d, seed) if isinstance(seed, str) else seed
            q, n = _plane_of(sp)
            sd = (n, float(q @ n))
            src["seed"] = sp.get("name")
        if vertices is not None:
            src["vertices"] = [int(v) for v in vertices]
        n, dd, sym = symmetry_plane(m, sd, vertices)
        P = m.V if vertices is None else m.V[np.asarray(vertices, np.int64)]
        c = P.mean(0)
        el.update(center=rnd(c - (c @ n - dd) * n, 5), normal=rnd(n, 8), sigma=sym["rms"])
        out["symmetry"] = sym
        if sym["rms"] > 0.5:
            warnings.append("the mirror image lies %.2f mm (rms) off the scan: a loose fit, the part may not be symmetric" % sym["rms"])
    elif method == "circle-plane-cylinder":
        need(2)
        a, b = els
        if a["kind"] == "plane":
            a, b = b, a
        p, dvec = _line_of(a)
        q, n = _plane_of(b)
        lean = deg(abs(dvec @ n))
        if lean > 5:
            raise ValueError("the cylinder leans %.1f deg against the plane: the section is an ellipse, not a circle" % lean)
        ctr = p + ((q - p) @ n) / (dvec @ n) * dvec
        el.update(center=rnd(ctr, 6), normal=rnd(dvec if dvec @ n > 0 else -dvec, 8), radius=a["radius"])
        if a["kind"] == "cone":
            t = (ctr - p) @ dvec
            el["radius"] = round(a["radius"] + t * math.tan(math.radians(a["half_angle_deg"])), 5)
        out["leanDeg"] = round(lean, 3)
    elif method == "circle-plane-sphere":
        need(2)
        a, b = els
        if a["kind"] == "plane":
            a, b = b, a
        c = _el_point(a)
        q, n = _plane_of(b)
        h = (c - q) @ n
        if abs(h) >= a["radius"]:
            raise ValueError("the plane misses the sphere (%.3f mm from its centre, r %.3f)" % (abs(h), a["radius"]))
        el.update(center=rnd(c - h * n, 6), normal=rnd(n, 8), radius=round(math.sqrt(a["radius"] ** 2 - h * h), 5))
    elif method == "circle-coords":
        p = _params(params, ["d", "cx", "cy", "cz", "nx", "ny", "nz"])
        el.update(center=[p.get("cx", 0.0), p.get("cy", 0.0), p.get("cz", 0.0)],
                  normal=rnd(unit([p.get("nx", 0), p.get("ny", 0), p.get("nz", 1)]), 8), radius=p["d"] / 2)
        src["params"] = p
    else:
        raise ValueError("unknown method %s" % method)
    _orient(d, el, orient, warnings)
    nominal = _assumed(el, assumed, el.get("sigma"), warnings) if assumed else None
    el["source"] = src
    el["name"] = name
    el = C.put_element(d, el)
    out["element"] = el
    if nominal:
        out["nominal"] = nominal
    if warnings:
        out["warning"] = warnings[0]
        out["warnings"] = warnings
    return out


def _dependents(els, name):
    out, todo = [], [name]
    while todo:
        n = todo.pop()
        for k, e in els.items():
            src = e.get("source") or {}
            if k not in out and k != name and n in (src.get("refs") or []) + [src.get("seed")]:
                out.append(k)
                todo.append(k)
    return out


@_public
def element_remove(d, element):
    """Deletes an element and every construction built on it. Returns {"removed": names}."""
    els = C.elements(d)
    if element not in els:
        raise KeyError("no element %r (have %s)" % (element, ", ".join(els) or "none"))
    gone = [element] + _dependents(els, element)
    for g in gone:
        els.pop(g, None)
    C.set_elements(d, els, "Remove " + element)
    return {"removed": gone}


@_public
def element_rename(d, element, name):
    """Renames an element; constructions on it keep pointing at it."""
    els = C.elements(d)
    if element not in els:
        raise KeyError("no element %r (have %s)" % (element, ", ".join(els) or "none"))
    if name in els:
        raise ValueError("an element is already called %r" % name)
    new = {}
    for k, e in els.items():
        src = e.get("source") or {}
        if src.get("refs"):
            src["refs"] = [name if r == element else r for r in src["refs"]]
        if src.get("seed") == element:
            src["seed"] = name
        if k == element:
            e["name"] = name
        new[name if k == element else k] = e
    C.set_elements(d, new, "Rename " + element)
    return {"element": new[name]}


@_public
def element_list(d):
    """The design's elements, a compact row each: name, kind, centre, size, sigma, made_by."""
    rows = []
    for k, e in C.elements(d).items():
        r = {"name": k, "kind": e["kind"]}
        for f in ("center", "normal", "axis", "radius", "minor_radius", "half_angle_deg", "length", "sigma", "form_error", "points"):
            if f in e:
                r[f] = e[f]
        src = e.get("source") or {}
        r["made_by"] = src.get("method") or src.get("tool")
        rows.append(r)
    return rows


@_public
def element_get(d, element):
    """One element as kept: its dict."""
    return C.element(d, element)


@_public
def element_to_datum(d, element, name=None, as_=None, length=None, size=20.0):
    """An element as construction geometry sketches and features can use: a plane -> a construction plane (through its centre, its
    normal), a line / cylinder / cone / torus / circle -> a construction axis, a point / sphere -> a construction point. as_="point" |
    "axis" | "plane" picks another reading (a circle's centre, or its plane). The datum is fixed in world mm: it doesn't follow a later
    alignment (make datums after aligning). Returns {"feature", "kind"}."""
    el = C.element(d, element)
    k = el["kind"]
    as_ = as_ or ("plane" if k == "plane" else "point" if k in ("point", "sphere") else "axis")
    name = name or el["name"]
    c = _el_point(el)
    if as_ == "plane":
        n = _el_dir(el)
        u, v = perp(n)
        pts = [rnd(c, 6), rnd(c + u * size, 6), rnd(c + v * size, 6)]
        f = d.plane(name, type="three_points", points=[tuple(p) for p in pts])
    elif as_ == "axis":
        p, a = _line_of(el) if k != "plane" else (c, unit(el["normal"]))
        L = length or el.get("length") or 10.0
        f = d.axis(name, type="two_points", a=tuple(rnd(p - a * L / 2, 6)), b=tuple(rnd(p + a * L / 2, 6)))
    elif as_ == "point":
        f = d.point(name, type="vertex", point=tuple(rnd(c, 6)))
    else:
        raise ValueError("as_: point / axis / plane")
    return {"feature": f if isinstance(f, str) else getattr(f, "name", name), "kind": as_}


_POINT_KEYS = ("center", "apex")
_DIR_KEYS = ("normal", "axis", "measured_normal", "measured_axis")


def _xf_el(el, D):
    R, t = D[:3, :3], D[:3, 3]

    def P(p):
        return rnd(R @ np.asarray(p, float) + t, 6)
    for k in _POINT_KEYS:
        if k in el:
            el[k] = P(el[k])
    for k in _DIR_KEYS:
        if k in el:
            el[k] = rnd(R @ np.asarray(el[k], float), 8)
    if "ends" in el:
        el["ends"] = [P(p) for p in el["ends"]]
    src = el.get("source") or {}
    if src.get("seed_points"):
        src["seed_points"] = [P(p) for p in src["seed_points"]]
    if isinstance(el.get("closed"), dict):
        for side in ("from", "to"):
            if side in el["closed"]:
                el["closed"][side]["point"] = P(el["closed"][side]["point"])
    if src.get("params") and src.get("method") in ("point-coords", "plane-coords", "circle-coords"):
        src["moved"] = True


def transform_elements(d, D, mesh=None):
    """A 4 x 4 rigid motion applied to every element measured on `mesh` (and typed-in ones). Returns how many moved."""
    D = np.asarray(D, float)
    els = C.elements(d)
    n = 0
    for el in els.values():
        sm = (el.get("source") or {}).get("mesh")
        if mesh is not None and sm not in (None, mesh):
            continue
        _xf_el(el, D)
        n += 1
    if n:
        C.set_elements(d, els, "Move scan elements")
    return n


# =========================================================================== alignment: a move feature on the scan, elements with it
#
# Each mesh's alignment is kept with the design (extras "scan_align": {mesh id: {"features": [move feature names], "matrix": 4 x 4
# from the scanner's coordinates}}). A new alignment folds into the last of its move features while that one ends the timeline, else
# adds a move feature; either way the elements measured on the scan move with it, all one undo step.

ALIGN = "scan_align"


def _motion(R, t):
    D = np.eye(4)
    D[:3, :3] = R
    D[:3, 3] = t
    return D


def _rot_between(a, b):
    a, b = unit(a), unit(b)
    v = np.cross(a, b)
    c = float(a @ b)
    if np.linalg.norm(v) < 1e-12:
        if c > 0:
            return np.eye(3)
        u = perp(a)[0]
        return 2 * np.outer(u, u) - np.eye(3)
    K = np.array([[0, -v[2], v[1]], [v[2], 0, -v[0]], [-v[1], v[0], 0]])
    return np.eye(3) + K + K @ K * (1 / (1 + c))


def _rot_about(e, a):
    e = unit(e)
    K = np.array([[0, -e[2], e[1]], [e[2], 0, -e[0]], [-e[1], e[0], 0]])
    return np.eye(3) + math.sin(a) * K + (1 - math.cos(a)) * K @ K


def _align_entry(d, mid):
    st = (C.extra_get(d, ALIGN, {}) or {}).get(mid) or {}
    names = {t[0] for t in d.timeline()}
    feats = [f for f in st.get("features", []) if f in names]
    return feats, np.asarray(st.get("matrix", np.eye(4)), float)


def _apply_motion(d, mid, D, label="Align scan", name=None):
    """D (a 4 x 4 motion of the scan as it stands) applied: folded into the scan's last alignment move if that ends the timeline,
    else a new move feature; the elements measured on it moved too. One undo step. Returns (elements moved, the move feature)."""
    D = np.asarray(D, float)
    feats, total = _align_entry(d, mid)
    tl = d.timeline()
    last = tl[-1][0] if tl else None
    with d.transaction(label):
        if feats and feats[-1] == last and name is None:
            f = d._feature(feats[-1])
            M = np.eye(4)
            M[:3, :] = np.asarray(f["data"]["matrix"], float).reshape(3, 4)
            Mn = D @ M
            d._op("feature.edit", feature=f["id"], data={"matrix": [float(x) for x in Mn[:3, :].ravel()]})
            fname = feats[-1]
        else:
            fname = d.move_body(name, [mid], matrix=[float(x) for x in D[:3, :].ravel()])
            fname = fname if isinstance(fname, str) else str(fname)
            feats.append(fname)
        total = D @ total
        moved = transform_elements(d, D, mid)
        state = C.extra_get(d, ALIGN, {}) or {}
        state[mid] = {"features": feats, "matrix": rnd(total, 12)}
        C.extra_set(d, ALIGN, state, label)
    return moved, fname


def _brief(D, moved, extra=None):
    R = D[:3, :3]
    out = {"matrix": rnd(D, 6), "turnedDeg": round(deg((np.trace(R) - 1) / 2), 4), "movedMm": round(float(np.linalg.norm(D[:3, 3])), 4), "moved": moved}
    if extra:
        out.update(extra)
    return out


@_public
def align(d, body, base="largest_plane", apply=True, name=None, mirror=False):
    'CleanCAD align.'
    m = _mesh(d, body)
    v = m.V
    from . import scan as S
    found = S.planes(d, m.name) if isinstance(base, str) and base == "largest_plane" else []
    p = None
    if isinstance(base, str) and base == "largest_plane" and found:
        p = found[0]
        z = -np.array(p["normal"], float)          # the solid sits above it: its normal (out of the solid) goes to -Z
        origin = np.array(p["origin"], float)
    elif isinstance(base, str) and base in ("largest_plane", "pca"):
        c, axes, _ = C.pca(m.samples(20000)[0])
        z = axes[2]
        if np.sum(((v - c) @ z) ** 3) > 0:     # more material low: the bulk rests on its base
            z = -z
        origin = c
    else:
        z = unit(base)
        origin = v.mean(0)
    q = v - v.mean(0)
    q = q - np.outer(q.dot(z), z)
    _, _, vt = np.linalg.svd(q[:: max(1, len(q) // 20000)], full_matrices=False)
    x = unit(vt[0] - (vt[0] @ z) * z)
    y = np.cross(z, x)
    mir = None
    centre_on = None
    if mirror:
        sym = symmetry_planes(d, m, candidates=[x, y])
        best = sym[0]
        if best["p90_mm"] < 0.02 * m.diag:
            nrm = np.array(best["normal"], float)
            nrm = unit(nrm - (nrm @ z) * z)
            x, y = nrm, np.cross(z, nrm)
            mir = dict(best, plane="YZ")
            centre_on = best["d"]
    r = np.vstack([x, y, z])
    moved_pts = (v - origin).dot(r.T)
    mid = (moved_pts.max(0) + moved_pts.min(0)) / 2
    if mir is not None:
        # the mirror plane's offset along x
        mid[0] = float(centre_on - origin @ x) if np.array(mir["normal"]) @ x > 0 else float(-centre_on - origin @ x)
    if not (isinstance(base, str) and base == "largest_plane" and found):
        mid[2] = moved_pts[:, 2].min()
    else:
        mid[2] = 0.0
    t = -r.dot(origin) - mid
    D = _motion(r, t)
    matrix = [float(x) for x in D[:3, :].ravel()]
    out = {"rotation": r.tolist(), "translation": t.tolist(), "matrix": matrix, "base": p, "base_normal": rnd(z, 4), "mirror": mir}
    moved = (v @ r.T + t)
    out["size"] = rnd(moved.max(0) - moved.min(0), 2)
    if apply:
        out["elements_moved"], out["feature"] = _apply_motion(d, m.name, D, "Align scan", name)
    return out


@_public
def align_mesh(d, mesh, base="largest_plane", mirror=True, apply=True, name=None):
    'CleanCAD align mesh.'
    return align(d, mesh, base=base, apply=apply, name=name, mirror=mirror)


def _kabsch(N, T, w):
    H = (N * w[:, None]).T @ T
    U, _, Vt = np.linalg.svd(H)
    dd = np.sign(np.linalg.det(Vt.T @ U.T))
    return Vt.T @ np.diag([1, 1, dd]) @ U.T


def _settle(R, N, w, dg=10, iters=6, keep=None):
    """The rotation that best lays every face normal near an axis onto it (area weighted)."""
    for _ in range(iters):
        M = N @ R.T
        k = np.argmax(np.abs(M), 1)
        c = np.abs(M[np.arange(len(M)), k])
        sel = c > math.cos(math.radians(dg))
        if sel.sum() < 3:
            break
        T = np.zeros((sel.sum(), 3))
        T[np.arange(sel.sum()), k[sel]] = np.sign(M[sel, k[sel]])
        if keep is None:
            R = _kabsch(N[sel], T, w[sel])
        else:
            e, _ = keep
            M2 = M[sel]
            best = None
            for a in np.linspace(-0.1, 0.1, 81):
                Rz = _rot_about(e, a)
                sc = float((w[sel] * np.max(np.abs(M2 @ Rz.T), 1)).sum())
                if best is None or sc > best[0]:
                    best = (sc, Rz)
            R = best[1] @ R
    return R


@_public
def align_auto(d, mesh, level="settled", apply=True):
    """The coarse pose read off the scan, applied: the directions its flat faces are square to (or the axis its round walls run along),
    standing on its base (the largest flat face facing down, or the side the scan is open on), its long side along X, zero on the base
    under the middle of its box (a turned part: on its axis). level: 'settled' lays all faces on the axes at once by area; 'largest'
    squares the largest flat face exactly and settles the rest about its normal. Returns {"from", "matrix", "moved", "square": {"largest",
    "X" / "Y" / "Z": faces square to it with their tilts}, "transform"}. A drafted wall reads its draft."""
    m = _mesh(d, mesh)
    A, B, Cc = (m.V[m.F[:, i]] for i in range(3))
    cr = m.tri_cross
    w = m.tri_areas
    N = m.tri_normals
    total = w.sum()
    planes = find_planes(d, m, max_planes=24)
    notes = []
    turned = None
    if planes:
        d1 = np.array(planes[0]["normal"], float)
        perp_ = [p for p in planes[1:] if abs(np.array(p["normal"]) @ d1) < math.sin(math.radians(12))]
        if perp_:
            d2 = np.array(perp_[0]["normal"], float)
            d2 = unit(d2 - (d2 @ d1) * d1)
            notes.append("the faces' directions (%d flat faces)" % len(planes))
        else:
            side = np.abs(N @ d1) < 0.3
            Mx = (N[side] * w[side, None]).T @ N[side]
            ev, evec = np.linalg.eigh(Mx)
            a = evec[:, 0]
            if abs(a @ d1) > 0.95 and side.sum() > 10:
                turned = unit(d1)
                notes.append("the main axis from the round walls, square to the largest face")
            Pin = m.V - np.outer(m.V @ d1, d1)
            _, v2 = np.linalg.eigh(np.cov((Pin - Pin.mean(0)).T))
            d2 = unit(v2[:, 2] - (v2[:, 2] @ d1) * d1)
    else:
        Mx = (N * w[:, None]).T @ N
        ev, evec = np.linalg.eigh(Mx)
        if ev[0] < 0.08 * ev.sum():
            d1 = evec[:, 0]
            turned = d1
            notes.append("the main axis from the round walls (no flat faces)")
        else:
            P = m.samples(20000)[0]
            _, evv = np.linalg.eigh(np.cov((P - P.mean(0)).T))
            d1 = evv[:, 0]
            notes.append("a guess: the principal axes of the points (no flat faces, no round walls)")
        d2 = perp(d1)[0]
    R = np.array([d2, np.cross(d1, d2), d1])
    if level == "largest" and planes:
        R = _settle(R, N, w)
        k = int(np.argmax(np.abs(R @ d1)))
        e = np.zeros(3)
        e[k] = np.sign((R @ d1)[k])
        R = _rot_between(R @ d1, e) @ R
        R = _settle(R, N, w, keep=(e, k))
    elif turned is None:
        R = _settle(R, N, w)
    M = N @ R.T
    va = (cr / 2).sum(0) @ R.T
    lo, hi = (m.V @ R.T).min(0), (m.V @ R.T).max(0)
    size = hi - lo
    scores = {}
    for k in range(3):
        for sg in (1, -1):
            e = np.zeros(3)
            e[k] = sg
            if turned is not None and k != int(np.argmax(np.abs(R @ turned))):
                continue
            sc = float(w[M @ e > math.cos(math.radians(10))].sum())
            face_area = float(np.prod(np.delete(size, k)))
            op = -va @ e
            if op > 0.01 * total:
                cov = min(1.0, op / max(face_area, 1e-9))
                sc += op * (1 + 10 * cov) if cov < 0.8 else np.inf
            scores[(k, sg)] = sc
    best = max(scores.values())
    near = [kv for kv, s in scores.items() if s >= 0.9 * best]
    cur_down = R @ np.array([0, 0, -1.0])
    down = max(near, key=lambda kv: (kv[1] * cur_down[kv[0]], scores[kv]))
    e_down = np.zeros(3)
    e_down[down[0]] = down[1]
    R = _rot_between(e_down, [0, 0, -1]) @ R
    Vr = m.V @ R.T
    ext = np.ptp(Vr, 0)
    if ext[1] > ext[0] * 1.02:
        R = _rot_about([0, 0, 1], math.pi / 2) @ R
        Vr = m.V @ R.T
    lo, hi = Vr.min(0), Vr.max(0)
    org = np.array([(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, lo[2]])
    Mz = N @ R.T
    G = ((A + B + Cc) / 3) @ R.T
    base = (Mz[:, 2] < -math.cos(math.radians(10))) & (G[:, 2] < lo[2] + 0.03 * (hi[2] - lo[2]))
    if base.any():
        org[2] = float((G[base, 2] * w[base]).sum() / w[base].sum())
        notes.append("zero on the face it stands on, under the middle of its box")
    if turned is not None:
        side = np.abs(Mz[:, 2]) < 0.3
        if side.sum() > 10:
            cc, _ = _circle2d(G[side, :2])
            org[:2] = cc
            notes.append("zero on the round walls' axis")
    D = _motion(R, -org)
    out = {"from": notes}
    if not apply:
        return dict(out, **_brief(D, 0))
    moved, fname = _apply_motion(d, m.name, D, "Align scan")
    m2 = _mesh(d, m.name)
    sq = {"X": [], "Y": [], "Z": []}
    pl2 = find_planes(d, m2, max_planes=24)
    for p in pl2:
        n = np.array(p["normal"])
        k = int(np.argmax(np.abs(n)))
        tilt = deg(abs(n[k]))
        if tilt < 15:
            sq["XYZ"[k]].append({"area": p["area"], "tiltDeg": round(tilt, 3), "at": round(float(p["centroid"][k]), 3)})
    if pl2:
        n = np.array(pl2[0]["normal"])
        k = int(np.argmax(np.abs(n)))
        sq["largest"] = {"axis": ("+" if n[k] > 0 else "-") + "XYZ"[k], "area": pl2[0]["area"], "tiltDeg": round(deg(abs(n[k])), 4)}
    out.update(_brief(D, moved))
    out["square"] = sq
    out["feature"] = fname
    out["transform"] = rnd(_align_entry(d, m.name)[1], 6)
    return out


def _axis_spec(spec):
    s = str(spec).lower().replace("+", "")
    sign = -1.0 if "-" in s else 1.0
    k = {"x": 0, "y": 1, "z": 2}[s.replace("-", "")]
    e = np.zeros(3)
    e[k] = sign
    return e, k


def _datum(d, m, spec, what):
    """A datum slot -> {kind: plane | line | point, p, d, area?, name}."""
    if spec is None:
        return None
    if isinstance(spec, dict) and "element" in spec:
        spec = spec["element"]
    if isinstance(spec, dict) and "points" in spec:
        spec = spec["points"]
    if isinstance(spec, dict) and "point" in spec:
        spec = [spec["point"]]
    if isinstance(spec, str) or (isinstance(spec, dict) and "kind" in spec):
        el = C.element(d, spec)
        k = el["kind"]
        nm = el.get("name")
        if what == "origin":
            return {"kind": "point", "p": _el_point(el), "name": nm}
        if k == "plane":
            return {"kind": "plane", "p": _el_point(el), "d": unit(el["normal"]), "area": el.get("area"), "name": nm}
        if k in ("cylinder", "cone", "line", "torus"):
            return {"kind": "line", "p": _el_point(el), "d": unit(el["axis"]), "name": nm, "unsigned": k != "line"}
        if k == "circle":
            return {"kind": "line" if what == "secondary" else "plane", "p": _el_point(el), "d": unit(el["normal"]), "name": nm}
        raise ValueError("%s %s can't be a %s datum" % (k, nm, what))
    P = np.atleast_2d(np.asarray(spec, float))
    if what == "primary":
        if len(P) != 3:
            raise ValueError("primary: 3 points (or a plane / cylinder element)")
        n = unit(np.cross(P[1] - P[0], P[2] - P[0]))
        facing = sum(m.tri_normals[m.closest(p)[1]] @ n for p in P)
        if facing < 0:
            n = -n
        return {"kind": "plane", "p": P.mean(0), "d": n, "name": "3 points"}
    if what == "secondary":
        if len(P) != 2:
            raise ValueError("secondary: 2 points (or a line / plane element)")
        return {"kind": "line", "p": P.mean(0), "d": unit(P[1] - P[0]), "name": "2 points"}
    return {"kind": "point", "p": P[0], "name": "point"}


@_public
def align_datum(d, mesh, primary=None, primary_axis="z-", secondary=None, secondary_axis="x+", origin=None, keep_free=False):
    """3-2-1 alignment from functional faces, applied. primary levels the part: a plane element (its outward normal goes on
    primary_axis, default 'z-': the face it stands on), a cylinder / line element (its axis) or 3 points (outward by the scan's normals).
    secondary turns it: a line / cylinder element or 2 points laid along secondary_axis (default 'x+'), or a plane (its outward normal
    goes on secondary_axis). origin: a point / sphere / circle element or a point. Each datum zeroes the coordinates it owns; the origin
    only those left open. A first alignment centres the coordinates nothing sets on the scan's box (keep_free=True leaves them).
    Returns {"matrix", "moved", "centred", "origin": {set, at, note}, "parallelFace"?: a bigger face parallel to the levelling one}."""
    m = _mesh(d, mesh)
    first = not _align_entry(d, m.name)[0]
    pd = _datum(d, m, primary, "primary")
    sd = _datum(d, m, secondary, "secondary")
    od = _datum(d, m, origin, "origin")
    if pd is None and sd is None and od is None:
        raise ValueError("give primary, secondary or origin")
    ep, kp = _axis_spec(primary_axis)
    es, ks = _axis_spec(secondary_axis)
    R = np.eye(3)
    owned = {}
    if pd is not None:
        if sd is not None and kp == ks:
            raise ValueError("primary and secondary axes must differ")
        n1 = pd["d"]
        if sd is None:
            R = _rot_between(n1, ep)
        else:
            s = sd["d"] - (sd["d"] @ n1) * n1
            if np.linalg.norm(s) < 0.1:
                raise ValueError("the secondary runs along the primary's normal")
            s = unit(s)
            if sd.get("unsigned"):
                R0 = _rot_between(n1, ep)
                if (R0 @ s) @ es < 0:
                    s = -s
            Dm = np.array([n1, s, np.cross(n1, s)]).T
            Em = np.array([ep, es, np.cross(ep, es)]).T
            R = Em @ Dm.T
        if pd["kind"] == "plane":
            owned[kp] = (pd["p"], "primary")
        else:
            for k in range(3):
                if k != kp:
                    owned[k] = (pd["p"], "primary axis")
        if sd is not None:
            if sd["kind"] == "plane":
                owned.setdefault(ks, (sd["p"], "secondary"))
            else:
                for k in range(3):
                    if k != ks:
                        owned.setdefault(k, (sd["p"], "secondary line"))
    elif sd is not None:
        raise ValueError("a secondary needs a primary")
    t = np.zeros(3)
    for k, (p, _) in owned.items():
        t[k] = -(R @ p)[k]
    oset, onote = [], None
    if od is not None:
        q = R @ od["p"]
        for k in range(3):
            if k not in owned:
                t[k] = -q[k]
                oset.append("xyz"[k])
        off = [("xyz"[k], q[k] + t[k]) for k in range(3) if k in owned and abs(q[k] + t[k]) > 0.01]
        if off:
            onote = "the origin point stands off zero along %s (the datums own those): call again with origin alone to move it there" % (
                ", ".join("%s by %.3f" % o for o in off))
    centred = []
    Vr = m.V @ R.T
    bc = (Vr.min(0) + Vr.max(0)) / 2
    bc_old = (m.V.min(0) + m.V.max(0)) / 2
    for k in range(3):
        if k in owned or "xyz"[k] in oset:
            continue
        if first and not keep_free:
            t[k] = -bc[k]
            centred.append("xyz"[k])
        else:
            t[k] = bc_old[k] - bc[k]
    D = _motion(R, t)
    extra = {"centred": centred}
    if od is not None:
        extra["origin"] = {"set": oset, "at": rnd(R @ od["p"] + t, 4)}
        if onote:
            extra["origin"]["note"] = onote
    if pd is not None and pd["kind"] == "plane":
        pls = find_planes(d, m, max_planes=24)
        own = pd.get("area")
        if own is None:
            same = [p for p in pls if np.array(p["normal"]) @ pd["d"] > math.cos(math.radians(3))
                    and abs((np.array(p["centroid"]) - pd["p"]) @ pd["d"]) < 0.2]
            own = same[0]["area"] if same else 0.0
        for p in pls:
            off = float((np.array(p["centroid"]) - pd["p"]) @ pd["d"])
            if np.array(p["normal"]) @ pd["d"] > math.cos(math.radians(3)) and 0.2 < abs(off) <= 5 and p["area"] > own:
                extra["parallelFace"] = {"offset": round(off, 3), "areaTimes": round(p["area"] / max(own, 1e-9), 2),
                                         "note": "a face parallel to the levelling plane %.2f mm off holds %.1f x its area: the part may "
                                                 "stand on that one" % (off, p["area"] / max(own, 1e-9))}
                break
    moved, fname = _apply_motion(d, m.name, D, "Align scan (datums)")
    return _brief(D, moved, dict(extra, feature=fname))


@_public
def align_symmetry(d, mesh, max_rms=0.5):
    """The part posed on its mirror plane, applied: a measured plane-symmetry element if there is one, else searched on the scan; the
    coordinate axis nearest its normal turned onto it (least rotation) and the zero moved onto it. A first alignment starts from
    align_auto's pose. Refuses when the mirror image lies more than max_rms mm (rms) off the scan. Returns {"note", "plane", "matrix",
    "moved", "symmetry"}."""
    m = _mesh(d, mesh)
    pre = None
    if not _align_entry(d, m.name)[0]:
        pre = align_auto(d, m.name)
        m = _mesh(d, m.name)
    el = next((e for e in C.elements(d).values() if (e.get("source") or {}).get("method") == "plane-symmetry"
               and (e.get("source") or {}).get("mesh") in (None, m.name)), None)
    if el is not None:
        n, c = unit(el["normal"]), _el_point(el)
        sym = {"rms": el.get("sigma"), "from": el["name"]}
    else:
        n, dd, sym = symmetry_plane(m)
        c = n * dd
    if sym.get("rms") is not None and sym["rms"] > max_rms:
        raise ValueError("no symmetry: the mirror image lies %.2f mm (rms) off the scan" % sym["rms"])
    k = int(np.argmax(np.abs(n)))
    e = np.zeros(3)
    e[k] = np.sign(n[k])
    R = _rot_between(n, e)
    t = np.zeros(3)
    t[k] = -(R @ c)[k]
    D = _motion(R, t)
    moved, fname = _apply_motion(d, m.name, D, "Align scan (symmetry)")
    plane = {0: "YZ", 1: "XZ", 2: "XY"}[k]
    out = _brief(D, moved, {"plane": plane, "symmetry": sym, "feature": fname,
                            "note": "the mirror plane is now %s (turned %.3f deg, zero moved %.3f mm)" % (plane, deg(abs(n[k])), abs(t[k]))})
    if pre is not None:
        out["auto"] = {"from": pre["from"], "matrix": pre["matrix"]}
    return out


@_public
def align_clear(d, mesh):
    """The scan back in the coordinates it came in, with every element measured on it: its alignment moves deleted. Returns {"matrix"
    (the motion undone), "moved", "deleted"}."""
    m = _mesh(d, mesh)
    feats, total = _align_entry(d, m.name)
    D = np.linalg.inv(total)
    with d.transaction("Clear scan alignment"):
        for f in reversed(feats):
            d.delete(f)
        moved = transform_elements(d, D, m.name)
        state = C.extra_get(d, ALIGN, {}) or {}
        state.pop(m.name, None)
        C.extra_set(d, ALIGN, state or None, "Clear scan alignment")
    return _brief(D, moved, {"deleted": feats})


# =========================================================================== the plan
#
# Kept with the design (extras "scan_plan"): {"archetype", "regions": [{name, function, route, at, inferred, ticked | skip}],
# "target": {withinT %, side, tolerance}, "mesh", "replaced", "failed", "set"}.

PLAN = "scan_plan"
ARCHETYPES = {"plate": 90, "turned": 90, "machined": 90, "sheetMetal": 90, "shelledHousing": 90, "facetedHousing": 90,
              "rotationallyPatterned": 90, "castWithMachinedFeatures": 85, "smoothSolidCasting": 85, "mouldedHousingWithKeys": 85,
              "volute": 85, "freeformThinShell": 75, "freeformSurface": 75, "other": 85}
REGION_FIELDS = ("name", "function", "route", "at", "inferred")


def _plan(d, need=True):
    p = C.extra_get(d, PLAN)
    if p is None and need:
        raise ValueError("no plan: plan_set first")
    return p


def _save_plan(d, p, label):
    C.extra_set(d, PLAN, p, label)


def _check_region(r):
    r = dict(r)
    if not r.get("name"):
        raise ValueError("a region needs a name")
    bad = set(r) - set(REGION_FIELDS) - {"ticked", "skip"}
    if bad:
        raise ValueError("region %s: unknown field(s) %s (fields: %s)" % (r["name"], ", ".join(sorted(bad)), ", ".join(REGION_FIELDS)))
    a = r.get("at")
    if a is not None:
        if isinstance(a, dict):
            r["at"] = {"min": [float(v) for v in a["min"]], "max": [float(v) for v in a["max"]]}
        elif isinstance(a, (list, tuple)) and len(a) == 2 and np.ndim(a[0]) == 1 and len(a[0]) == 3:
            r["at"] = {"min": [float(v) for v in a[0]], "max": [float(v) for v in a[1]]}
        else:
            r["at"] = [float(v) for v in a]
    if r.get("inferred") and not isinstance(r.get("at"), dict):
        raise ValueError("region %s: inferred needs `at` as a box {min, max}" % r["name"])
    return r


def _status(d):
    return {t[0]: t[2] for t in d.timeline()}


def _built(d, name, status=None):
    st = (status or _status(d)).get(name)
    return st in ("ok", "warning")


def _open_regions(d, p, status=None):
    status = status or _status(d)
    return [r for r in p["regions"] if not r.get("skip") and not (r.get("ticked") and _built(d, r["ticked"], status))]


def _track(d, p):
    """Features seen failing are remembered (so a later delete counts as removed); built again under their name, forgotten."""
    changed = False
    defs = {f["name"]: f for f in d._definition()["features"]}
    for name, st in _status(d).items():
        if st == "error" and name not in p["failed"]:
            f = defs.get(name, {})
            p["failed"][name] = {"type": f.get("type"), "data": f.get("data")}
            changed = True
        elif st in ("ok", "warning") and name in p["failed"]:
            del p["failed"][name]
            changed = True
    return changed


def _view(p, d):
    status = _status(d)
    return {"archetype": p["archetype"], "target": p["target"], "mesh": p.get("mesh"), "regions": [dict(r) for r in p["regions"]],
            "open": [r["name"] for r in _open_regions(d, p, status)], "replaced": p.get("replaced", {})}


@_public
def plan_set(d, archetype, regions, target=None, tolerance=None, mesh=None):
    """The plan, set before the first feature and kept with the design: the archetype (plate, turned, machined, sheetMetal,
    shelledHousing, facetedHousing, rotationallyPatterned, castWithMachinedFeatures, smoothSolidCasting, mouldedHousingWithKeys, volute,
    freeformThinShell, freeformSurface, other), the regions [{name, function, route, at (a point or a box), inferred}], the target
    {withinT %, side scan | model, tolerance T} (withinT by the archetype when left out: 90 analytic, 85 cast / moulded / other, 75
    freeform) and the scan it's judged on (mesh). Set again to change it: regions of the same name keep their ticks. Post it in the chat."""
    if archetype not in ARCHETYPES:
        raise ValueError("archetype one of %s" % ", ".join(ARCHETYPES))
    old = _plan(d, False) or {}
    oldr = {r["name"]: r for r in old.get("regions", [])}
    regs, names = [], set()
    for r in regions:
        r = _check_region(r)
        if r["name"] in names:
            raise ValueError("two regions named %r" % r["name"])
        names.add(r["name"])
        o = oldr.get(r["name"], {})
        for k in ("ticked", "skip"):
            if k in o and k not in r:
                r[k] = o[k]
        regs.append(r)
    t = dict(target or {})
    t.setdefault("withinT", ARCHETYPES[archetype])
    t.setdefault("side", "scan")
    if tolerance is not None:
        t["tolerance"] = float(tolerance)
    t.setdefault("tolerance", old.get("target", {}).get("tolerance", 0.3))
    mid = C.body_id(d, mesh) if mesh is not None else old.get("mesh")
    if mid is None:
        meshes = [b["id"] for b in d.bodies if b.get("kind") == "mesh"]
        mid = meshes[0] if len(meshes) == 1 else None
    p = {"archetype": archetype, "regions": regs, "target": t, "mesh": mid, "replaced": old.get("replaced", {}),
         "failed": old.get("failed", {}), "set": time.time()}
    _track(d, p)
    _save_plan(d, p, "Plan")
    return _view(p, d)


@_public
def plan_get(d):
    """The plan as set (regions with their ticks / skips, what's open), or None."""
    p = _plan(d, False)
    return None if p is None else _view(p, d)


def _region(p, name):
    for r in p["regions"]:
        if r["name"] == name:
            return r
    raise KeyError("no region %r in the plan (have %s)" % (name, ", ".join(r["name"] for r in p["regions"])))


@_public
def plan_tick(d, region, feature=None, skip=None):
    """A region ticked off once built (feature = the one that built it), or skipped with the reason it's left out. Ticked again, the
    last says. Returns the region and the regions still open."""
    p = _plan(d)
    r = _region(p, region)
    if (feature is None) == (skip is None):
        raise ValueError("give feature= or skip=")
    if feature is not None:
        names = {t[0] for t in d.timeline()}
        if feature not in names:
            raise KeyError("no feature %r" % feature)
        r["ticked"] = feature
        r.pop("skip", None)
    else:
        r["skip"] = str(skip)
        r.pop("ticked", None)
    _track(d, p)
    _save_plan(d, p, "Plan: " + region)
    return {"region": dict(r), "open": [x["name"] for x in _open_regions(d, p)]}


@_public
def plan_update(d, region, **fields):
    """One region's fields changed (name, function, route, at, inferred), nothing else: ticks and the other regions stay."""
    p = _plan(d)
    r = _region(p, region)
    bad = set(fields) - set(REGION_FIELDS)
    if bad:
        raise ValueError("fields: %s" % ", ".join(REGION_FIELDS))
    new = _check_region({**r, **fields})
    if new["name"] != region and any(x["name"] == new["name"] for x in p["regions"]):
        raise ValueError("a region named %r exists" % new["name"])
    r.clear()
    r.update(new)
    _save_plan(d, p, "Plan: " + new["name"])
    return {"region": dict(r), "open": [x["name"] for x in _open_regions(d, p)]}


def _arc_radii(d, feature):
    """Radii of the arcs and circles in the sketch an extrude / revolve uses."""
    f = d._feature(feature)
    sk = ((f.get("data") or {}).get("profiles") or {}).get("sketch") or (f.get("data") or {}).get("sketch")
    if not sk:
        return []
    try:
        s = d.sketch_of(sk)
    except Exception:       # noqa: BLE001
        return []
    return [float(c["radius"]) for c in s.curves if c["type"] in ("arc", "circle") and c.get("radius") and not c.get("construction")]


def _removed(d, p, all_=False):
    names = {t[0] for t in d.timeline()}
    status = _status(d)
    out = []
    for n in p.get("failed", {}):
        if n in names:
            continue
        rep = p["replaced"].get(n)
        if not all_ and rep and _built(d, rep["by"], status):
            continue
        out.append(n)
    return out


@_public
def plan_replace(d, removed, by, reason):
    """What took a removed (failed, then deleted) feature's place: the verdict stops holding it against the run. `by` must be built; a
    fillet / chamfer takes a fillet / chamfer, or an extrude / revolve whose sketch holds an arc of about its radius. Should `by` fail or
    go, the removed feature is owed again."""
    p = _plan(d)
    _track(d, p)
    fd = p["failed"].get(removed)
    if fd is None:
        raise KeyError("%r isn't a feature removed after failing (removed: %s)" % (removed, ", ".join(_removed(d, p, all_=True)) or "none"))
    if not _built(d, by):
        raise ValueError("%r isn't built" % by)
    f = d._feature(by)
    arc = None
    if fd.get("type") in ("fillet", "chamfer"):
        if f["type"] in ("fillet", "chamfer"):
            pass
        elif f["type"] in ("extrude", "revolve"):
            data = fd.get("data") or {}
            r0 = data.get("radius") if data.get("radius") is not None else data.get("distance")
            try:
                r0 = float(str(r0).split()[0]) if r0 is not None else None
            except ValueError:
                r0 = None
            radii = _arc_radii(d, by)
            if r0 is None or not radii:
                raise ValueError("%s's sketch holds no arc to stand for the round" % by)
            arc = min(radii, key=lambda x: abs(x - r0))
            if abs(arc - r0) > max(0.25 * r0, 0.3):
                raise ValueError("%s's sketch holds no arc of about R%g (nearest R%.3g)" % (by, r0, arc))
        else:
            raise ValueError("a %s doesn't stand for a %s" % (f["type"], fd.get("type")))
    p["replaced"][removed] = {"by": by, "reason": reason, "arc": arc}
    _save_plan(d, p, "Plan: replace " + removed)
    return {"replaced": removed, "by": by, "arc": arc, "unbuilt": _removed(d, p)}


@_public
def plan_verdict(d, score=None, review=True):
    """The plan's verdict: target (withinT, side, T), got (from `score` {"withinT" %, "T", "feature_patches", "model_withinT"}, else a
    fresh body_review of the plan's scan at T, when there are bodies), met, regions open / skipped / ticked, removed features, replaced,
    and next ('not done: ...') when short of it."""
    from . import scan as S
    p = _plan(d)
    if _track(d, p):
        _save_plan(d, p, "Plan")
    t = p["target"]
    if score is None and review and p.get("mesh"):
        solids = [b for b in d.bodies if b.get("kind") != "mesh" and b["id"] != p["mesh"]]
        if solids:
            try:
                import inspect as _inspect
                kw = {"picture": False} if "picture" in _inspect.signature(S.body_review).parameters else {}
                r = S.body_review(d, p["mesh"], tolerance=t["tolerance"], **kw)
                if isinstance(r.get("score"), dict) and r["score"].get("withinT") is not None:
                    score = dict(r["score"], T=t["tolerance"])          # scan_review's: % of the scan within T, feature patches
                else:
                    score = {"withinT": 100.0 * float(r["within"]), "T": t["tolerance"]}
            except Exception:       # noqa: BLE001
                score = None
    got = T_used = None
    if score:
        got = score.get("model_withinT") if t.get("side") == "model" else score.get("withinT")
        T_used = score.get("T")
    status = _status(d)
    open_ = _open_regions(d, p, status)
    removed = _removed(d, p)
    reasons = []
    if got is None:
        reasons.append("no comparison yet (body_review)")
    else:
        if T_used is not None and T_used > t["tolerance"] + 1e-9:
            reasons.append("read at T=%g, looser than the target's %g" % (T_used, t["tolerance"]))
        if got < t["withinT"]:
            reasons.append("%.1f %% within T, target %g %%" % (got, t["withinT"]))
    if score and score.get("feature_patches"):
        reasons.append("%d feature patch(es) over T" % score["feature_patches"])
    if open_:
        reasons.append("regions open: %s" % ", ".join(r["name"] for r in open_))
    if removed:
        reasons.append("features removed unbuilt: %s" % ", ".join(removed))
    out = {"target": t, "got": None if got is None else round(float(got), 2), "met": not reasons,
           "regions": {"open": [r["name"] for r in open_],
                       "skipped": [{"name": r["name"], "why": r["skip"]} for r in p["regions"] if r.get("skip")],
                       "ticked": [{"name": r["name"], "feature": r["ticked"]} for r in p["regions"] if r.get("ticked") and r not in open_]},
           "removed": removed, "replaced": p.get("replaced", {})}
    if reasons:
        out["next"] = "not done: " + "; ".join(reasons)
    return out


@_public
def plan_clear(d):
    """The plan taken away (one undo step)."""
    C.extra_set(d, PLAN, None, "Clear plan")


@_public
def marks(d, mesh):
    """The vertex indices marked on a scan (scan_query(mark=True), element_fit(mark=True), scan_segment(mark=)), for this session."""
    return C.marks(d, C.body_id(d, mesh))


@_public
def clear_marks(d, mesh=None):
    C.clear_marks(d, None if mesh is None else C.body_id(d, mesh))


# =========================================================================== the maps (scan_segment, scan_draft, heightmap, outline, ...)

try:
    from ._scan_maps import *  # noqa: E402,F401,F403
    from ._scan_maps import __all__ as _maps_all, MAPS_HELP as _MAPS_HELP
    __all__ += list(_maps_all)
except ImportError:             # pragma: no cover
    _MAPS_HELP = {}


# =========================================================================== help: one line a tool (cc.scan's help() reads ANALYSIS_HELP)

ANALYSIS_HELP = {
    "scan_qa": "scan_qa(d, m, axis=None): rims, noise (sigma_scan), thickness along an axis (faces out of parallel), notes; tolerance T",
    "inspect": "inspect(d, m): size, closed, noise, planes, tolerance, plus units guess, open / non-manifold edges, pieces, principal axes, volume",
    "inspect_mesh": "inspect_mesh(d, m): inspect's other name",
    "noise_level": "noise_level(d, m): (median, p90) rms of 2-ring plane fits, mm: sigma_scan",
    "rims": "rims(d, m, listed=None): open rims longest first: rim number, length, centre, size, circle where round",
    "scan_nearest": "scan_nearest(d, m, at): the vertex and surface point nearest a place, its normal, signed surface distance",
    "scan_query": "scan_query(d, m, box= | near={at, radius}, normal={dir, withinDeg}, mark=): vertices there, their box, centroid, mean normal",
    "find_planes": "find_planes(d, m, angle_tol=3): flat regions largest first: axis / at, normal, d, area, centroid, extent, rms_mm",
    "symmetry_planes": "symmetry_planes(d, m, candidates=None): mirror planes refined, best first: normal, d, rms_mm, p90_mm",
    "find_holes": "find_holes(d, m, axis='Z', n=24): round holes and bosses along an axis: centre, d, from, to, rms_mm",
    "slice_stats": "slice_stats(d, m, axis='Z', n=30): per level: area, sizes across, loops (area jumps: junctions)",
    "section_points": "section_points(d, m, plane, box=, loop=, offset=): a slice's (u, v) points, for fit_primitive",
    "fit_primitive": "fit_primitive(points, 'line' | 'circle' | 'ellipse'): the primitive with median / p90 / max residuals",
    "plot_sections": "plot_sections(d, m, axis='Z', levels=, n=6): a PNG of slices, scan grey, model orange: {'path'}",
    "element_fit": "element_fit(d, m, kind, at=seed, side=, radius=, axis=, within=, assumed=): an element grown from a seed, with evidence and warnings",
    "element_fit_marked": "element_fit_marked(d, m, kind, vertices= | marked=True | box=, normal=): an element on exactly those vertices, never diverged",
    "element_construct": "element_construct(d, kind, method, refs=, params=, mesh=): point / line / plane / circle from others (plane-symmetry: the mirror plane)",
    "element_list": "element_list(d): the elements kept with the design, a row each",
    "element_get": "element_get(d, name): one element",
    "element_rename": "element_rename(d, name, new): renamed, constructions follow",
    "element_remove": "element_remove(d, name): removed with what's built on it",
    "element_to_datum": "element_to_datum(d, name, as_=None): a construction plane / axis / point from an element, to sketch on",
    "align": "align(d, m, base='largest_plane' | 'pca' | normal, mirror=False): base on XY, long way on X (mirror: its mirror plane on YZ)",
    "align_mesh": "align_mesh(d, m, base=..., mirror=True): align with its mirror plane on YZ",
    "align_auto": "align_auto(d, m, level='settled' | 'largest'): the pose read off the faces, standing on its base; how square it came out",
    "align_datum": "align_datum(d, m, primary=, secondary=, origin=): 3-2-1 from functional faces (elements or points)",
    "align_symmetry": "align_symmetry(d, m, max_rms=0.5): the mirror plane onto the nearest coordinate plane",
    "align_clear": "align_clear(d, m): back to the scanner's coordinates, elements with it",
    "plan_set": "plan_set(d, archetype, regions=[{name, function, route, at, inferred}], target=, tolerance=, mesh=): the plan, kept with the design",
    "plan_get": "plan_get(d): the plan with its ticks and what's open",
    "plan_tick": "plan_tick(d, region, feature= | skip=): a region built (or left out, and why)",
    "plan_update": "plan_update(d, region, **fields): one region's fields changed",
    "plan_replace": "plan_replace(d, removed, by, reason): what took a failed-and-removed feature's place",
    "plan_verdict": "plan_verdict(d, score=None): met or 'not done: ...' (within T from a fresh body_review, regions open, removed features)",
    "plan_clear": "plan_clear(d): the plan taken away",
    "marks": "marks(d, m): the vertices marked on the scan (this session)",
    "clear_marks": "clear_marks(d, m=None): marks taken away",
}
ANALYSIS_HELP.update(_MAPS_HELP)
__all__.append("ANALYSIS_HELP")

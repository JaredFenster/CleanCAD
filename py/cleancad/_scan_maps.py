'CleanCAD regression coverage.'
import math
import os
import tempfile
import warnings

import numpy as np

from . import _scan_common as C
from ._scan_common import unit as _unit, perp as _perp, rnd as _r, box as _box, in_box as _in_box, normal_filter as _normal_filter, \
    plane_fit as _plane_fit

__all__ = ["scan_segment", "scan_draft", "scan_fit_surface", "scan_heightmap", "scan_outline", "scan_pattern", "thread_read", "refine",
           "slice_mesh"]


# =========================================================================== helpers

def _circle2(Q):
    c, r, rms, mx = C.circle2(Q)
    return np.asarray(c, float), r, rms, mx


refine = C.refine    # (shared: _scan_common.refine)
def _work(m):
    """The mesh region tools grow over: the scan itself, or (when it holds triangles far larger than its usual ones, e.g. a scanner's
    flat fill or a CAD tessellation) a conforming refinement with the original vertices first (index < W.n_orig)."""
    if "work" not in m._c:
        E, _ = m.edges
        ln = np.linalg.norm(m.V[E[:, 0]] - m.V[E[:, 1]], axis=1)
        med = float(np.median(ln)) if len(ln) else 0.0
        W = m
        if len(ln) and ln.max() > 4 * med:
            area = float(m.tri_areas.sum())
            L = max(2 * med, math.sqrt(area / 150000))
            V2, F2 = refine(m.V, m.F, L)
            W = C.Mesh(m.name + "~work", V2, F2)
        W.n_orig = len(m.V)
        m._c["work"] = W
    return m._c["work"]


def _mirror_plane(d, m, sym):
    if isinstance(sym, str) and sym.lower() == "symmetry":
        from .scan_analysis import symmetry_plane
        n, dd, _ = symmetry_plane(m)
        n = _unit(n)
        return n * dd, n
    o, n, _ = C.get_plane(d, sym)
    return o, n


def _picture_path(d, kind, path=None):
    name = "".join(ch if ch.isalnum() or ch in "-_" else "_" for ch in (d.name or "design"))
    if path:
        if path.endswith("/") or path.endswith("\\") or os.path.isdir(path):
            os.makedirs(path, exist_ok=True)
            base = os.path.join(path, "%s-%s" % (name, kind))
            p, i = base + ".png", 2
            while os.path.exists(p):
                p, i = "%s-%d.png" % (base, i), i + 1
            return p
        os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
        return path
    folder = os.path.join(tempfile.gettempdir(), "cleancad-scan")
    os.makedirs(folder, exist_ok=True)
    return os.path.join(folder, "%s-%s.png" % (name, kind))


def slice_mesh(V, F, origin, u, v):
    """Where the plane through origin spanned by (u, v) cuts the mesh: loops of (u, v) points; a closed one repeats its first point."""
    V, F = np.asarray(V, float), np.asarray(F, np.int64)
    o, u, v = np.asarray(origin, float), _unit(u), _unit(v)
    n = _unit(np.cross(u, v))
    h = (V - o) @ n
    h = np.where(np.abs(h) < 1e-12, 1e-12, h)
    s = h[F] > 0
    cross = s.any(1) & ~s.all(1)
    tris = np.flatnonzero(cross)
    if not len(tris):
        return []
    segs = []      # per triangle: two (edge key, point)
    FT = F[tris]
    HT = h[FT]
    UV = np.c_[(V - o) @ u, (V - o) @ v]
    keys = {}
    pts = []
    for t in range(len(tris)):
        f, hh = FT[t], HT[t]
        ends = []
        for i in range(3):
            a, b = f[i], f[(i + 1) % 3]
            ha, hb = hh[i], hh[(i + 1) % 3]
            if (ha > 0) != (hb > 0):
                k = (min(a, b), max(a, b))
                if k not in keys:
                    w = ha / (ha - hb)
                    keys[k] = len(pts)
                    pts.append(UV[a] + w * (UV[b] - UV[a]))
                ends.append(keys[k])
        if len(ends) == 2:
            segs.append(ends)
    pts = np.array(pts)
    at = {}
    for i, (a, b) in enumerate(segs):
        at.setdefault(a, []).append(i)
        at.setdefault(b, []).append(i)
    used = np.zeros(len(segs), bool)
    loops = []
    for i0 in range(len(segs)):
        if used[i0]:
            continue
        used[i0] = True
        a, b = segs[i0]
        chain = [a, b]
        # forward
        while True:
            nxt = [j for j in at.get(chain[-1], []) if not used[j]]
            if not nxt:
                break
            j = nxt[0]
            used[j] = True
            p, q = segs[j]
            chain.append(q if p == chain[-1] else p)
            if chain[-1] == chain[0]:
                break
        if chain[-1] != chain[0]:
            # backward from the start
            while True:
                nxt = [j for j in at.get(chain[0], []) if not used[j]]
                if not nxt:
                    break
                j = nxt[0]
                used[j] = True
                p, q = segs[j]
                chain.insert(0, q if p == chain[0] else p)
        loops.append(pts[chain])
    loops.sort(key=lambda L: -len(L))
    return loops


def _is_closed(L):
    return len(L) >= 4 and np.allclose(L[0], L[-1])


def _loop_area(L):
    x, y = L[:, 0], L[:, 1]
    return 0.5 * float(np.dot(x, np.roll(y, -1)) - np.dot(y, np.roll(x, -1)))


def _in_poly(P, L):
    """Even-odd test of points P (n, 2) inside the closed polyline L."""
    P = np.atleast_2d(P)
    A, B = L[:-1], L[1:]
    inside = np.zeros(len(P), bool)
    for a, b in zip(A, B):
        cond = (a[1] > P[:, 1]) != (b[1] > P[:, 1])
        with np.errstate(divide="ignore", invalid="ignore"):
            x = a[0] + (P[:, 1] - a[1]) * (b[0] - a[0]) / (b[1] - a[1])
        inside ^= cond & (P[:, 0] < x)
    return inside


def _gauss(x, sigma):
    """ndimage.gaussian_filter(x, sigma, mode="constant", truncate=3) on a 2D array."""
    r = int(3.0 * sigma + 0.5)
    t = np.arange(-r, r + 1)
    w = np.exp(-0.5 * (t / max(sigma, 1e-9)) ** 2)
    w /= w.sum()
    out = x
    for axis in (0, 1):
        pad = [(0, 0), (0, 0)]
        pad[axis] = (r, r)
        xp = np.pad(out, pad)
        acc = np.zeros_like(out, dtype=float)
        n = out.shape[axis]
        for k, wk in enumerate(w):
            sl = [slice(None), slice(None)]
            sl[axis] = slice(k, k + n)
            acc += wk * xp[tuple(sl)]
        out = acc
    return out


def _nanmedian3(G):
    """3x3 median ignoring NaN, NaN outside."""
    P = np.pad(G, 1, constant_values=np.nan)
    rows, cols = G.shape
    S = np.stack([P[i:i + rows, j:j + cols] for i in range(3) for j in range(3)], 0)
    with warnings.catch_warnings():
        warnings.simplefilter("ignore", RuntimeWarning)
        return np.nanmedian(S, 0)


def _label(mask):
    """Connected True cells (4-neighbours): (labels 0 = background, 1..k), k."""
    rows, cols = mask.shape
    idx = np.arange(rows * cols).reshape(rows, cols)
    a = [idx[:, :-1][mask[:, :-1] & mask[:, 1:]], idx[:-1, :][mask[:-1, :] & mask[1:, :]]]
    b = [idx[:, 1:][mask[:, :-1] & mask[:, 1:]], idx[1:, :][mask[:-1, :] & mask[1:, :]]]
    lab = C.components(rows * cols, np.r_[a[0], a[1]], np.r_[b[0], b[1]])
    lab = np.where(mask.ravel(), lab, -1)
    u, inv = np.unique(lab, return_inverse=True)
    inv = inv.ravel()
    off = 1 if (u[0] == -1) else 0
    out = np.where(lab >= 0, inv + 1 - off, 0).reshape(rows, cols)
    return out, len(u) - off


def _dilate(m):
    o = m.copy()
    o[1:] |= m[:-1]
    o[:-1] |= m[1:]
    o[:, 1:] |= m[:, :-1]
    o[:, :-1] |= m[:, 1:]
    return o


def _erode(m):
    o = m.copy()
    o[1:] &= m[:-1]
    o[:-1] &= m[1:]
    o[:, 1:] &= m[:, :-1]
    o[:, :-1] &= m[:, 1:]
    o[0, :] = o[-1, :] = False
    o[:, 0] = o[:, -1] = False
    return o


def _contours(occ, xs, ys):
    """Marching squares at 0.5 on a binary grid (nodes at xs, ys): loops of (x, y), closed ones repeating their first point."""
    o = occ.astype(np.int8)
    rows, cols = o.shape
    # node values of each square: a (r, c), b (r, c+1), c (r+1, c+1), d (r+1, c)
    a, b, c_, d = o[:-1, :-1], o[:-1, 1:], o[1:, 1:], o[1:, :-1]
    case = a * 1 + b * 2 + c_ * 4 + d * 8
    rr, cc = np.nonzero((case > 0) & (case < 15))
    # edge ids: bottom (r, c)-(r, c+1): H(r, c); right (r, c+1)-(r+1, c+1): V(r, c+1); top: H(r+1, c); left: V(r, c)
    H = lambda r, c: ("h", r, c)
    Vv = lambda r, c: ("v", r, c)
    table = {1: [("B", "L")], 2: [("B", "R")], 3: [("L", "R")], 4: [("R", "T")], 5: [("B", "R"), ("L", "T")], 6: [("B", "T")],
             7: [("L", "T")], 8: [("L", "T")], 9: [("B", "T")], 10: [("B", "L"), ("R", "T")], 11: [("R", "T")], 12: [("L", "R")],
             13: [("B", "R")], 14: [("B", "L")]}
    segs = []
    for r, c in zip(rr.tolist(), cc.tolist()):
        e = {"B": H(r, c), "R": Vv(r, c + 1), "T": H(r + 1, c), "L": Vv(r, c)}
        for p, q in table[int(case[r, c])]:
            segs.append((e[p], e[q]))

    def point(k):
        if k[0] == "h":
            return ((xs[k[2]] + xs[k[2] + 1]) / 2, ys[k[1]])
        return (xs[k[2]], (ys[k[1]] + ys[k[1] + 1]) / 2)
    at = {}
    for i, (p, q) in enumerate(segs):
        at.setdefault(p, []).append(i)
        at.setdefault(q, []).append(i)
    used = [False] * len(segs)
    loops = []
    for i0 in range(len(segs)):
        if used[i0]:
            continue
        used[i0] = True
        chain = list(segs[i0])
        while True:
            nxt = [j for j in at[chain[-1]] if not used[j]]
            if not nxt:
                break
            j = nxt[0]
            used[j] = True
            p, q = segs[j]
            chain.append(q if p == chain[-1] else p)
            if chain[-1] == chain[0]:
                break
        loops.append(np.array([point(k) for k in chain], float))
    return loops


# =========================================================================== ray grid

def _raster(U, Vv, H, F, u0, v0, cell, cols, rows, tris=None, chunk=3_000_000):
    """Every crossing of the rays square to the (u, v) grid with the triangles F: (cell index r * cols + c, height h, triangle)."""
    e1, e2 = 1.3711e-4 * cell, 2.7183e-4 * cell
    if tris is None:
        tris = np.arange(len(F))
    TU, TV, TH = U[F[tris]], Vv[F[tris]], H[F[tris]]
    ilo = np.ceil((TU.min(1) - u0 - e1) / cell - 0.5).astype(np.int64)
    ihi = np.floor((TU.max(1) - u0 - e1) / cell - 0.5).astype(np.int64)
    jlo = np.ceil((TV.min(1) - v0 - e2) / cell - 0.5).astype(np.int64)
    jhi = np.floor((TV.max(1) - v0 - e2) / cell - 0.5).astype(np.int64)
    ilo, jlo = np.maximum(ilo, 0), np.maximum(jlo, 0)
    ihi, jhi = np.minimum(ihi, cols - 1), np.minimum(jhi, rows - 1)
    ni, nj = ihi - ilo + 1, jhi - jlo + 1
    cnt = np.where((ni > 0) & (nj > 0), ni * nj, 0)
    keep = np.flatnonzero(cnt)
    out_c, out_h, out_t = [], [], []
    csum = np.cumsum(cnt[keep])
    start = 0
    while start < len(keep):
        base = csum[start - 1] if start else 0
        stop = int(np.searchsorted(csum, base + chunk, side="right"))
        stop = max(stop, start + 1)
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


def _view(d, axis=None, plane=None, flip=False):
    """The frame a map looks from: origin o, in-plane U, V, normal N toward the viewer (the first surface met is the highest
    h = (p - o).N). Axis mode reports heights as the world coordinate along the axis."""
    if plane is None:
        ax = (axis or "-z").lower().strip()
        if len(ax) == 1:
            ax = "-" + ax
        k = "xyz".index(ax[1])
        look = np.eye(3)[k] * (1 if ax[0] == "+" else -1)
        uv = {0: (1, 2), 1: (0, 2), 2: (0, 1)}[k]
        return {"mode": "axis", "axis": ax, "k": k, "o": np.zeros(3), "U": np.eye(3)[uv[0]], "V": np.eye(3)[uv[1]], "N": -look,
                "vsign": float(-look[k]), "names": ("xyz"[uv[0]], "xyz"[uv[1]])}
    o, n, u = C.get_plane(d, plane)
    if flip:
        n = -n
    if u is None or abs(_unit(u) @ n) > 0.999:
        u = np.eye(3)[0] if abs(n[0]) < 0.9 else np.eye(3)[1]
    u = _unit(u - (u @ n) * n)
    v = np.cross(n, u)
    return {"mode": "plane", "o": o, "U": u, "V": v, "N": n, "vsign": 1.0, "names": ("u", "v")}


def _frame_coords(m, fr):
    D = m.V - fr["o"]
    return D @ fr["U"], D @ fr["V"], D @ fr["N"]


def _view_box(fr, box, U, V, H):
    if box is None:
        return U.min(), U.max(), V.min(), V.max(), None
    world = isinstance(box, dict) and "world" in box
    lo, hi = _box(box)
    if fr["mode"] == "axis" or world:
        corners = np.array([[x, y, z] for x in (lo[0], hi[0]) for y in (lo[1], hi[1]) for z in (lo[2], hi[2])])
        D = corners - fr["o"]
        cu, cv = D @ fr["U"], D @ fr["V"]
        o, Uv, Vv, N = fr["o"], fr["U"], fr["V"], fr["N"]

        def filt(u, v, h):
            P = o + u[:, None] * Uv + v[:, None] * Vv + h[:, None] * N
            return _in_box(P, (lo - 1e-9, hi + 1e-9))
        return cu.min(), cu.max(), cv.min(), cv.max(), filt

    def filt(u, v, h):
        return (h >= lo[2]) & (h <= hi[2]) & (u >= lo[0]) & (u <= hi[0]) & (v >= lo[1]) & (v <= hi[1])
    return lo[0], hi[0], lo[1], hi[1], filt


def _nice_up(x):
    e = 10 ** math.floor(math.log10(x))
    for s in (1, 1.2, 1.5, 2, 2.5, 3, 4, 5, 6, 8, 10):
        if s * e >= x - 1e-12:
            return s * e
    return 10 * e


def _first_hits(m, fr, box, cell=None, max_cells=1600, side_max=None):
    U, V, H = _frame_coords(m, fr)
    ulo, uhi, vlo, vhi, filt = _view_box(fr, box, U, V, H)
    wu, wv = max(uhi - ulo, 1e-6), max(vhi - vlo, 1e-6)
    notes = []
    auto = cell is None
    if auto:
        cell = _nice_up(math.sqrt(wu * wv / max_cells))
    cols, rows = int(math.ceil(wu / cell)), int(math.ceil(wv / cell))
    while cols * rows > max_cells or (side_max and max(cols, rows) > side_max):
        cell = _nice_up(cell * 1.05)
        cols, rows = int(math.ceil(wu / cell)), int(math.ceil(wv / cell))
        if not auto:
            notes.append("cell enlarged to %g mm to stay within %d cells" % (cell, max_cells))
            auto = True
    u0 = (ulo + uhi) / 2 - cols * cell / 2
    v0 = (vlo + vhi) / 2 - rows * cell / 2
    ci, h, t = _raster(U, V, H, m.F, u0, v0, cell, cols, rows)
    if filt is not None and len(ci):
        cu = u0 + (ci % cols + 0.5) * cell
        cv = v0 + (ci // cols + 0.5) * cell
        ok = filt(cu, cv, h)
        ci, h, t = ci[ok], h[ok], t[ok]
    hg = np.full(cols * rows, np.nan)
    tg = np.full(cols * rows, -1)
    if len(ci):
        order = np.lexsort((h, ci))
        ci, h, t = ci[order], h[order], t[order]
        last = np.r_[ci[1:] != ci[:-1], True]
        hg[ci[last]] = h[last]
        tg[ci[last]] = t[last]
    return {"cell": cell, "cols": cols, "rows": rows, "u0": u0, "v0": v0, "h": hg.reshape(rows, cols), "tri": tg.reshape(rows, cols),
            "notes": notes, "UVH": (U, V, H)}


# =========================================================================== scan_segment

def _grow_region(seed, V, LN, ok, label, rid, W, cosmax, dtol):
    members = [np.array([seed])]
    label[seed] = rid
    n = 1
    S1 = V[seed].copy()
    S2 = np.outer(V[seed], V[seed])
    c, nrm = V[seed].copy(), LN[seed].copy()
    front = np.array([seed])
    while len(front):
        nb = np.unique(W.neighbours(front))
        nb = nb[(label[nb] == -1) & ok[nb]]
        if not len(nb):
            break
        good = (LN[nb] @ nrm >= cosmax) & (np.abs((V[nb] - c) @ nrm) <= dtol)
        nb = nb[good]
        if not len(nb):
            break
        label[nb] = rid
        members.append(nb)
        P = V[nb]
        n += len(nb)
        S1 += P.sum(0)
        S2 += P.T @ P
        if n >= 6:
            c = S1 / n
            Cv = S2 / n - np.outer(c, c)
            w, vv = np.linalg.eigh(Cv)
            nn = vv[:, 0]
            nrm = nn if nn @ nrm >= 0 else -nn
        front = nb
    return np.concatenate(members)


def _region_stats(idx, V, LN, VA, noise):
    P = V[idx]
    w = VA[idx]
    c, n, sig = _plane_fit(P, w)
    if n @ LN[idx].sum(0) < 0:
        n = -n
    u, v = _perp(n)
    D = P - c
    uu, vv, hh = D @ u, D @ v, D @ n
    out = {"normal": n, "point": c, "sigma": sig, "area": float(w.sum()), "count": len(idx), "lo": P.min(0), "hi": P.max(0)}
    if len(idx) >= 12:
        X = np.c_[np.ones_like(uu), uu, vv, uu * uu, uu * vv, vv * vv]
        co = np.linalg.lstsq(X, hh, rcond=None)[0]
        q = X[:, 3:] @ co[3:]
        ql = X[:, :3] @ np.linalg.lstsq(X[:, :3], q, rcond=None)[0]
        sag = float(np.ptp(q - ql))
        res = hh - X @ co
        sq = float(np.sqrt(np.mean(res ** 2)))
        out["sagitta"] = sag
        out["curved"] = bool(sag > max(4 * sq, 3 * noise, 0.02) and sq < 0.8 * sig)
    else:
        out["curved"] = False
    return out


def scan_segment(d, mesh, kind="plane", box=None, minArea=None, maxRms=0.05, maxDeg=15.0, limit=20, symmetric=None, mark=None,
                 list=False):
    """The scan's planar regions at once, grown from the flattest places outward (local normal within maxDeg (15) of the region's
    plane, within ~2.5 maxRms (0.05 mm) of it); regions under minArea (default: a square 2 % of the diagonal on a side) are given
    back. Returns found, considered, claimed, noise, maxRms, regions largest first (at most limit): id, normal, point, sigma, area,
    box, count, axis / at (square to a world axis), curved {sagitta} (a strip of a curved surface) and run, neighbours [{id, deg,
    smooth}] (smooth false: a crease), mirror {id | "self", deg, mm} with symmetric (a plane: "XY" / "YZ" / "XZ", an element,
    {point, normal}, or "symmetry"). curvedRuns [{run, regions, along?, cylinder?, note}] join strips into surfaces. mark=id or
    [ids] marks those regions' vertices and answers {found, marked, region(s)} (list=True adds the list). The same call gives the
    same ids."""
    if kind != "plane":
        raise ValueError("kind: 'plane' only")
    m = C.mesh(d, mesh)
    med = m.noise
    W = _work(m)
    V = W.V
    LN, LS = W.smooth_normals
    VA = W.va
    E, _ = W.edges
    diag = m.diag
    minArea = (0.02 * diag) ** 2 if minArea is None else float(minArea)
    ok = np.ones(len(V), bool) if box is None else _in_box(V, _box(box))
    considered = int(ok[:W.n_orig].sum())
    cosmax = math.cos(math.radians(maxDeg))
    dtol = 2.5 * max(maxRms, med)
    label = np.full(len(V), -1, np.int64)
    tried = np.zeros(len(V), bool)
    seeds = np.flatnonzero(ok & (LS <= maxRms))
    seeds = seeds[np.lexsort((seeds, LS[seeds]))]
    regions = []
    for s in seeds:
        if label[s] != -1 or tried[s]:
            continue
        rid = len(regions)
        idx = _grow_region(s, V, LN, ok, label, rid, W, cosmax, dtol)
        area = VA[idx].sum()
        bad = area < minArea or len(idx) < 6
        if not bad:
            _, nfit, _ = _plane_fit(V[idx], VA[idx])
            mn = _unit(LN[idx].sum(0))
            bad = abs(nfit @ mn) < cosmax
        if bad:
            label[idx] = -1
            tried[idx] = True
            continue
        regions.append(idx)
    if regions:
        planes = [_plane_fit(V[idx], VA[idx])[:2] for idx in regions]
        a_, b_ = E[:, 0], E[:, 1]
        cand_v = np.r_[b_[(label[a_] >= 0) & (label[b_] < 0)], a_[(label[b_] >= 0) & (label[a_] < 0)]]
        cand_r = np.r_[label[a_[(label[a_] >= 0) & (label[b_] < 0)]], label[b_[(label[b_] >= 0) & (label[a_] < 0)]]]
        keep = ok[cand_v]
        cand_v, cand_r = cand_v[keep], cand_r[keep]
        Cc = np.array([p_[0] for p_ in planes])
        Nn = np.array([p_[1] for p_ in planes])
        dist = np.abs(np.einsum("ij,ij->i", V[cand_v] - Cc[cand_r], Nn[cand_r]))
        order = np.lexsort((dist, cand_v))
        cand_v, cand_r, dist = cand_v[order], cand_r[order], dist[order]
        first = np.r_[True, cand_v[1:] != cand_v[:-1]] if len(cand_v) else np.zeros(0, bool)
        take = first & (dist <= dtol)
        label[cand_v[take]] = cand_r[take]
        for rid in np.unique(cand_r[take]):
            regions[rid] = np.r_[regions[rid], cand_v[take][cand_r[take] == rid]]
    stats = [_region_stats(idx, V, LN, VA, med) for idx in regions]
    inreg = np.zeros(len(V), bool)
    TA = W.tri_areas
    TN = W.tri_normals
    cos_tri = math.cos(math.radians(max(2 * maxDeg, 30)))
    for st, idx in zip(stats, regions):
        ring = np.unique(W.neighbours(idx))
        ring = ring[np.abs((V[ring] - st["point"]) @ st["normal"]) <= dtol]
        inreg[:] = False
        inreg[idx] = True
        inreg[ring] = True
        tri = inreg[W.F].all(1) & (TN @ st["normal"] >= cos_tri)
        st["area"] = float(TA[tri].sum())
    order = sorted(range(len(regions)), key=lambda i: -stats[i]["area"])
    newid = np.empty(len(regions), np.int64)
    newid[order] = np.arange(len(regions))
    lab = np.where(label >= 0, newid[np.maximum(label, 0)], -1) if len(regions) else label
    regions = [regions[i] for i in order]
    stats = [stats[i] for i in order]
    claimed = int((lab[:W.n_orig] >= 0).sum())
    # neighbours: labels spread a few rings into the unclaimed bands between regions
    edge = W.median_edge
    rings = int(np.clip(round(0.015 * diag / max(edge, 1e-9)), 3, 12))
    L2 = lab.copy()
    dist = np.where(lab >= 0, 0, -1)
    a, b = E[:, 0], E[:, 1]
    for k in range(1, rings + 1):
        ma = (L2[a] >= 0) & (L2[b] < 0)
        mb = (L2[b] >= 0) & (L2[a] < 0)
        if not (ma.any() or mb.any()):
            break
        L2[b[ma]] = L2[a[ma]]
        dist[b[ma]] = k
        L2[a[mb]] = L2[b[mb]]
        dist[a[mb]] = k
    pe = (L2[a] >= 0) & (L2[b] >= 0) & (L2[a] != L2[b])
    pa, pb = L2[a[pe]], L2[b[pe]]
    gap = dist[a[pe]] + dist[b[pe]]
    nbr = {}
    for x, y, g in zip(np.minimum(pa, pb).tolist(), np.maximum(pa, pb).tolist(), gap.tolist()):
        cnt, gmin = nbr.get((x, y), (0, 99))
        nbr[(x, y)] = (cnt + 1, min(gmin, int(g)))
    adj = {i: [] for i in range(len(regions))}
    smooth_pairs = []
    for (x, y), (cnt, gmin) in nbr.items():
        if cnt < 3:
            continue
        dg = math.degrees(math.acos(np.clip(stats[x]["normal"] @ stats[y]["normal"], -1, 1)))
        smooth = bool(gmin <= 2 and dg <= 2 * maxDeg and (stats[x]["curved"] or stats[y]["curved"]))
        adj[x].append((y, dg, smooth))
        adj[y].append((x, dg, smooth))
        if smooth:
            smooth_pairs.append((x, y))
    parent = [*range(len(regions))]

    def find(i):
        while parent[i] != i:
            parent[i] = parent[parent[i]]
            i = parent[i]
        return i
    for x, y in smooth_pairs:
        parent[find(x)] = find(y)
    groups = {}
    for i in range(len(regions)):
        groups.setdefault(find(i), []).append(i)
    runs = []
    run_of = {}
    for g in sorted(groups.values(), key=lambda g: -sum(stats[i]["area"] for i in g)):
        if not any(stats[i]["curved"] for i in g):
            continue
        rn = len(runs) + 1
        for i in g:
            run_of[i] = rn
        runs.append(_curved_run(rn, g, regions, stats, V, maxRms, med))
    mirror = {}
    if symmetric is not None:
        po, pn = _mirror_plane(d, m, symmetric)
        for i, st in enumerate(stats):
            n2 = st["normal"] - 2 * (st["normal"] @ pn) * pn
            c2 = st["point"] - 2 * ((st["point"] - po) @ pn) * pn
            size = float(np.linalg.norm(st["hi"] - st["lo"]))
            best = None
            for j, sj in enumerate(stats):
                dg = math.degrees(math.acos(np.clip(n2 @ sj["normal"], -1, 1)))
                if dg > 5:
                    continue
                mm = abs((c2 - sj["point"]) @ sj["normal"])
                far = np.linalg.norm(c2 - sj["point"])
                sz = max(size, float(np.linalg.norm(sj["hi"] - sj["lo"])))
                if far > 0.5 * sz + 2 or mm > max(1.0, 0.02 * diag):
                    continue
                score = dg / 5 + mm + 0.1 * far
                if best is None or score < best[0]:
                    best = (score, j, dg, mm)
            if best:
                mirror[i] = {"id": "self" if best[1] == i else best[1] + 1, "deg": _r(best[2], 2), "mm": _r(best[3], 3)}

    def reg(i):
        st = stats[i]
        e = {"id": i + 1, "normal": _r(st["normal"], 4), "point": _r(st["point"], 3), "sigma": _r(st["sigma"], 4),
             "area": _r(st["area"], 1), "box": {"min": _r(st["lo"], 2), "max": _r(st["hi"], 2)},
             "count": int((regions[i] < W.n_orig).sum())}
        k = int(np.argmax(np.abs(st["normal"])))
        if abs(st["normal"][k]) > 0.995:
            e["axis"] = ("+" if st["normal"][k] > 0 else "-") + "XYZ"[k]
            e["at"] = _r(st["point"][k], 3)
        if st["curved"]:
            e["curved"] = {"sagitta": _r(st["sagitta"], 3)}
        if i in run_of:
            e["run"] = run_of[i]
        nb = sorted(adj[i], key=lambda t: t[1])
        e["neighbours"] = [{"id": j + 1, "deg": _r(dg, 1), "smooth": sm} for j, dg, sm in nb if j < limit or dg <= 35]
        if i in mirror:
            e["mirror"] = mirror[i]
        return e
    out = {"found": len(regions), "considered": considered, "claimed": claimed, "noise": _r(med, 4), "maxRms": maxRms,
           "minArea": _r(minArea, 1)}
    if mark is not None:
        ids = [mark] if isinstance(mark, (int, np.integer)) else [int(x) for x in mark]
        bad = [x for x in ids if not 1 <= x <= len(regions)]
        if bad:
            raise ValueError("no region %s (found %d)" % (bad, len(regions)))
        idx = np.concatenate([regions[x - 1] for x in ids])
        idx = idx[idx < W.n_orig]
        out["marked"] = C.set_marks(d, m.name, idx)
        out["region"] = reg(ids[0] - 1) if len(ids) == 1 else [reg(x - 1) for x in ids]
        if not list:
            return out
    out["regions"] = [reg(i) for i in range(min(limit, len(regions)))]
    out["curvedRuns"] = runs
    return out


def _curved_run(rn, g, regions, stats, V, maxRms, noise):
    idx = np.concatenate([regions[i] for i in g])
    N = np.array([stats[i]["normal"] for i in g])
    w = np.array([stats[i]["area"] for i in g])
    M = (N * w[:, None]).T @ N / max(w.sum(), 1e-12)
    ev, evec = np.linalg.eigh(M)
    dvec = evec[:, 0]
    run = {"run": rn, "regions": [i + 1 for i in sorted(g)], "area": _r(float(w.sum()), 1)}
    off = math.degrees(math.asin(min(1.0, math.sqrt(max(ev[0], 0)))))
    spread = math.degrees(math.acos(np.clip((N @ _unit((N * w[:, None]).sum(0))).min(), -1, 1))) * 2
    if off < 3 and (len(g) == 1 or ev[1] > 4 * max(ev[0], 1e-9)):
        k = int(np.argmax(np.abs(dvec)))
        if abs(dvec[k]) > 0.995:
            dvec = np.eye(3)[k] * np.sign(dvec[k])
        dvec = dvec if dvec[np.argmax(np.abs(dvec))] > 0 else -dvec
        run["along"] = _r(dvec, 4)
        u, v = _perp(dvec)
        P = V[idx]
        Q = np.c_[P @ u, P @ v]
        cen, r, rms, mx = _circle2(Q)
        tol = max(2 * maxRms, 2 * noise)
        if rms <= tol and r < 50 * np.ptp(Q, 0).max():
            h = P @ dvec
            Cp = cen[0] * u + cen[1] * v + h.mean() * dvec
            run["cylinder"] = {"axis": _r(dvec, 4), "point": _r(Cp, 3), "radius": _r(r, 3), "rms": _r(rms, 4), "spanDeg": _r(spread, 0)}
            run["note"] = ("one cylinder R%.2f along %s: mark regions %s and fit a cylinder (element_fit_marked), or revolve / extrude a "
                           "circle" % (r, _r(dvec, 3), run["regions"]))
        else:
            run["note"] = ("an extruded profile along %s (normals all square to it): cut a section square to it, fit the profile, "
                           "extrude along it" % _r(dvec, 3))
    else:
        run["note"] = ("freeform (curves both ways, normals spread %.0f deg): sections across it, then sweep / loft; or "
                       "scan_fit_surface for a quadric" % spread)
    return run


# =========================================================================== scan_draft

def scan_draft(d, mesh, pull, box=None, nearDeg=10.0, patches=12, minArea=1.0, split=None):
    """The scan's walls running near a pull direction (a mould's opening) as patches, each with draftDeg (its lean off the pull:
    positive where it faces partly along the pull, negative a back draft), sigmaDeg, spreadDeg, area, count, centroid, box, facing,
    turnDeg and round (a boss's or hole's round side, with radius / center / hole). split: a plane no patch reaches across
    ("symmetry", "XY", "YZ", "XZ", an element, {point, normal}); each patch then has side +1 / -1."""
    m0 = C.mesh(d, mesh)
    m = _work(m0)
    p = _unit(pull)
    LN, LS = m.smooth_normals
    VA = m.va
    E, _ = m.edges
    s = LN @ p
    wall = np.abs(s) <= math.sin(math.radians(nearDeg))
    wall &= LS <= max(4 * float(np.median(LS)), 0.01)
    if box is not None:
        wall &= _in_box(m.V, _box(box))
    side = np.zeros(len(m.V), np.int8)
    if split is not None:
        po, pn = _mirror_plane(d, m0, split)
        side = np.where((m.V - po) @ pn >= 0, 1, -1).astype(np.int8)
    u, v = _perp(p)
    k = int(np.argmax(np.abs(p)))
    if abs(p[k]) > 0.99:
        ax = [(1, 2), (2, 0), (0, 1)][k]
        u, v = np.eye(3)[ax[0]], np.eye(3)[ax[1]]
    H = LN - np.outer(s, p)
    H /= np.maximum(np.linalg.norm(H, axis=1), 1e-12)[:, None]
    az = np.arctan2(H @ v, H @ u)
    a, b = E[:, 0], E[:, 1]
    ce = wall[a] & wall[b] & (side[a] == side[b]) & (np.einsum("ij,ij->i", H[a], H[b]) > math.cos(math.radians(25)))
    n = len(m.V)
    comp = C.components(n, a[ce], b[ce])
    widx = np.flatnonzero(wall)
    out_p = []
    cos20 = math.cos(math.radians(20))
    lab = np.full(n, -1, np.int64)
    for cid in np.unique(comp[widx]):
        cv = widx[comp[widx] == cid]
        if VA[cv].sum() < minArea:
            continue
        hist = np.bincount(((az[cv] + math.pi) / (2 * math.pi) * 36).astype(int) % 36, weights=VA[cv], minlength=36)
        if (hist > 0).sum() >= 32:
            P = m.V[cv]
            Q = np.c_[P @ u, P @ v]
            cen, r, rms, _ = _circle2(Q)
            if rms < max(0.15, 0.05 * r):
                out_p.append(_draft_patch(m, cv, s, H, az, VA, p, u, v, side, round_=(cen, r, rms)))
                continue
        sub_ok = np.zeros(n, bool)
        sub_ok[cv] = True
        order = cv[np.argsort(-VA[cv], kind="stable")]
        for seed in order:
            if lab[seed] != -1:
                continue
            lab[seed] = len(out_p) + 100000
            mem = [np.array([seed])]
            mean = H[seed].copy()
            front = np.array([seed])
            while len(front):
                nb = np.unique(m.neighbours(front))
                nb = nb[sub_ok[nb] & (lab[nb] == -1)]
                mu = _unit(mean) if np.linalg.norm(mean) > 1e-12 else H[seed]
                nb = nb[H[nb] @ mu >= cos20]
                if not len(nb):
                    break
                lab[nb] = 1
                mem.append(nb)
                mean += (H[nb] * VA[nb][:, None]).sum(0)
                front = nb
            idx = np.concatenate(mem)
            if VA[idx].sum() >= minArea:
                out_p.append(_draft_patch(m, idx, s, H, az, VA, p, u, v, side))
    out_p.sort(key=lambda e: -e["area"])
    for i, e in enumerate(out_p):
        e["id"] = i + 1
    return {"pull": _r(p, 4), "nearDeg": nearDeg, "wallArea": _r(VA[wall].sum(), 1), "found": len(out_p), "patches": out_p[:patches]}


def _draft_patch(m, idx, s, H, az, VA, p, u, v, side, round_=None):
    w = VA[idx]
    dg = np.degrees(np.arcsin(np.clip(s[idx], -1, 1)))
    mean = float((dg * w).sum() / w.sum())
    sd = float(np.sqrt((w * (dg - mean) ** 2).sum() / w.sum()))
    f = (H[idx] * w[:, None]).sum(0)
    fn = np.linalg.norm(f)
    facing = f / fn if fn > 1e-9 else np.zeros(3)
    a0 = math.atan2(facing @ v, facing @ u)
    da = (az[idx] - a0 + math.pi) % (2 * math.pi) - math.pi
    turn = float(np.degrees(np.percentile(da, 98) - np.percentile(da, 2)))
    P = m.V[idx]
    e = {"draftDeg": _r(mean, 2), "sigmaDeg": _r(sd, 2), "spreadDeg": _r(np.percentile(dg, 95) - np.percentile(dg, 5), 2),
         "area": _r(w.sum(), 1), "count": int((idx < getattr(m, "n_orig", len(m.V))).sum()), "centroid": _r(P.mean(0), 2),
         "box": {"min": _r(P.min(0), 2), "max": _r(P.max(0), 2)}, "facing": _r(facing, 3), "turnDeg": _r(turn, 1),
         "round": round_ is not None}
    k = int(np.argmax(np.abs(facing)))
    if round_ is None and abs(facing[k]) > 0.985:
        e["faces"] = ("+" if facing[k] > 0 else "-") + "XYZ"[k]
    if round_ is None and turn < 10 and len(idx) >= 6:
        c, nrm, _ = _plane_fit(P, w)
        if nrm @ facing < 0:
            nrm = -nrm
        e["draftDeg"] = _r(math.degrees(math.asin(np.clip(nrm @ p, -1, 1))), 2)
    if round_ is not None:
        cen, r, rms = round_
        h = (P @ p).mean()
        e["radius"] = _r(r, 3)
        e["center"] = _r(cen[0] * u + cen[1] * v + h * p, 2)
        e["turnDeg"] = 360.0
        Cc = cen[0] * u + cen[1] * v
        radial = P - np.outer(P @ p, p) - Cc
        e["hole"] = bool(np.einsum("ij,ij->i", radial, H[idx]).mean() < 0)
    if side.any():
        e["side"] = int(np.sign(side[idx].sum()))
    return e


# =========================================================================== scan_fit_surface

def scan_fit_surface(d, mesh, vertices=None, box=None, normal=None, model="best", limit=20000, marked=False):
    """A patch measured as a surface: heights over the patch's own best plane fitted as plane (a + b u + c v), bilinear (+ d u v) and
    quadric (+ d u^2 + e u v + f v^2, with curvature {k1, k2, r1, r2, axis1, axis2, shape: dome | saddle | cylinder | flat}), each with
    coefficients, rms, worst. Points: vertices=[i...], box (+ normal={dir, withinDeg (30)}), or marked=True. model="best" fits all and
    names the simplest within a tenth of the lowest rms. At least 7 points; at most limit, spread evenly."""
    m = C.mesh(d, mesh)
    vn = m.vn
    if marked:
        idx = C.marks(d, m.name)
    elif vertices is not None:
        idx = np.asarray(vertices, np.int64)
    elif box is not None:
        idx = np.flatnonzero(_in_box(m.V, _box(box)))
        nf = _normal_filter(normal)
        if nf is not None:
            idx = idx[vn[idx] @ nf[0] >= math.cos(math.radians(nf[1]))]
    else:
        raise ValueError("give vertices, box or marked=True")
    if len(idx) < 7:
        raise ValueError("%d points: a surface fit needs 7 at least" % len(idx))
    step = max(1, int(math.ceil(len(idx) / limit)))
    idx = idx[::step]
    P = m.V[idx]
    c, n, _ = _plane_fit(P)
    if n @ vn[idx].sum(0) < 0:
        n = -n
    D = P - c
    w_, ev = np.linalg.eigh(np.cov(D.T))
    u = _unit(ev[:, 2] - (ev[:, 2] @ n) * n)
    v = np.cross(n, u)
    uu, vv, hh = D @ u, D @ v, D @ n
    one = np.ones_like(uu)
    cols = {"plane": [one, uu, vv], "bilinear": [one, uu, vv, uu * vv], "quadric": [one, uu, vv, uu * uu, uu * vv, vv * vv]}
    models = ["plane", "bilinear", "quadric"] if model == "best" else [model]
    fits = {}
    for mk in models:
        X = np.column_stack(cols[mk])
        co = np.linalg.lstsq(X, hh, rcond=None)[0]
        res = hh - X @ co
        fits[mk] = {"coefficients": _r(co, 6), "rms": _r(np.sqrt(np.mean(res ** 2)), 4), "worst": _r(np.abs(res).max(), 4)}
        if mk == "quadric":
            fits[mk]["curvature"] = _quadric_curvature(co, u, v, n)
    out = {"points": int(len(idx)), "step": step, "frame": {"origin": _r(c, 3), "normal": _r(n, 5), "basisU": _r(u, 5), "basisV": _r(v, 5)},
           "extent": _r([np.ptp(uu), np.ptp(vv)], 2)}
    out.update(fits)
    if model == "best":
        lo = min(f["rms"] for f in fits.values())
        out["best"] = next(k for k in models if fits[k]["rms"] <= lo * 1.1 + 1e-9)
    return out


def _quadric_curvature(co, u, v, n):
    a, b, c, dd, e, f = co
    g2 = 1 + b * b + c * c
    I1 = np.array([[1 + b * b, b * c], [b * c, 1 + c * c]])
    II = np.array([[2 * dd, e], [e, 2 * f]]) / math.sqrt(g2)
    Sop = np.linalg.solve(I1, II)
    ks, vecs = np.linalg.eig(Sop)
    ks, vecs = ks.real, vecs.real
    order = np.argsort(-np.abs(ks))
    ks, vecs = ks[order], vecs[:, order]
    axes = []
    for i in range(2):
        w = vecs[0, i] * (u + b * n) + vecs[1, i] * (v + c * n)
        axes.append(_r(_unit(w), 4))
    k1, k2 = float(ks[0]), float(ks[1])
    big = max(abs(k1), 1e-12)
    if abs(k1) < 1e-4:
        shape = "flat"
    elif abs(k2) < 0.15 * big:
        shape = "cylinder"
    elif k1 * k2 > 0:
        shape = "dome"
    else:
        shape = "saddle"

    def rr(k):
        return None if abs(k) < 1e-5 else _r(1 / abs(k), 3)
    return {"k1": _r(k1, 6), "k2": _r(k2, 6), "r1": rr(k1), "r2": rr(k2), "axis1": axes[0], "axis2": axes[1], "shape": shape}


# =========================================================================== scan_heightmap

def _relief(G, smooth_cells):
    """Height less a Gaussian-weighted local plane fit (sigma in cells)."""
    valid = np.isfinite(G)
    rows, cols = G.shape
    J, I = np.mgrid[0:rows, 0:cols].astype(float)
    I -= cols / 2
    J -= rows / 2
    h = np.where(valid, G, 0.0)
    w = valid.astype(float)
    M = {k: _gauss(w * x, smooth_cells) for k, x in {"1": np.ones_like(h), "u": I, "v": J, "uu": I * I, "uv": I * J, "vv": J * J,
                                                     "h": h, "uh": I * h, "vh": J * h}.items()}
    A = np.stack([np.stack([M["1"], M["u"], M["v"]], -1), np.stack([M["u"], M["uu"], M["uv"]], -1),
                  np.stack([M["v"], M["uv"], M["vv"]], -1)], -2)
    B = np.stack([M["h"], M["uh"], M["vh"]], -1)
    det = np.linalg.det(A)
    good = valid & (np.abs(det) > 1e-9 * np.maximum(M["1"], 1e-12) ** 3)
    base = np.full(G.shape, np.nan)
    if good.any():
        sol = np.linalg.solve(A[good], B[good][..., None])[..., 0]
        base[good] = sol[:, 0] + sol[:, 1] * I[good] + sol[:, 2] * J[good]
    flat = valid & ~good & (M["1"] > 1e-12)
    base[flat] = M["h"][flat] / M["1"][flat]
    return G - base


def _levels(vals, cells_uv, cell, gap, total_valued):
    order = np.argsort(vals)
    sv = vals[order]
    cut = np.flatnonzero(np.diff(sv) > gap)
    bounds = np.r_[0, cut + 1, len(sv)]
    minc = max(2, int(0.003 * len(sv)))
    out, stray = [], 0
    for s, e in zip(bounds[:-1], bounds[1:]):
        if e - s < minc:
            stray += e - s
            continue
        sel = order[s:e]
        x = vals[sel]
        UV = cells_uv[sel]
        out.append({"height": _r(np.median(x), 3), "sigma": _r(np.std(x), 4), "range": [_r(x.min(), 3), _r(x.max(), 3)],
                    "cells": int(e - s), "area": _r((e - s) * cell * cell, 1), "sharePct": _r(100.0 * (e - s) / max(total_valued, 1), 1),
                    "box": {"min": _r(UV.min(0) - cell / 2, 2), "max": _r(UV.max(0) + cell / 2, 2)}})
    out.sort(key=lambda L: -L["cells"])
    return out, stray


def _bodies_signed(d, mesh_id, P):
    """Signed distance of points to the design's solid (non-mesh) bodies (+ outside): the nearest of fine samples of their surfaces,
    then exactly to that sample's triangle."""
    others = [b["id"] for b in d.bodies if b["id"] != mesh_id and b.get("kind") != "mesh"]
    if not others:
        raise ValueError("of='deviation' needs design bodies to measure against")
    best = np.full(len(P), np.inf)
    sign = np.ones(len(P))
    for bid in others:
        bm = C.mesh(d, bid)
        n = int(np.clip(bm.tri_areas.sum() / 0.01, 20000, 400000))
        S, T = bm.samples(n)
        g = C.Grid(S)
        _, j = g.nearest(P)
        t = T[j]
        A, B, Cc = (bm.V[bm.F[t, i]] for i in range(3))
        X = np.array([C.closest_on_triangles(P[i], A[i:i + 1], B[i:i + 1], Cc[i:i + 1])[0] for i in range(len(P))])
        dd = np.linalg.norm(P - X, axis=1)
        sg = np.where(np.einsum("ij,ij->i", P - X, bm.tri_normals[t]) >= 0, 1.0, -1.0)
        better = dd < best
        best[better] = dd[better]
        sign[better] = sg[better]
    return best * sign


def scan_heightmap(d, mesh, box=None, axis="-z", plane=None, flip=False, of="height", smooth=None, cell=None, grid=None, levels=False,
                   gap=None, slopeDeg=10.0, picture=False, path=None):
    """Where the scan is first met looking along an axis ("-z", the default: the top from above; "+z" from below; +-x, +-y) or square
    onto a plane ("XY" / "YZ" / "XZ", a plane element or construction plane, {origin, normal (the side looked from), u?}; flip looks from
    behind), over a grid of at most 1600 cells. of: "height" (axis mode: the world coordinate along the axis; plane mode: along its
    normal), "deviation" (signed distance of each hit to the design's solid bodies, + outside) or "relief" (height less a local plane
    fit within `smooth` mm, 3 cells by default). Returns cell, origin [u0, v0], cols, rows, grid (rows from low v up, None where
    nothing is hit; grid[r][c] sits at u0 + (c + 1/2) cell, v0 + (r + 1/2) cell), min, max, hit, valued, frame {origin, u, v, normal}.
    box: world {min, max} in axis mode; with plane [u, v, h] or {"world": {min, max}}. levels=True gives levels instead of the grid:
    {height, sigma, range, cells, area, sharePct, box} largest first, with gap, noise, sloped (cells steeper than slopeDeg left out)
    and ramps. picture=True writes a PNG -> {"picture": path}; grid=False gives the picture alone (up to 160 cells a side)."""
    m = C.mesh(d, mesh)
    fr = _view(d, axis=axis, plane=plane, flip=flip)
    if grid is None:
        grid = not levels
    pic_only = grid is False and not levels
    if pic_only:
        picture = True
    hm = _first_hits(m, fr, box, cell=cell, max_cells=160 * 160 if pic_only else 1600, side_max=160)
    G, T = hm["h"], hm["tri"]
    cellsz, cols, rows, u0, v0 = hm["cell"], hm["cols"], hm["rows"], hm["u0"], hm["v0"]
    hitmask = np.isfinite(G)
    notes = list(hm["notes"])
    vsign = fr["vsign"]
    if of == "height":
        Val = G * vsign
    elif of == "relief":
        sc = (smooth / cellsz) if smooth else 3.0
        Val = _relief(G, sc)
    elif of == "deviation":
        Val = np.full(G.shape, np.nan)
        rr, cc = np.nonzero(hitmask)
        if len(rr):
            uu = u0 + (cc + 0.5) * cellsz
            vv = v0 + (rr + 0.5) * cellsz
            P = fr["o"] + uu[:, None] * fr["U"] + vv[:, None] * fr["V"] + G[rr, cc][:, None] * fr["N"]
            Val[rr, cc] = _bodies_signed(d, m.name, P)
        elif not [b for b in d.bodies if b["id"] != m.name and b.get("kind") != "mesh"]:
            raise ValueError("of='deviation' needs design bodies to measure against")
    else:
        raise ValueError("of: height | deviation | relief")
    valued = np.isfinite(Val)
    out = {"of": of, "cell": _r(cellsz, 4), "origin": [_r(u0, 3), _r(v0, 3)], "cols": cols, "rows": rows, "hit": int(hitmask.sum()),
           "valued": int(valued.sum())}
    if fr["mode"] == "axis":
        out["axis"] = fr["axis"]
        out["uv"] = list(fr["names"])
    out["frame"] = {"origin": _r(fr["o"], 3), "u": _r(fr["U"], 5), "v": _r(fr["V"], 5), "normal": _r(fr["N"], 5)}
    if valued.any():
        out["min"] = _r(np.nanmin(Val), 3)
        out["max"] = _r(np.nanmax(Val), 3)
    if hitmask.sum() < 0.1 * cols * rows:
        U, V, H = hm["UVH"]
        out["scanLies"] = {"u": [_r(U.min(), 2), _r(U.max(), 2)], "v": [_r(V.min(), 2), _r(V.max(), 2)], "h": [_r(H.min(), 2), _r(H.max(), 2)]}
        notes.append("few cells meet the scan: see scanLies for where it lies in this frame")
    if levels:
        med = m.noise
        gap_ = gap if gap else max(0.1, 4 * med)
        use = valued.copy()
        sloped = 0
        slope = None
        steep = np.zeros(G.shape, bool)
        if of == "height" and slopeDeg < 90:
            tn = m.tri_normals
            slope = np.full(G.shape, np.nan)
            slope[hitmask] = np.degrees(np.arccos(np.clip(np.abs(tn[T[hitmask]] @ fr["N"]), 0, 1)))
            sm = _nanmedian3(np.where(hitmask, slope, np.nan))
            steep = hitmask & (sm > slopeDeg)
            sloped = int(steep.sum())
            use &= ~steep
        rr, cc = np.nonzero(use)
        UV = np.c_[u0 + (cc + 0.5) * cellsz, v0 + (rr + 0.5) * cellsz]
        lv, stray = _levels(Val[rr, cc], UV, cellsz, gap_, int(valued.sum()))
        out["levels"] = lv
        out["gap"] = _r(gap_, 3)
        out["noise"] = _r(med, 4)
        out["sloped"] = sloped
        if stray:
            out["stray"] = int(stray)
        if sloped:
            labs, nl = _label(steep)
            ramps = []
            for i in range(1, nl + 1):
                mk = labs == i
                if mk.sum() < 3:
                    continue
                x = Val[mk]
                ramps.append({"cells": int(mk.sum()), "from": _r(np.nanmin(x), 3), "to": _r(np.nanmax(x), 3),
                              "slopeDeg": _r(np.nanmedian(slope[mk]), 1)})
            ramps.sort(key=lambda r: -r["cells"])
            out["ramps"] = ramps[:6]
    if grid:
        out["grid"] = [[None if not np.isfinite(x) else round(float(x), 2) for x in row] for row in Val]
    if picture:
        out["picture"] = _heightmap_picture(d, Val, of, path)
    if notes:
        out["notes"] = notes
    return out


def _heightmap_picture(d, Val, of, path):
    img = C.colormap(Val, diverging=of in ("deviation", "relief"))[::-1]     # row 0 is low v: the picture's bottom
    k = max(1, int(480 // max(img.shape[:2])))
    img = np.repeat(np.repeat(img, k, 0), k, 1)
    return C.write_png(_picture_path(d, "heightmap-%s" % of, path), img)


# =========================================================================== scan_outline

def _slab_sections(m, fr, box, u0, v0, cell, cols, rows, H):
    """Filled sections at a few heights through a box's slab: walls square to the view project to nothing."""
    world = isinstance(box, dict) and "world" in box
    lo, hi = _box(box)
    if fr["mode"] == "axis" and not world:
        k = fr["k"]
        hs = sorted([lo[k] * fr["vsign"], hi[k] * fr["vsign"]])
    elif world:
        corners = np.array([[x, y, z] for x in (lo[0], hi[0]) for y in (lo[1], hi[1]) for z in (lo[2], hi[2])])
        hh = (corners - fr["o"]) @ fr["N"]
        hs = [hh.min(), hh.max()]
    else:
        hs = [lo[2], hi[2]]
    hs = [max(hs[0], H.min()), min(hs[1], H.max())]
    occ = np.zeros((rows, cols), bool)
    if hs[1] <= hs[0]:
        return occ
    for t in np.linspace(hs[0], hs[1], 7)[1:-1].tolist() + [hs[0] + 1e-3, hs[1] - 1e-3]:
        o = fr["o"] + t * fr["N"]
        loops = slice_mesh(m.V, m.F, o, fr["U"], fr["V"])
        closed = [L for L in loops if _is_closed(L)]
        if closed:
            occ |= _fill_loops(closed, u0, v0, cell, cols, rows)
    return occ


def _fill_loops(loops, u0, v0, cell, cols, rows):
    """Even-odd fill of closed 2D loops on a cell grid (cell centres), by scanlines."""
    A = np.concatenate([L[:-1] for L in loops])
    B = np.concatenate([L[1:] for L in loops])
    y0, y1 = np.minimum(A[:, 1], B[:, 1]), np.maximum(A[:, 1], B[:, 1])
    rlo = np.maximum(np.ceil((y0 - v0) / cell - 0.5).astype(np.int64), 0)
    rhi = np.minimum(np.ceil((y1 - v0) / cell - 0.5).astype(np.int64) - 1, rows - 1)
    cnt = np.maximum(rhi - rlo + 1, 0)
    occ = np.zeros((rows, cols + 1), np.int64)
    if cnt.sum() == 0:
        return occ[:, :cols] > 0
    e = np.repeat(np.arange(len(A)), cnt)
    r = rlo[e] + np.arange(cnt.sum()) - np.repeat(np.cumsum(cnt) - cnt, cnt)
    yc = v0 + (r + 0.5) * cell
    t = (yc - A[e, 1]) / (B[e, 1] - A[e, 1])
    x = A[e, 0] + t * (B[e, 0] - A[e, 0])
    k = np.clip(np.ceil((x - u0) / cell - 0.5).astype(np.int64), 0, cols)
    np.add.at(occ, (r, k), 1)
    return (np.cumsum(occ, axis=1)[:, :cols] % 2) == 1


def _seg_dist(P, sg):
    A, B = np.asarray(sg["p0"], float), np.asarray(sg["p1"], float)
    if sg["kind"] == "line":
        dv = B - A
        tt = ((P - A) @ dv) / max(dv @ dv, 1e-18)
        t = np.clip(tt, 0, 1)
        inside = (tt >= 0) & (tt <= 1)
        return np.linalg.norm(P - (A + t[:, None] * dv), axis=1), inside
    Cc, r = np.asarray(sg["center"], float), sg["r"]

    def ang(Q):
        return np.arctan2(Q[..., 1] - Cc[1], Q[..., 0] - Cc[0])
    a0, a1, am = ang(A), ang(B), ang(np.asarray(sg["mid"], float))
    tw = 2 * np.pi
    sweep = (a1 - a0) % tw
    if (am - a0) % tw <= sweep:
        start, span = a0, sweep
    else:
        start, span = a1, tw - sweep
    inside = ((ang(P) - start) % tw) <= span
    dr = np.abs(np.linalg.norm(P - Cc, axis=1) - r)
    de = np.minimum(np.linalg.norm(P - A, axis=1), np.linalg.norm(P - B, axis=1))
    return np.where(inside, dr, de), inside


def _arc_from(Q, A, B):
    cen, r, rms, mx = _circle2(Q)
    M = Q[len(Q) // 2]
    M = cen + r * (M - cen) / max(np.linalg.norm(M - cen), 1e-12)
    return {"kind": "arc", "p0": list(A), "p1": list(B), "center": cen.tolist(), "r": r, "mid": M.tolist()}, mx


def _ordered(P, pts):
    """Indices into a closed outline, in order along it from just after the widest gap (a run that wraps round the start stays whole)."""
    pts = np.sort(pts)
    if len(pts) < 2:
        return pts
    gaps = np.diff(np.r_[pts, pts[0] + len(P)])
    k = int(np.argmax(gaps))
    return np.roll(pts, -(k + 1))


def _absorb_lines(P, segs, tol):
    """A corner round split into an arc and short lines (cc.scan.fit_loop allows them within its tolerance) is one arc again: each arc
    takes a neighbouring line shorter than three times its radius when one circle holds them both within tol."""
    changed = True
    while changed and len(segs) >= 4:
        changed = False
        D = np.stack([_seg_dist(P, sg)[0] for sg in segs], 1)
        owner = np.argmin(D, 1)
        n = len(segs)
        for i in range(n):
            if segs[i]["kind"] != "arc":
                continue
            for j, after in (((i + 1) % n, True), ((i - 1) % n, False)):
                sj = segs[j]
                if sj["kind"] != "line" or np.linalg.norm(np.subtract(sj["p1"], sj["p0"])) >= 3 * segs[i]["r"]:
                    continue
                pts = _ordered(P, np.flatnonzero((owner == i) | (owner == j)))
                if len(pts) < 6:
                    continue
                A, B = (segs[i]["p0"], sj["p1"]) if after else (sj["p0"], segs[i]["p1"])
                new, mx = _arc_from(P[pts], np.asarray(A, float), np.asarray(B, float))
                if mx <= tol:
                    segs[i] = new
                    del segs[j]
                    changed = True
                    break
            if changed:
                break
    return segs


def _tidy_arcs(P, segs, tol):
    """Runs of arcs between two lines become one arc where one holds within tol, and each arc's circle is refitted to its own points."""
    n = len(segs)
    if n < 3:
        return segs
    D = np.stack([_seg_dist(P, sg)[0] for sg in segs], 1)
    owner = np.argmin(D, 1)
    changed = True
    while changed and len(segs) >= 3:
        changed = False
        n = len(segs)
        for i in range(n):
            j = (i + 1) % n
            if segs[i]["kind"] == "arc" and segs[j]["kind"] == "arc":
                pts = np.flatnonzero((owner == i) | (owner == j))
                if len(pts) < 6:
                    continue
                Q = P[pts]
                A, B = np.asarray(segs[i]["p0"]), np.asarray(segs[j]["p1"])
                k0 = int(np.argmin(np.linalg.norm(Q - A, axis=1)))
                Q = np.roll(Q, -k0, 0) if (pts.max() - pts.min()) < len(P) / 2 else Q
                new, mx = _arc_from(Q, A, B)
                if mx <= tol:
                    segs[i] = new
                    del segs[j]
                    D = np.stack([_seg_dist(P, sg)[0] for sg in segs], 1)
                    owner = np.argmin(D, 1)
                    changed = True
                    break
    for i, sg in enumerate(segs):
        if sg["kind"] != "arc":
            continue
        pts = np.flatnonzero(owner == i)
        if len(pts) < 8:
            continue
        Q = P[pts]
        _, inside = _seg_dist(Q, sg)
        Q = Q[inside]
        if len(Q) < 8:
            continue
        k = max(1, len(Q) // 10)
        cen, r, _, _ = _circle2(Q[k:-k] if len(Q) > 3 * k else Q)
        new = dict(sg, center=cen.tolist(), r=r)
        if _seg_dist(Q, new)[0].max() <= _seg_dist(Q, sg)[0].max() + tol / 4:
            segs[i] = new
    return segs


def _line_meet(a0, a1, b0, b1):
    da, db = a1 - a0, b1 - b0
    den = da[0] * db[1] - da[1] * db[0]
    if abs(den) < 1e-12 * max(np.linalg.norm(da) * np.linalg.norm(db), 1e-30):
        return None
    t = ((b0 - a0)[0] * db[1] - (b0 - a0)[1] * db[0]) / den
    return a0 + t * da


def _segments_of(fit):
    'CleanCAD  segments of.'
    if fit["type"] == "slot":
        c0, c1, r = np.asarray(fit["c0"], float), np.asarray(fit["c1"], float), fit["radius"]
        x = _unit(c1 - c0)
        y = np.array([-x[1], x[0]])
        return [{"kind": "line", "p0": (c0 - y * r).tolist(), "p1": (c1 - y * r).tolist()},
                {"kind": "arc", "p0": (c1 - y * r).tolist(), "p1": (c1 + y * r).tolist(), "center": c1.tolist(), "r": r, "mid": (c1 + x * r).tolist()},
                {"kind": "line", "p0": (c1 + y * r).tolist(), "p1": (c0 + y * r).tolist()},
                {"kind": "arc", "p0": (c0 + y * r).tolist(), "p1": (c0 - y * r).tolist(), "center": c0.tolist(), "r": r, "mid": (c0 - x * r).tolist()}]
    segs = []
    for p in fit["pieces"]:
        a, b = np.asarray(p["a"], float), np.asarray(p["b"], float)
        if p["type"] == "line":
            segs.append({"kind": "line", "p0": a.tolist(), "p1": b.tolist()})
        else:
            c, r = np.asarray(p["c"], float), float(p["r"])
            mid = np.asarray(p["m"], float)
            mid = c + r * (mid - c) / max(np.linalg.norm(mid - c), 1e-12)
            segs.append({"kind": "arc", "p0": a.tolist(), "p1": b.tolist(), "center": c.tolist(), "r": r, "mid": mid.tolist()})
    return segs


def _seg_poly(sg, n=24):
    A, B = np.asarray(sg["p0"], float), np.asarray(sg["p1"], float)
    if sg["kind"] == "line":
        return np.array([A, B])
    Cc, r = np.asarray(sg["center"], float), sg["r"]

    def ang(Q):
        return math.atan2(Q[1] - Cc[1], Q[0] - Cc[0])
    a0, a1, am = ang(A), ang(B), ang(np.asarray(sg["mid"], float))
    tw = 2 * math.pi
    sweep = (a1 - a0) % tw
    if (am - a0) % tw > sweep:
        sweep -= tw
    t = a0 + np.linspace(0, 1, n) * sweep
    return Cc + r * np.c_[np.cos(t), np.sin(t)]


def _settle_rounds(P, segs, is_round):
    """Each corner round as a designer draws it: tangent to the two lines it joins, only its radius fitted to the outline's points
    (a free circle on a quarter turn of a staircase outline wanders by a few tenths)."""
    n = len(segs)
    D = np.stack([_seg_dist(P, sg)[0] for sg in segs], 1)
    owner = np.argmin(D, 1)
    for i, sg in enumerate(segs):
        if not is_round[i]:
            continue
        a, b = segs[i - 1], segs[(i + 1) % n]

        def fitted(j, sgj):
            """The line through the points it owns, away from its ends: (point, unit direction p0 -> p1)."""
            p0, p1 = np.asarray(sgj["p0"], float), np.asarray(sgj["p1"], float)
            Q = P[owner == j]
            if len(Q) >= 8:
                t = (Q - p0) @ _unit(p1 - p0) / max(np.linalg.norm(p1 - p0), 1e-12)
                Q = Q[(t > 0.15) & (t < 0.85)] if ((t > 0.15) & (t < 0.85)).sum() >= 4 else Q
                c = Q.mean(0)
                _, _, vt = np.linalg.svd(Q - c, full_matrices=False)
                dvec = vt[0] if vt[0] @ (p1 - p0) >= 0 else -vt[0]
                return c, dvec
            return p0, _unit(p1 - p0)
        ca, ua = fitted((i - 1) % n, a)
        cb, ub = fitted((i + 1) % n, b)
        A = _line_meet(ca, ca + ua, cb, cb + ub)
        if A is None:
            continue
        w = -ua + ub
        if np.linalg.norm(w) < 1e-9:
            continue
        w = _unit(w)
        theta = math.acos(float(np.clip(-ua @ ub, -1, 1)))      # the corner's angle
        s = math.sin(theta / 2)
        if s < 1e-6:
            continue
        Q = P[owner == i]
        if len(Q) < 5:
            continue
        r = float(C.lm(lambda x: np.linalg.norm(Q - (A + w * x[0] / s), axis=1) - x[0], [sg["r"]], max_iter=50)[0])
        if not (0 < r < 3 * sg["r"]):
            continue
        cen = A + w * r / s
        t = r / math.tan(theta / 2)
        p0, p1 = A - ua * t, A + ub * t
        mid = cen + r * _unit(A - cen)
        segs[i] = dict(sg, center=cen.tolist(), r=r, p0=p0.tolist(), p1=p1.tolist(), mid=mid.tolist())
        a["p1"] = p0.tolist()
        b["p0"] = p1.tolist()


def _sketch_loop(L, tol):
    """A closed outline as the fewest lines and arcs within tol: corners, rounds, arcs, or a circle."""
    from .scan import fit_loop
    P = L[:-1] if np.allclose(L[0], L[-1]) else L
    cen, r, rms, mx = _circle2(P)
    if mx <= tol:
        return {"circle": {"center": _r(cen, 3), "radius": _r(r, 3), "rms": _r(rms, 4)}, "worst": _r(mx, 3)}
    fit = fit_loop(P, tol * 0.75)
    if fit["type"] == "circle":
        c, rr = np.asarray(fit["center"], float), float(fit["radius"])
        res = np.abs(np.linalg.norm(P - c, axis=1) - rr)
        return {"circle": {"center": _r(c, 3), "radius": _r(rr, 3), "rms": _r(np.sqrt(np.mean(res ** 2)), 4)}, "worst": _r(res.max(), 3)}
    segs = _tidy_arcs(P, _absorb_lines(P, _segments_of(fit), tol), tol)
    n = len(segs)
    size = float(np.min(np.ptp(P, 0)))
    rmax = 0.25 * size
    is_round = []
    for i, sg in enumerate(segs):
        ok = sg["kind"] == "arc" and sg["r"] <= rmax and n >= 3 and segs[i - 1]["kind"] == "line" and segs[(i + 1) % n]["kind"] == "line"
        if ok:
            A = _line_meet(np.asarray(segs[i - 1]["p0"]), np.asarray(segs[i - 1]["p1"]), np.asarray(segs[(i + 1) % n]["p0"]),
                           np.asarray(segs[(i + 1) % n]["p1"]))
            ok = A is not None and np.linalg.norm(A - np.asarray(sg["mid"])) < 3 * sg["r"]
        is_round.append(ok)
    _settle_rounds(P, segs, is_round)
    points, rounds, arcs = [], [], []
    for i, sg in enumerate(segs):
        if is_round[i]:
            continue
        prev = (i - 1) % n
        if is_round[prev]:
            pr = segs[prev]
            A = _line_meet(np.asarray(segs[prev - 1]["p0"]), np.asarray(segs[prev - 1]["p1"]), np.asarray(sg["p0"]), np.asarray(sg["p1"]))
            rounds.append({"at": len(points), "radius": _r(pr["r"], 3), "center": _r(pr["center"], 3)})
            points.append(_r(A, 3))
        else:
            points.append(_r(sg["p0"], 3))
        if sg["kind"] == "arc":
            arcs.append({"from": len(points) - 1, "radius": _r(sg["r"], 3), "center": _r(sg["center"], 3)})
    res = np.min(np.stack([_seg_dist(P, sg)[0] for sg in segs], 1), 1)
    k = int(np.argmax(res))
    out = {"points": points, "_draw": np.concatenate([_seg_poly(sg) for sg in segs])}
    if rounds:
        out["rounds"] = rounds
    if arcs:
        out["arcs"] = arcs
    out["worst"] = _r(res[k], 3)
    if res[k] > tol:
        out["worstAt"] = _r(P[k], 2)
    return out


def scan_outline(d, mesh, axis="-z", plane=None, flip=False, box=None, tolerance=0.2, loops=4, picture=False, path=None):
    """The scan's outline seen along an axis or square onto a plane (axis, plane, flip, box as scan_heightmap takes them), read as a
    sketch would draw it: per loop, largest first (4 by default): hole, area, box, points ([u, v] corners in order), rounds (corner
    rounds: at = the corner's index, radius, center), arcs (sides of their own: from = the corner they start at, radius, center), or
    one circle {center, radius, rms}; worst (mm the outline strays from what is drawn) and worstAt past the tolerance (0.2 mm)."""
    m = C.mesh(d, mesh)
    fr = _view(d, axis=axis, plane=plane, flip=flip)
    U, V, H = _frame_coords(m, fr)
    ulo, uhi, vlo, vhi, filt = _view_box(fr, box, U, V, H)
    wu, wv = uhi - ulo, vhi - vlo
    cell = min(tolerance / 2, max(wu, wv) / 400)
    cell = max(cell, math.sqrt(wu * wv / 4e6))
    cols, rows = int(math.ceil(wu / cell)) + 6, int(math.ceil(wv / cell)) + 6
    u0, v0 = ulo - 3 * cell, vlo - 3 * cell
    ci, h, _ = _raster(U, V, H, m.F, u0, v0, cell, cols, rows)
    if filt is not None and len(ci):
        cu = u0 + (ci % cols + 0.5) * cell
        cv = v0 + (ci // cols + 0.5) * cell
        ci = ci[filt(cu, cv, h)]
    occ = np.zeros(rows * cols, bool)
    occ[ci] = True
    occ = occ.reshape(rows, cols)
    if box is not None:
        occ |= _slab_sections(m, fr, box, u0, v0, cell, cols, rows, H)
    occ = _erode(_dilate(occ)) | occ
    xs = u0 + (np.arange(cols) + 0.5) * cell
    ys = v0 + (np.arange(rows) + 0.5) * cell
    lines = _contours(occ, xs, ys)
    loopsP = []
    for L in lines:
        if len(L) < 8:
            continue
        a = abs(_loop_area(L if np.allclose(L[0], L[-1]) else np.vstack([L, L[:1]])))
        if a < 25 * cell * cell:
            continue
        loopsP.append((a, L if np.allclose(L[0], L[-1]) else np.vstack([L, L[:1]])))
    loopsP.sort(key=lambda t: -t[0])
    out_loops = []
    for i, (a, L) in enumerate(loopsP[:loops]):
        depth = sum(1 for j, (aj, Lj) in enumerate(loopsP) if j != i and aj > a and _in_poly(L[:1], Lj)[0])
        e = {"hole": bool(depth % 2), "area": _r(a, 1), "box": {"min": _r(L.min(0), 2), "max": _r(L.max(0), 2)}}
        e.update(_sketch_loop(L, tolerance))
        out_loops.append(e)
    draws = [e.pop("_draw", None) for e in out_loops]
    out = {"loops": out_loops, "found": len(loopsP), "tolerance": tolerance, "cell": _r(cell, 4)}
    if fr["mode"] == "axis":
        out["axis"] = fr["axis"]
        out["uv"] = list(fr["names"])
    out["frame"] = {"origin": _r(fr["o"], 3), "u": _r(fr["U"], 5), "v": _r(fr["V"], 5), "normal": _r(fr["N"], 5)}
    if picture:
        out["picture"] = _outline_picture(d, loopsP[:loops], out_loops, draws, path)
    return out


def _outline_picture(d, loopsP, loops, draws, path):
    allP = np.concatenate([L for _, L in loopsP]) if loopsP else np.zeros((2, 2))
    lo, hi = allP.min(0), allP.max(0)
    pad = 0.05 * max(hi - lo)
    cv = C.Canvas(lo - pad, hi + pad, size=640)
    cv.grid()
    for (_, L), e, D in zip(loopsP, loops, draws):
        cv.line(L, "#868e96", 3)
        if "circle" in e:
            c, r = e["circle"]["center"], e["circle"]["radius"]
            t = np.linspace(0, 2 * np.pi, 200)
            cv.line(np.c_[c[0] + r * np.cos(t), c[1] + r * np.sin(t)], "#e8590c", 1)
        else:
            cv.line(D, "#e8590c", 1)
            for q in e["points"]:
                cv.dot(q, "#e8590c", 2)
            for rd in e.get("rounds", []):
                cv.dot(rd["center"], "#1971c2", 2)
        if e.get("worstAt"):
            cv.dot(e["worstAt"], "#c92a2a", 4)
    return C.write_png(_picture_path(d, "outline", path), cv.img)


# =========================================================================== scan_pattern

def scan_pattern(d, mesh, axis, at=None, radius=None, maxCount=60, instances=True):
    """Rotational repeats about an axis (blades, holes, spokes, teeth) counted from cuts square to it at each height in `at` (mm along
    the axis from its origin, or world points; 6 spread over the scan by default). axis: "X" / "Y" / "Z", a cylinder / cone / line /
    circle element, a construction axis, or {origin, dir}. radius={min, max} keeps one ring of features. Per height: count, pitchDeg,
    phaseDeg (the first copy's middle), betweenDeg (midway to the next), score (0..1; under 0.5 count is 1 and tried gives the best),
    rms, worst, instances [{angleDeg, radius, offDeg, rms, worst, share}] and rings (round outlines about the axis: radius, off,
    towardDeg, rms). Angles run from the frame's u toward v (u = world X for Z, Y for X, Z for Y; else a perpendicular)."""
    m = C.mesh(d, mesh)
    o, dvec = C.get_axis(d, axis)
    k = int(np.argmax(np.abs(dvec)))
    if abs(dvec[k]) > 0.999:
        u = np.eye(3)[[(1, 2), (2, 0), (0, 1)][k][0]] * 1.0
        u = _unit(u - (u @ dvec) * dvec)
    else:
        u = _perp(dvec)[0]
    v = np.cross(dvec, u)
    H = (m.V - o) @ dvec
    if at is None:
        lo, hi = H.min(), H.max()
        at = (lo + (np.arange(6) + 0.5) / 6 * (hi - lo)).tolist()
    heights = [float((np.asarray(a, float) - o) @ dvec) if np.ndim(a) else float(a) for a in at]
    rmin = float((radius or {}).get("min", 0.0))
    rmax = float((radius or {}).get("max", np.inf))
    rows = []
    for hgt in heights:
        org = o + hgt * dvec
        loops = slice_mesh(m.V, m.F, org, u, v)
        row = {"at": _r(hgt, 3)}
        row.update(_pattern_cut(loops, rmin, rmax, maxCount, instances))
        rows.append(row)
    counts = [r["count"] for r in rows if r.get("score", 0) >= 0.5]
    out = {"axis": {"origin": _r(o, 3), "dir": _r(dvec, 5)}, "frame": {"u": _r(u, 5), "v": _r(v, 5)}, "heights": rows}
    if counts:
        vals, cnt = np.unique(counts, return_counts=True)
        out["count"] = int(vals[np.argmax(cnt)])
    else:
        out["count"] = 1
    return out


def _pattern_cut(loops, rmin, rmax, maxCount, want_instances):
    if not loops:
        return {"count": 1, "score": 0.0, "note": "the cut misses the scan"}
    pts, wts = [], []
    allP = np.concatenate(loops)
    span = float(np.ptp(allP, 0).max()) or 1.0
    ds = max(span / 2000, 0.02)
    for L in loops:
        seg = np.diff(L, axis=0)
        sl = np.linalg.norm(seg, axis=1)
        nsub = np.maximum(1, np.ceil(sl / ds).astype(int))
        rep = np.repeat(np.arange(len(seg)), nsub)
        off = np.arange(nsub.sum()) - np.repeat(np.cumsum(nsub) - nsub, nsub)
        t = (off + 0.5) / nsub[rep]
        pts.append(L[:-1][rep] + t[:, None] * seg[rep])
        wts.append(sl[rep] / nsub[rep])
    P = np.concatenate(pts)
    W = np.concatenate(wts)
    r = np.hypot(P[:, 0], P[:, 1])
    keep = (r >= rmin) & (r <= rmax)
    P, W, r = P[keep], W[keep], r[keep]
    if len(P) < 20:
        return {"count": 1, "score": 0.0, "note": "too little outline between the radii"}
    th = np.arctan2(P[:, 1], P[:, 0]) % (2 * np.pi)
    nth = 720
    r_lo, r_hi = r.min(), r.max()
    dr = max(0.25, (r_hi - r_lo) / 60, ds * 2)
    nr = max(1, int(math.ceil((r_hi - r_lo) / dr)) + 1)
    ti = (th / (2 * np.pi) * nth).astype(int) % nth
    ri = np.minimum(((r - r_lo) / dr).astype(int), nr - 1)
    Hm = np.zeros((nth, nr))
    np.add.at(Hm, (ti, ri), W)
    cov = np.zeros((72, nr))
    np.add.at(cov, (ti // 10, ri), W)
    full = (cov > 0).mean(0)
    ringbin = full >= 0.9
    ringish = ringbin.copy()
    ringish[1:] |= ringbin[:-1]
    ringish[:-1] |= ringbin[1:]
    rings = []
    if ringbin.any():
        bb = np.flatnonzero(ringbin)
        for g in np.split(bb, np.flatnonzero(np.diff(bb) > 1) + 1):
            sel = (ri >= g[0] - 1) & (ri <= g[-1] + 1)
            if sel.sum() < 10:
                continue
            cen, rr, rms, _ = _circle2(P[sel])
            rings.append({"radius": _r(rr, 3), "off": _r(float(np.linalg.norm(cen)), 3),
                          "towardDeg": _r(math.degrees(math.atan2(cen[1], cen[0])) % 360, 1), "rms": _r(rms, 4)})
    R = Hm[:, ~ringish] if (~ringish).any() else np.zeros((nth, 0))
    feat = ~ringish[ri]
    if R.size == 0 or R.sum() <= 0 or feat.sum() < 10:
        return {"count": 1, "score": 0.0, "rings": rings, "note": "only round outlines about the axis at this height"}
    R = R - R.mean(0, keepdims=True)
    S = np.fft.rfft(R, axis=0)
    Pw = (np.abs(S) ** 2).sum(1)
    M = min(nth // 2 - 1, max(6 * maxCount, 60))
    Pw = Pw[: M + 1]
    tot = Pw[1:].sum()
    if tot <= 0:
        return {"count": 1, "score": 0.0, "rings": rings}
    scores = {}
    for N in range(2, maxCount + 1):
        share = float(Pw[N::N].sum() / tot)
        chance = (M // N) / M
        scores[N] = max(0.0, (share - chance) / (1 - chance))
    best = max(scores.values())
    cand = [N for N, s in scores.items() if s >= 0.8 * best]
    N = max(cand)
    sc = scores[N]
    out = {"rings": rings}
    if sc < 0.5:
        bestN = max(scores, key=lambda n: scores[n])
        out.update(count=1, score=_r(sc, 3), tried={"count": bestN, "score": _r(scores[bestN], 3)})
        return out
    pitch = 2 * np.pi / N
    Pf, Wf, thf, rf = P[feat], W[feat], th[feat], r[feat]
    z = (Wf * np.exp(1j * N * thf)).sum()
    phase = (np.angle(z) / N) % pitch
    out.update(count=N, pitchDeg=_r(math.degrees(pitch), 4), phaseDeg=_r(math.degrees(phase), 2),
               betweenDeg=_r(math.degrees((phase + pitch / 2) % pitch), 2), score=_r(sc, 3))
    rel = (thf - phase + pitch / 2) % (2 * np.pi)
    kk = np.minimum((rel // pitch).astype(int), N - 1)
    rot = -kk * pitch
    c, s = np.cos(rot), np.sin(rot)
    Q = np.c_[c * Pf[:, 0] - s * Pf[:, 1], s * Pf[:, 0] + c * Pf[:, 1]]
    Q3 = np.c_[Q, np.zeros(len(Q))]
    inst, allres = [], []
    for i in range(N):
        mine = kk == i
        if mine.sum() < 3:
            inst.append({"angleDeg": _r(math.degrees(phase + i * pitch) % 360, 2), "share": 0.0, "missing": True})
            continue
        others = ~mine
        if others.sum() < 3:
            dist = np.zeros(mine.sum())
        else:
            dist, _ = C.Grid(Q3[others]).nearest(Q3[mine])
        allres.append(dist)
        ang = np.angle((Wf[mine] * np.exp(1j * (thf[mine] - (phase + i * pitch)))).sum())
        inst.append({"angleDeg": _r(math.degrees(phase + i * pitch + ang) % 360, 2),
                     "radius": _r(float((rf[mine] * Wf[mine]).sum() / Wf[mine].sum()), 3), "offDeg": _r(math.degrees(ang), 3),
                     "rms": _r(np.sqrt(np.mean(dist ** 2)), 4), "worst": _r(dist.max(), 4), "share": _r(Wf[mine].sum() / Wf.sum(), 4)})
    if allres:
        a = np.concatenate(allres)
        out["rms"] = _r(np.sqrt(np.mean(a ** 2)), 4)
        out["worst"] = _r(a.max(), 4)
    if want_instances:
        out["instances"] = inst
    return out


# =========================================================================== thread_read

# ISO 261 metric: size -> pitches (coarse first)
METRIC = {1: [0.25, 0.2], 1.2: [0.25, 0.2], 1.4: [0.3, 0.2], 1.6: [0.35, 0.2], 2: [0.4, 0.25], 2.5: [0.45, 0.35], 3: [0.5, 0.35],
          3.5: [0.6, 0.35], 4: [0.7, 0.5], 5: [0.8, 0.5], 6: [1.0, 0.75], 7: [1.0, 0.75], 8: [1.25, 1.0, 0.75], 10: [1.5, 1.25, 1.0, 0.75],
          12: [1.75, 1.5, 1.25, 1.0], 14: [2.0, 1.5, 1.25], 16: [2.0, 1.5], 18: [2.5, 2.0, 1.5], 20: [2.5, 2.0, 1.5], 22: [2.5, 2.0, 1.5],
          24: [3.0, 2.0], 27: [3.0, 2.0], 30: [3.5, 2.0], 33: [3.5, 2.0], 36: [4.0, 3.0], 39: [4.0, 3.0], 42: [4.5, 3.0], 45: [4.5, 3.0],
          48: [5.0, 3.0], 52: [5.0, 4.0], 56: [5.5, 4.0], 60: [5.5, 4.0], 64: [6.0, 4.0]}
# Unified: name -> (major in, UNC tpi, UNF tpi)
UNIFIED = {"#2": (0.086, 56, 64), "#4": (0.112, 40, 48), "#5": (0.125, 40, 44), "#6": (0.138, 32, 40), "#8": (0.164, 32, 36),
           "#10": (0.190, 24, 32), "#12": (0.216, 24, 28), "1/4": (0.25, 20, 28), "5/16": (0.3125, 18, 24), "3/8": (0.375, 16, 24),
           "7/16": (0.4375, 14, 20), "1/2": (0.5, 13, 20), "9/16": (0.5625, 12, 18), "5/8": (0.625, 11, 18), "3/4": (0.75, 10, 16),
           "7/8": (0.875, 9, 14), "1": (1.0, 8, 12)}


def _table(standard):
    rows = []
    if standard in ("metric", "any"):
        for dd, ps in METRIC.items():
            for i, p in enumerate(ps):
                ds = "%g" % dd
                rows.append({"standard": "metric", "d": float(dd), "pitch": p, "size": "M%s" % ds if i == 0 else "M%sx%g" % (ds, p)})
    for std, col in (("unc", 1), ("unf", 2)):
        if standard in (std, "any"):
            for nm, row in UNIFIED.items():
                tpi = row[col]
                rows.append({"standard": std, "d": row[0] * 25.4, "pitch": 25.4 / tpi, "size": "%s-%d %s" % (nm, tpi, std.upper())})
    if not rows:
        raise ValueError("standard: metric / unc / unf / any")
    return rows


def _fold(t, th, dlt, p, hand, bins):
    """Fraction of variance the folded profile explains; bin means; counts; bins of each point."""
    u = t / p - hand * th / (2 * math.pi)
    b = np.clip(np.floor((u - np.floor(u)) * bins).astype(np.int64), 0, bins - 1)
    cnt = np.bincount(b, minlength=bins)
    s = np.bincount(b, weights=dlt, minlength=bins)
    mu = s / np.maximum(cnt, 1)
    tot = float((dlt ** 2).sum())
    expl = float((cnt * mu ** 2).sum())
    return expl / max(tot, 1e-300), mu, cnt, b


def _search(t, th, dlt, pmin, pmax, bins=24, hands=(1, -1, 0), step=0.004):
    ps = np.exp(np.arange(math.log(pmin), math.log(pmax), step))
    best = {}
    for h in hands:
        st = np.array([_fold(t, th, dlt, p, h, bins)[0] for p in ps])
        j = int(np.argmax(st))
        good = np.flatnonzero(st >= 0.9 * st[j])
        j = int(good[0]) if h == 0 else j
        lo, hi = ps[max(j - 1, 0)], ps[min(j + 1, len(ps) - 1)]
        fine = np.linspace(lo, hi, 41)
        sf = np.array([_fold(t, th, dlt, p, h, bins)[0] for p in fine])
        k = int(np.argmax(sf))
        best[h] = (float(fine[k]), float(sf[k]))
    return best


def _axis_input(d, axis, length):
    if isinstance(axis, str):
        el = C.element(d, axis)
        if el["kind"] not in ("cylinder", "cone", "line"):
            raise ValueError("thread_read: a cylinder element (got %s)" % el["kind"])
        a = _unit(el["axis"])
        c = np.asarray(el["center"], float)
        r = el.get("radius")
        if r is None:
            raise ValueError("a line element needs radius: give the axis as a dict")
        L = length or el.get("length") or 4 * r
        return c, a, float(r), float(L), el.get("side"), el
    if isinstance(axis, dict):
        ax = dict(axis)
        if "kind" in ax and ax.get("kind") in ("cylinder", "cone"):
            return _axis_input(d, ax["name"], length) if ax.get("name") in C.elements(d) else \
                (np.asarray(ax["center"], float), _unit(ax["axis"]), float(ax["radius"]), float(length or ax.get("length") or 4 * ax["radius"]),
                 ax.get("side"), ax)
        c = np.asarray(ax["origin"], float)
        a = _unit(ax["dir"])
        return c, a, float(ax["radius"]), float(length or ax["length"]), ax.get("side"), None
    raise ValueError("axis: a cylinder element name or {origin, dir, radius, length}")


def thread_read(d, mesh, axis, standard="metric", band=None, length=None, limit=20000, profile=False):
    """Whether a bore or boss of the scan carries a thread, and which. axis: a cylinder element (name) or {"origin" (middle of the
    length read), "dir", "radius", "length"}. Reads the scan's surface in a shell of +-band (default max(0.6, r / 5) mm) about the
    radius: pitch, minor / major diameters (5th / 95th percentile of the radius, each sector levelled on its own), hand (leftHanded,
    handConfidence), internal (a bore) or boss, strength (0-1: how much of the radius's variance the helix explains), contrast (folded
    teeth, peak to peak, mm) vs noise; thread True when a helical pitch has teeth >= 3 x noise. Read in windows along the axis:
    windows[], agree, threaded [from, to] (mm from the middle). standard: metric | unc | unf | any -> candidates (nearest three),
    suggested and feature (fields for d.thread: size, pitch, length, start). profile=True adds the diameter along the axis (200 points)."""
    m = C.mesh(d, mesh)
    c, a, r, L, side, el = _axis_input(d, axis, length)
    band = band or max(0.6, r / 5)
    n_samp = int(np.clip(m.tri_areas.sum() / 0.002, 60000, 400000))
    P, T = m.samples(n_samp)
    D = P - c
    t = D @ a
    R = D - np.outer(t, a)
    rho = np.linalg.norm(R, axis=1)
    sel = (np.abs(t) <= L / 2) & (np.abs(rho - r) <= band)
    TN = m.tri_normals[T]
    na = np.abs(TN @ a)
    off_wall = sel & (na > 0.95)
    sel &= na <= 0.95
    idx = np.flatnonzero(sel)
    if len(idx) < 200:
        raise ValueError("only %d scan points in the shell r %.3f +- %.2f over %.1f mm: is the axis right?" % (len(idx), r, band, L))
    if len(idx) > limit:
        idx = np.sort(np.random.default_rng(0).choice(idx, limit, replace=False))
    t, rho, R, Nn = t[idx], rho[idx], R[idx], TN[idx]
    u, v = _perp(a)
    th = np.arctan2(R @ v, R @ u)
    er = R / np.maximum(rho, 1e-300)[:, None]
    internal = bool(np.mean((Nn * er).sum(1)) < 0) if side is None else side == "inside"
    nsec = 12
    sec = ((th + math.pi) / (2 * math.pi) * nsec).astype(int) % nsec
    lev = np.array([np.median(rho[sec == k]) if (sec == k).any() else np.median(rho) for k in range(nsec)])
    rc = rho - lev[sec] + np.median(rho)
    dlt = rc - rc.mean()
    span = float(np.ptp(t))
    spacing = math.sqrt(float(m.tri_areas.sum()) / len(P))
    pmin = max(0.15, 3 * spacing)
    pmax = max(pmin * 1.5, min(span / 2.5, max(1.5, 0.8 * r), 8.0))
    best = _search(t, th, dlt, pmin, pmax)
    hel = max((1, -1), key=lambda h: best[h][1])
    p, strength = best[hel]
    other = best[-hel][1]
    rings_p, rings_s = best[0]
    hand_conf = (strength - other) / max(strength, 1e-12)
    mode = "helix"
    if rings_s > 1.1 * strength:
        mode = "rings"
        p_use, h_use, s_use = rings_p, 0, rings_s
    else:
        p_use, h_use, s_use = p, hel, strength
    bins = 24
    _, mu, cnt, b = _fold(t, th, dlt, p_use, h_use, bins)
    contrast = float(mu.max() - mu.min())
    noise = float(np.sqrt(np.mean((dlt - mu[b]) ** 2)))
    toothy = contrast >= 3 * noise and contrast >= 0.1 * p_use and s_use >= 0.25
    is_thread = bool(toothy and mode == "helix")
    Wd = max(4 * p_use, span / 5)
    windows = []
    starts = list(np.arange(t.min(), t.max() - Wd, Wd / 2)) + [t.max() - Wd] if span > Wd else [t.min()]
    for s0 in starts:
        wsel = (t >= s0) & (t <= s0 + Wd)
        if wsel.sum() < 60:
            continue
        dw = dlt[wsel] - dlt[wsel].mean()
        bw = _search(t[wsel], th[wsel], dw, 0.75 * p_use, 1.33 * p_use, hands=(h_use,), step=0.01)[h_use]
        _, mw, _, bb = _fold(t[wsel], th[wsel], dw, bw[0], h_use, bins)
        cw = float(mw.max() - mw.min())
        nw = float(np.sqrt(np.mean((dw - mw[bb]) ** 2)))
        windows.append({"from": round(float(s0), 3), "to": round(float(s0 + Wd), 3), "pitch": round(bw[0], 4), "strength": round(bw[1], 3),
                        "contrast": round(cw, 4),
                        "threaded": bool(bw[1] >= 0.25 and cw >= 3 * nw and abs(bw[0] - p_use) < 0.04 * p_use)})
    agree = sum(1 for w in windows if w["threaded"]) if len(windows) > 1 else 0
    thr = [w for w in windows if w["threaded"]]
    if thr:
        t0, t1 = min(w["from"] for w in thr), max(w["to"] for w in thr)
    else:
        t0, t1 = float(t.min()), float(t.max())
    zs = (t >= t0) & (t <= t1)
    minor = 2 * float(np.percentile(rc[zs], 5))
    major = 2 * float(np.percentile(rc[zs], 95))
    out = {"thread": is_thread, "mode": mode, "pitch": round(p_use, 4), "strength": round(s_use, 3), "contrast": round(contrast, 4),
           "noise": round(noise, 4), "minor": round(minor, 4), "major": round(major, 4), "internal": internal,
           "kind": "bore" if internal else "boss", "hand": "none" if mode == "rings" else ("left" if hel < 0 else "right"),
           "leftHanded": bool(mode == "helix" and hel < 0), "handConfidence": round(float(hand_conf), 3), "windows": windows,
           "agree": agree, "threaded": [round(t0, 3), round(t1, 3)], "points": int(len(idx)), "offWall": int(off_wall.sum()),
           "band": round(band, 3), "axis": {"origin": _r(c, 4), "dir": _r(a, 6), "radius": round(r, 4), "length": round(L, 3)}}
    if mode == "rings":
        out["note"] = "the ridges are rings round the axis, not a helix: grooves or print layers, not a thread"
    elif not toothy:
        out["note"] = "a repeat within the wall's noise (contrast %.3f vs noise %.3f): a plain bore / boss" % (contrast, noise)
    d_est = minor + 1.0825 * p_use if internal else major
    rows = _table(standard)
    for rw in rows:
        rw["offD"] = round(rw["d"] - d_est, 4)
        rw["offPitch"] = round(rw["pitch"] - p_use, 4)
        rw["score"] = abs(rw["offD"]) / max(0.15, 0.04 * rw["d"]) + abs(rw["offPitch"]) / (0.05 * rw["pitch"])
    rows.sort(key=lambda rw: rw["score"])
    out["nominal_estimate"] = round(d_est, 4)
    out["candidates"] = [{k: rw[k] for k in ("size", "standard", "d", "pitch", "offD", "offPitch")} for rw in rows[:3]]
    top = rows[0]
    if is_thread and abs(top["offD"]) <= max(0.35, 0.07 * top["d"]) and abs(top["offPitch"]) <= 0.08 * top["pitch"]:
        out["suggested"] = {k: top[k] for k in ("size", "standard", "d", "pitch")}
        tmax = float(t.max())
        feat = {"kind": "thread", "faces": None, "size": top["size"], "pitch": top["pitch"], "length": round(t1 - t0, 3),
                "offset": round(max(0.0, tmax - t1), 3)}
        if top["standard"] != "metric":
            feat["standard"] = top["standard"]
        if out["leftHanded"] and hand_conf >= 0.2:
            feat["leftHanded"] = True
            feat["right_handed"] = False
        out["feature"] = feat
        out["feature_note"] = ("for d.thread(name, faces=[the modelled round face], size=, length=, offset=): offset in mm from the +axis "
                               "end of the length read")
    else:
        out["suggested"] = None
    if profile:
        e = np.linspace(t.min(), t.max(), 201)
        kb = np.clip(np.digitize(t, e) - 1, 0, 199)
        prof = [round(2 * float(np.median(rc[kb == i])), 4) if (kb == i).any() else None for i in range(200)]
        out["profile"] = {"at": _r((e[:-1] + e[1:]) / 2, 3), "diameter": prof}
    return out


MAPS_HELP = {
    "scan_segment": "the scan's flat regions at once (normal, point, sigma, area, axis/at), curved runs (cylinders, extruded profiles), "
                    "neighbours, mirror twins (symmetric=); mark= marks regions",
    "scan_draft": "walls near a pull direction as patches with draftDeg (negative: a back draft), round sides with radius / hole; split= "
                  "keeps patches on one side of a plane",
    "scan_fit_surface": "a patch (vertices / box + normal / marked) fitted as plane, bilinear and quadric over its own plane; quadric "
                        "curvature: dome | saddle | cylinder | flat with radii",
    "scan_heightmap": "first surface met along an axis or onto a plane on a grid: heights, relief or deviation; levels=True: tiers, "
                      "floors and ramps; picture=True: a PNG",
    "scan_outline": "the outline seen along an axis or onto a plane as a sketch would draw it: corners, rounds, arcs or a circle per "
                    "loop, holes, worst; picture=True",
    "scan_pattern": "rotational repeats about an axis per height: count, pitch, phase, score, instances, rings",
    "thread_read": "whether a bore / boss (a cylinder element or {origin, dir, radius, length}) is threaded: pitch, hand, minor / "
                   "major, suggested size and d.thread fields",
}

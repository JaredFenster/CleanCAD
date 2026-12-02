"""What cc.scan's analysis tools share (not tools themselves): a mesh body as arrays with what's derived from them cached, and the
few numerical pieces numpy lacks (nearest points, least squares, connected parts, a PNG). numpy only: the app's Python has no scipy.

    m = mesh(d, "Scan")          # m.V, m.F, m.vn (vertex normals), m.adj (CSR), m.noise, m.rims, ...
"""
import hashlib
import json
import math
import struct
import zlib

import numpy as np


# ---- small things

def unit(v):
    v = np.asarray(v, float)
    n = float(np.linalg.norm(v))
    if n == 0:
        raise ValueError("a direction of zero length")
    return v / n


def perp(n):
    """Two unit vectors square to n and each other (u, v, n right-handed)."""
    n = unit(n)
    a = np.eye(3)[int(np.argmin(np.abs(n)))]
    u = np.cross(n, a)
    u /= np.linalg.norm(u)
    return u, np.cross(n, u)


def axis_frame(d):
    """(u, v) across a direction: for a world axis the next two world axes (X: Y, Z; Y: Z, X; Z: X, Y), else perp()."""
    d = unit(d)
    k = int(np.argmax(np.abs(d)))
    if abs(d[k]) > 0.999:
        a, b = [(1, 2), (2, 0), (0, 1)][k]
        u = np.eye(3)[a] - (np.eye(3)[a] @ d) * d
        u = unit(u)
        return u, np.cross(d, u)
    return perp(d)


def rnd(x, n=4):
    """Numbers / arrays rounded into plain floats and lists, for compact answers."""
    if x is None:
        return None
    a = np.asarray(x, float)
    if a.ndim == 0:
        return round(float(a), n)
    return np.round(a, n).tolist()


def deg(c):
    return float(np.degrees(np.arccos(np.clip(c, -1, 1))))


def box(b):
    """(lo, hi) from {"min", "max"}, {"world": {...}} or a (lo, hi) pair; None stays None."""
    if b is None:
        return None
    if isinstance(b, dict):
        if "world" in b:
            b = b["world"]
        lo, hi = b["min"], b["max"]
    else:
        lo, hi = b
    lo, hi = np.asarray(lo, float), np.asarray(hi, float)
    return np.minimum(lo, hi), np.maximum(lo, hi)


def in_box(P, b):
    lo, hi = b
    return np.all((P >= lo) & (P <= hi), axis=1)


def normal_filter(normal):
    """(unit direction, within degrees) from {"dir", "withinDeg"} or a bare direction (30 degrees)."""
    if normal is None:
        return None
    if isinstance(normal, dict):
        return unit(normal["dir"]), float(normal.get("withinDeg", 30))
    return unit(normal), 30.0


def plane_fit(P, w=None):
    """(centroid, unit normal (least spread), rms) of points, optionally weighted."""
    if w is None:
        c = P.mean(0)
        C = np.cov((P - c).T, bias=True)
    else:
        w = w / w.sum()
        c = (P * w[:, None]).sum(0)
        D = P - c
        C = (D * w[:, None]).T @ D
    vals, vecs = np.linalg.eigh(C)
    return c, vecs[:, 0], float(math.sqrt(max(vals[0], 0.0)))


def pca(P):
    """(centre, axes as rows largest spread first, their standard deviations)."""
    c = P.mean(0)
    w, v = np.linalg.eigh(np.cov((P - c).T))
    order = np.argsort(w)[::-1]
    return c, v[:, order].T, np.sqrt(np.clip(w[order], 0, None))


def circle2(Q, refine=True):
    """Least-squares circle through 2D points: (centre, r, rms, max |residual|), refined geometrically."""
    Q = np.asarray(Q, float)
    A = np.c_[2 * Q, np.ones(len(Q))]
    sol = np.linalg.lstsq(A, (Q ** 2).sum(1), rcond=None)[0]
    c = sol[:2]
    r = math.sqrt(max(sol[2] + c @ c, 1e-18))
    if refine and len(Q) > 3:
        x = lm(lambda x: np.linalg.norm(Q - x[:2], axis=1) - x[2], np.r_[c, r], max_iter=50)
        c, r = x[:2], abs(float(x[2]))
    res = np.linalg.norm(Q - c, axis=1) - r
    return c, float(r), float(np.sqrt(np.mean(res ** 2))), float(np.abs(res).max())


# ---- least squares (scipy's least_squares, the part we use)

def lm(fun, x0, max_iter=100, loss=None, f_scale=1.0, lo=None, hi=None, tol=1e-10):
    """Levenberg-Marquardt on residuals fun(x), forward-difference Jacobian. loss="soft_l1": robust (iteratively reweighted).
    lo / hi: bounds, by clipping. Returns x."""
    x = np.asarray(x0, float).copy()
    lo = None if lo is None else np.asarray(lo, float)
    hi = None if hi is None else np.asarray(hi, float)

    def clip(v):
        if lo is not None:
            v = np.maximum(v, lo)
        if hi is not None:
            v = np.minimum(v, hi)
        return v

    def weights(e):
        if loss == "soft_l1":
            z = (e / f_scale) ** 2
            return 1.0 / np.sqrt(np.sqrt(1 + z))     # sqrt of rho'(z): residual scaling for IRLS
        return None

    def cost(e):
        if loss == "soft_l1":
            z = (e / f_scale) ** 2
            return float(np.sum(2 * (np.sqrt(1 + z) - 1)) * f_scale ** 2)
        return float(e @ e)

    x = clip(x)
    e = np.asarray(fun(x), float)
    c = cost(e)
    lam = 1e-3
    for _ in range(max_iter):
        J = np.empty((len(e), len(x)))
        for j in range(len(x)):
            h = 1e-6 * max(1.0, abs(x[j]))
            xp = x.copy()
            xp[j] += h
            J[:, j] = (np.asarray(fun(xp), float) - e) / h
        w = weights(e)
        Jw, ew = (J, e) if w is None else (J * w[:, None], e * w)
        A = Jw.T @ Jw
        g = Jw.T @ ew
        improved = False
        for _ in range(12):
            try:
                step = np.linalg.solve(A + lam * np.diag(np.maximum(np.diag(A), 1e-12)), -g)
            except np.linalg.LinAlgError:
                lam *= 10
                continue
            xt = clip(x + step)
            et = np.asarray(fun(xt), float)
            if not np.all(np.isfinite(et)):
                lam *= 10
                continue
            ct = cost(et)
            if ct < c:
                done = c - ct <= tol * max(c, 1e-30) or np.linalg.norm(step) <= tol * (1 + np.linalg.norm(x))
                x, e, c = xt, et, ct
                lam = max(lam * 0.3, 1e-12)
                improved = True
                break
            lam *= 10
        if not improved or done:
            break
    return x


# ---- graphs

def components(n, a, b):
    """Connected parts of a graph on n nodes with edges (a, b): a label per node (the smallest node index in its part)."""
    parent = np.arange(n)
    a = np.asarray(a, np.int64)
    b = np.asarray(b, np.int64)
    if not len(a):
        return parent
    while True:
        pa, pb = parent[a], parent[b]
        lo = np.minimum(pa, pb)
        hi = np.maximum(pa, pb)
        changed = pa != pb
        if not changed.any():
            break
        np.minimum.at(parent, hi[changed], lo[changed])
        # pointer jumping till every node points at its root
        while True:
            q = parent[parent]
            if np.array_equal(q, parent):
                break
            parent = q
    return parent


def relabel(labels):
    """Labels as 0..k-1 (in order of first appearance of the smallest index), and k."""
    u, inv = np.unique(labels, return_inverse=True)
    return inv.ravel(), len(u)


# ---- nearest points: a sorted spatial hash (numpy has no k-d tree)

class Grid:
    """Points hashed into cubic cells. nearest(Q, reach): (distance, index) of each query's nearest point within reach (inf / -1 past it)."""

    def __init__(self, P, cell=None):
        self.P = np.asarray(P, float)
        n = len(self.P)
        lo, hi = self.P.min(0), self.P.max(0)
        if cell is None:
            ext = np.maximum(hi - lo, 1e-9)
            # about two points a cell on a surface: its area over n, per cell side squared
            span = np.sort(ext)
            area = max(span[1] * span[2], 1e-12) * 2
            cell = max(math.sqrt(area / max(n, 1)) * 1.5, float(ext.max()) / 4000)
        self.cell = float(cell)
        self._lo = lo
        self.extent = float(np.linalg.norm(hi - lo)) + 1e-9
        self._levels = {}

    _OFFS = np.array([(i, j, k) for i in (-1, 0, 1) for j in (-1, 0, 1) for k in (-1, 0, 1)])

    def _level(self, cell, approx=False):
        """The points hashed in cells of this size: (lo, dims, order (point indices), sorted keys). approx, past four base cells: one
        point for each eighth of a cell (so a coarse cell holds dozens, not thousands)."""
        coarse = approx and cell > 4 * self.cell
        key = (round(cell, 12), coarse)
        if key not in self._levels:
            lo = self._lo - cell
            sub = np.arange(len(self.P))
            if coarse:
                vox = np.floor((self.P - lo) / (cell / 8)).astype(np.int64)
                _, sub = np.unique(vox, axis=0, return_index=True)
            ijk = np.floor((self.P[sub] - lo) / cell).astype(np.int64)
            dims = np.floor((self.P.max(0) - lo) / cell).astype(np.int64) + 3
            k = (ijk[:, 0] * dims[1] + ijk[:, 1]) * dims[2] + ijk[:, 2]
            o = np.argsort(k, kind="stable")
            self._levels[key] = (lo, dims, sub[o], k[o])
        return self._levels[key]

    def nearest(self, Q, reach=None, approx=False):
        """With reach: exact for every point within reach (cells of reach's size, the 27 round each query). Without: cells doubled
        till each query's nearest is surely found (a point closer than a cell is always in the 27). approx=True: what's further than
        four base cells is found among fewer points, off by up to a fifth of its distance (ICP's far correspondences)."""
        Q = np.atleast_2d(np.asarray(Q, float))
        m = len(Q)
        best = np.full(m, np.inf)
        idx = np.full(m, -1, np.int64)
        cell = self.cell            # levels are this times 2^k only, so each is hashed once
        todo = np.arange(m)
        while len(todo):
            self._search(Q, todo, cell, best, idx, approx)
            if reach is not None and cell >= reach:
                break
            todo = todo[~(best[todo] <= cell)]
            cell = cell * 2
            if len(todo) and cell > 2 * self.extent:
                for i in todo:          # far from everything: brute force
                    dd = np.linalg.norm(self.P - Q[i], axis=1)
                    idx[i] = int(np.argmin(dd))
                    best[i] = float(dd[idx[i]])
                break
        if reach is not None:
            far = best > reach
            best[far] = np.inf
            idx[far] = -1
        return best, idx

    def _search(self, Q, todo, cell, best, idx, approx=False):
        if not len(todo):
            return
        lo, dims, order, keys = self._level(cell, approx)
        base = np.floor((Q[todo] - lo) / cell).astype(np.int64)
        for off in self._OFFS:
            c = base + off
            ok = np.all((c >= 0) & (c < dims), axis=1)
            if not ok.any():
                continue
            qi = todo[ok]
            c = c[ok]
            key = (c[:, 0] * dims[1] + c[:, 1]) * dims[2] + c[:, 2]
            s = np.searchsorted(keys, key, "left")
            e = np.searchsorted(keys, key, "right")
            cnt = e - s
            has = cnt > 0
            if not has.any():
                continue
            qi, s, cnt = qi[has], s[has], cnt[has]
            tot = int(cnt.sum())
            rep = np.repeat(np.arange(len(qi)), cnt)
            off2 = np.arange(tot) - np.repeat(np.cumsum(cnt) - cnt, cnt)
            pi = order[s[rep] + off2]
            D = self.P[pi] - Q[qi[rep]]
            dd = np.einsum("ij,ij->i", D, D)
            # the smallest per query: each query's candidates are one run
            starts = np.r_[0, np.cumsum(cnt)[:-1]]
            mins = np.minimum.reduceat(dd, starts)
            hit = np.flatnonzero(dd == mins[rep])
            hit = hit[np.r_[True, rep[hit][1:] != rep[hit][:-1]]]
            qq, dd, pi = qi[rep[hit]], np.sqrt(dd[hit]), pi[hit]
            better = dd < best[qq]
            best[qq[better]] = dd[better]
            idx[qq[better]] = pi[better]

    def ball(self, q, radius):
        """Indices of the points within radius of q (brute force on the cells' bounding range)."""
        d = np.linalg.norm(self.P - np.asarray(q, float), axis=1)
        return np.flatnonzero(d <= radius)


# ---- the mesh

class Mesh:
    """A mesh body's arrays with what's derived from them (each worked out once)."""

    def __init__(self, name, V, F):
        self.name = name
        self.V = np.ascontiguousarray(V, float)
        self.F = np.ascontiguousarray(F, np.int64)
        self._c = {}

    def _get(self, key, make):
        if key not in self._c:
            self._c[key] = make()
        return self._c[key]

    @property
    def bounds(self):
        return self.V.min(0), self.V.max(0)

    @property
    def diag(self):
        lo, hi = self.bounds
        return float(np.linalg.norm(hi - lo))

    @property
    def tri_cross(self):
        return self._get("cross", lambda: np.cross(self.V[self.F[:, 1]] - self.V[self.F[:, 0]], self.V[self.F[:, 2]] - self.V[self.F[:, 0]]))

    @property
    def tri_areas(self):
        return self._get("ta", lambda: np.linalg.norm(self.tri_cross, axis=1) / 2)

    @property
    def tri_normals(self):
        return self._get("tn", lambda: self.tri_cross / np.maximum(2 * self.tri_areas, 1e-300)[:, None])

    @property
    def centroids(self):
        return self._get("tc", lambda: self.V[self.F].mean(1))

    @property
    def vn(self):
        """Area-weighted vertex normals (out of the material for a consistently wound mesh)."""
        def make():
            vn = np.zeros((len(self.V), 3))
            for i in range(3):
                np.add.at(vn, self.F[:, i], self.tri_cross)
            return vn / np.maximum(np.linalg.norm(vn, axis=1), 1e-300)[:, None]
        return self._get("vn", make)

    @property
    def va(self):
        """A third of each corner triangle's area, per vertex."""
        def make():
            va = np.zeros(len(self.V))
            for i in range(3):
                np.add.at(va, self.F[:, i], self.tri_areas / 3)
            return va
        return self._get("va", make)

    @property
    def edges(self):
        """Unique undirected edges (a < b), and how many triangles each borders."""
        def make():
            E = np.r_[self.F[:, [0, 1]], self.F[:, [1, 2]], self.F[:, [2, 0]]]
            E.sort(1)
            u, cnt = np.unique(E, axis=0, return_counts=True)
            return u, cnt
        return self._get("edges", make)

    @property
    def adj(self):
        """Vertex adjacency in CSR: (indptr, indices)."""
        def make():
            E, _ = self.edges
            n = len(self.V)
            a = np.r_[E[:, 0], E[:, 1]]
            b = np.r_[E[:, 1], E[:, 0]]
            o = np.argsort(a, kind="stable")
            a, b = a[o], b[o]
            indptr = np.zeros(n + 1, np.int64)
            np.add.at(indptr, a + 1, 1)
            return np.cumsum(indptr), b
        return self._get("adj", make)

    def neighbours(self, idx):
        """All neighbours of the vertices idx (repeats kept)."""
        indptr, indices = self.adj
        idx = np.asarray(idx, np.int64)
        s, e = indptr[idx], indptr[idx + 1]
        cnt = e - s
        tot = int(cnt.sum())
        if tot == 0:
            return np.zeros(0, np.int64)
        off = np.arange(tot) - np.repeat(np.cumsum(cnt) - cnt, cnt)
        return indices[np.repeat(s, cnt) + off]

    def neighbour_sum(self, values, mask=None):
        """Per vertex, the sum of `values` over its neighbours (only neighbours in mask, if given)."""
        indptr, indices = self.adj
        rows = self._get("rows", lambda: np.repeat(np.arange(len(self.V)), np.diff(indptr)))
        vals = np.asarray(values, float)
        w = vals[indices] if mask is None else vals[indices] * mask[indices]
        if vals.ndim == 1:
            return np.bincount(rows, weights=w, minlength=len(self.V))
        out = np.zeros((len(self.V),) + vals.shape[1:])
        np.add.at(out, rows, w)
        return out

    @property
    def median_edge(self):
        def make():
            E, _ = self.edges
            return float(np.median(np.linalg.norm(self.V[E[:, 0]] - self.V[E[:, 1]], axis=1))) if len(E) else 0.0
        return self._get("medge", make)

    @property
    def rings2(self):
        """Each vertex's 2-ring (CSR: indptr, indices), itself included."""
        def make():
            indptr, indices = self.adj
            n = len(self.V)
            rows = np.repeat(np.arange(n), np.diff(indptr))
            # neighbours of neighbours
            nb2 = self.neighbours(indices)
            cnt = np.diff(indptr)[indices]
            r2 = np.repeat(rows, cnt)
            a = np.r_[np.arange(n), rows, r2]
            b = np.r_[np.arange(n), indices, nb2]
            key = np.unique(a * n + b)
            a, b = key // n, key % n
            ip = np.zeros(n + 1, np.int64)
            np.add.at(ip, a + 1, 1)
            return np.cumsum(ip), b
        return self._get("rings2", make)

    @property
    def local(self):
        """Per vertex: (normal of a plane fit over its 2-ring, oriented outward; rms scatter about it). Steadier than triangle normals."""
        def make():
            ip, ix = self.rings2
            n = len(self.V)
            rows = np.repeat(np.arange(n), np.diff(ip))
            cnt = np.maximum(np.diff(ip), 1)
            P = self.V[ix]
            S1 = np.zeros((n, 3))
            np.add.at(S1, rows, P)
            mean = S1 / cnt[:, None]
            D = P - mean[rows]
            C = np.zeros((n, 3, 3))
            np.add.at(C, rows, D[:, :, None] * D[:, None, :])
            C /= cnt[:, None, None]
            w, v = np.linalg.eigh(C)
            N = v[:, :, 0]
            S = np.sqrt(np.clip(w[:, 0], 0, None))
            flip = np.einsum("ij,ij->i", N, self.vn) < 0
            N[flip] *= -1
            few = np.diff(ip) < 5
            N[few] = self.vn[few]
            return N, S
        return self._get("local", make)

    @property
    def noise(self):
        """sigma_scan: the median rms of the 2-ring plane fits (curvature counts a little on fine curved meshes)."""
        return self._get("noise", lambda: float(np.median(self.local[1])) if len(self.V) else 0.0)

    @property
    def noise_p90(self):
        return self._get("noise90", lambda: float(np.percentile(self.local[1], 90)) if len(self.V) else 0.0)

    @property
    def smooth_normals(self):
        """(normals, flatness) for growing regions: vertex normals averaged over three rings, neighbours facing within 30 degrees only
        (creases stay sharp); flatness the 1-ring's rms off the tangent plane."""
        def make():
            indptr, indices = self.adj
            n = len(self.V)
            rows = np.repeat(np.arange(n), np.diff(indptr))
            N = self.vn.copy()
            va = self.va
            cos30 = math.cos(math.radians(30))
            for _ in range(3):
                w = (np.einsum("ij,ij->i", N[rows], N[indices]) > cos30) * va[indices]
                N2 = np.zeros((n, 3))
                np.add.at(N2, rows, N[indices] * w[:, None])
                N2 += N * va[:, None]
                N = N2 / np.maximum(np.linalg.norm(N2, axis=1), 1e-300)[:, None]
            h = np.einsum("ij,ij->i", self.V[indices] - self.V[rows], N[rows])
            cnt = np.maximum(np.diff(indptr), 1)
            S = np.sqrt(np.bincount(rows, weights=h * h, minlength=n) / cnt)
            return N, S
        return self._get("snorm", make)

    @property
    def grid(self):
        return self._get("grid", lambda: Grid(self.V))

    def nearest_vertex(self, q):
        d, i = self.grid.nearest(np.atleast_2d(q))
        return int(i[0]), float(d[0])

    def samples(self, n=60000, seed=0):
        """Area-weighted points on the surface: (points, triangle of each)."""
        key = ("samples", n, seed)
        if key in self._c:
            return self._c[key]
        rng = np.random.default_rng(seed)
        A = self.tri_areas
        tot = A.sum()
        if tot <= 0:
            return self.V.copy(), np.zeros(len(self.V), np.int64)
        tri = rng.choice(len(self.F), size=n, p=A / tot)
        r1, r2 = rng.random(n), rng.random(n)
        s = np.sqrt(r1)
        a, b, c = (self.V[self.F[tri, i]] for i in range(3))
        P = (1 - s)[:, None] * a + (s * (1 - r2))[:, None] * b + (s * r2)[:, None] * c
        self._c[key] = (P, tri)
        return P, tri

    @property
    def rims(self):
        """Open rims as closed loops of vertex indices, longest first: [(loop, length)]. Rim numbers are 1 + the index."""
        def make():
            F = self.F
            E = np.r_[F[:, [0, 1]], F[:, [1, 2]], F[:, [2, 0]]]
            key = np.sort(E, 1)
            _, inv, cnt = np.unique(key, axis=0, return_inverse=True, return_counts=True)
            B = E[cnt[inv.ravel()] == 1]
            loops = []
            if len(B):
                nxt = {}
                for a, b in B.tolist():
                    nxt.setdefault(a, []).append(b)
                used = set()
                for a0, b0 in B.tolist():
                    if (a0, b0) in used:
                        continue
                    loop = [a0]
                    a, b = a0, b0
                    while (a, b) not in used:
                        used.add((a, b))
                        loop.append(b)
                        cands = [x for x in nxt.get(b, []) if (b, x) not in used]
                        if not cands:
                            break
                        a, b = b, cands[0]
                    loops.append(np.array(loop[:-1] if loop[-1] == loop[0] else loop))
            lens = [float(np.linalg.norm(np.diff(self.V[np.r_[L, L[:1]]], axis=0), axis=1).sum()) for L in loops]
            order = np.argsort(lens)[::-1]
            return [(loops[i], lens[i]) for i in order]
        return self._get("rims", make)

    @property
    def pieces(self):
        """How many connected pieces (shells, floating bits)."""
        def make():
            E, _ = self.edges
            lab = components(len(self.V), E[:, 0], E[:, 1])
            used = np.zeros(len(self.V), bool)
            used[self.F.ravel()] = True
            return int(len(np.unique(lab[used])))
        return self._get("pieces", make)

    def closest(self, q, reach=None):
        """The nearest point on the surface to q: (point, triangle, signed distance (+ outside, by the triangle's normal))."""
        q = np.asarray(q, float)
        C = self.centroids
        dc = np.linalg.norm(C - q, axis=1)
        if reach is None:
            reach = float(dc.min()) + 2 * float(np.sqrt(self.tri_areas.max() * 2) + 1e-9)
        cand = np.flatnonzero(dc <= reach)
        if not len(cand):
            cand = np.array([int(np.argmin(dc))])
        X = closest_on_triangles(q, self.V[self.F[cand, 0]], self.V[self.F[cand, 1]], self.V[self.F[cand, 2]])
        dd = np.linalg.norm(X - q, axis=1)
        k = int(np.argmin(dd))
        t = int(cand[k])
        s = 1.0 if (q - X[k]) @ self.tri_normals[t] >= 0 else -1.0
        return X[k], t, s * float(dd[k])


def closest_on_triangles(p, A, B, C):
    """The closest point to p on each triangle (A, B, C rows): Ericson's regions, vectorised."""
    p = np.asarray(p, float)
    ab, ac, ap = B - A, C - A, p - A
    d1, d2 = (ab * ap).sum(1), (ac * ap).sum(1)
    bp = p - B
    d3, d4 = (ab * bp).sum(1), (ac * bp).sum(1)
    cp = p - C
    d5, d6 = (ab * cp).sum(1), (ac * cp).sum(1)
    va = d3 * d6 - d5 * d4
    vb = d5 * d2 - d1 * d6
    vc = d1 * d4 - d3 * d2
    den = np.where(np.abs(va + vb + vc) > 1e-300, va + vb + vc, 1e-300)
    v = vb / den
    w = vc / den
    X = A + ab * v[:, None] + ac * w[:, None]
    # edges and corners
    with np.errstate(divide="ignore", invalid="ignore"):
        tab = d1 / (d1 - d3)
        tac = d2 / (d2 - d6)
        tbc = (d4 - d3) / ((d4 - d3) + (d5 - d6))
    m = (vc <= 0) & (d1 >= 0) & (d3 <= 0)
    X[m] = A[m] + ab[m] * tab[m, None]
    m = (vb <= 0) & (d2 >= 0) & (d6 <= 0)
    X[m] = A[m] + ac[m] * tac[m, None]
    m = (va <= 0) & ((d4 - d3) >= 0) & ((d5 - d6) >= 0)
    X[m] = B[m] + (C[m] - B[m]) * tbc[m, None]
    m = (d1 <= 0) & (d2 <= 0)
    X[m] = A[m]
    m = (d3 >= 0) & (d4 <= d3)
    X[m] = B[m]
    m = (d6 >= 0) & (d5 <= d6)
    X[m] = C[m]
    return X


def refine(V, F, L, max_iter=12):
    """Every edge longer than L split at its midpoint (and the triangles round it, so the mesh stays conforming) till none is.
    Original vertices keep their indices. (A CAD tessellation's long thin triangles made scan-like; a scanner's flat fills too.)"""
    V = np.asarray(V, float)
    F = np.asarray(F, np.int64)
    for _ in range(max_iter):
        E = np.r_[F[:, [0, 1]], F[:, [1, 2]], F[:, [2, 0]]]
        Es = np.sort(E, 1)
        uniq, inv = np.unique(Es, axis=0, return_inverse=True)
        inv = inv.ravel()
        ln = np.linalg.norm(V[uniq[:, 0]] - V[uniq[:, 1]], axis=1)
        split = ln > L
        if not split.any():
            break
        mid = np.full(len(uniq), -1, np.int64)
        mid[split] = len(V) + np.arange(split.sum())
        V = np.vstack([V, (V[uniq[split, 0]] + V[uniq[split, 1]]) / 2])
        M = mid[inv].reshape(3, -1).T
        out = [F[(M < 0).all(1)]]
        a, b, c = F[:, 0], F[:, 1], F[:, 2]
        m01, m12, m20 = M[:, 0], M[:, 1], M[:, 2]
        k = (M >= 0).sum(1)
        t = k == 3
        out += [np.c_[a[t], m01[t], m20[t]], np.c_[m01[t], b[t], m12[t]], np.c_[m20[t], m12[t], c[t]], np.c_[m01[t], m12[t], m20[t]]]
        for rot in range(3):
            A_, B_, C_ = [F[:, (rot + i) % 3] for i in range(3)]
            mAB, mBC, mCA = [M[:, (rot + i) % 3] for i in range(3)]
            t1 = (k == 1) & (mAB >= 0)
            out += [np.c_[A_[t1], mAB[t1], C_[t1]], np.c_[mAB[t1], B_[t1], C_[t1]]]
            t2 = (k == 2) & (mCA < 0)
            out += [np.c_[A_[t2], mAB[t2], C_[t2]], np.c_[mAB[t2], B_[t2], mBC[t2]], np.c_[mAB[t2], mBC[t2], C_[t2]]]
        F = np.concatenate(out)
    return V, F


_MESHES = {}


def body_id(d, body):
    return d.body(body if isinstance(body, str) else body["id"])["id"]


def mesh(d, body):
    """The Mesh of a mesh body (or a body as meshed), cached while its points stay as they are."""
    if isinstance(body, Mesh):
        return body
    bid = body_id(d, body)
    pts, tris = d._doc.mesh_arrays(bid)
    key = (id(d._doc), bid)
    h = hashlib.blake2b(pts, digest_size=16).hexdigest() + str(len(tris))
    got = _MESHES.get(key)
    if got is not None and got[0] == h:
        return got[1]
    V = np.frombuffer(pts, dtype=np.float64).reshape(-1, 3)
    F = np.frombuffer(tris, dtype=np.int32).reshape(-1, 3)
    m = Mesh(bid, V, F)
    if len(_MESHES) > 16:
        _MESHES.clear()
    _MESHES[key] = (h, m)
    return m


# ---- what's kept with the design: Definition::extras (op design.extra), else for this session

_SESSION = {}


def extra_get(d, key, default=None):
    ex = d._definition().get("extras")
    if ex is not None and key in ex:
        return json.loads(json.dumps(ex[key]))
    if ex is None and (id(d._doc), key) in _SESSION:
        return json.loads(json.dumps(_SESSION[(id(d._doc), key)]))
    return default


def extra_set(d, key, value, label=None):
    """Keeps value (JSON) with the design under key: saved with it, undoable (one step). On a native without the op, for this session."""
    value = json.loads(json.dumps(value, default=_plain))
    try:
        d._op("design.extra", key=key, value=value, label=label or ("Change " + key))
    except Exception as e:      # noqa: BLE001
        if "unknown op" not in str(e):
            raise
        if value is None:
            _SESSION.pop((id(d._doc), key), None)
        else:
            _SESSION[(id(d._doc), key)] = value


def _plain(o):
    if isinstance(o, np.ndarray):
        return o.tolist()
    if isinstance(o, (np.integer,)):
        return int(o)
    if isinstance(o, (np.floating,)):
        return float(o)
    if isinstance(o, (np.bool_,)):
        return bool(o)
    return str(o)


# ---- pictures, without matplotlib: a canvas and a PNG

def png_bytes(rgb):
    """An (h, w, 3) uint8 array as PNG bytes."""
    rgb = np.ascontiguousarray(rgb, np.uint8)
    h, w, _ = rgb.shape
    raw = b"".join(b"\0" + rgb[y].tobytes() for y in range(h))

    def chunk(t, data):
        return struct.pack(">I", len(data)) + t + data + struct.pack(">I", zlib.crc32(t + data) & 0xFFFFFFFF)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b"")


def write_png(path, rgb):
    with open(path, "wb") as out:
        out.write(png_bytes(rgb))
    return str(path)


def hex_rgb(color):
    c = color.lstrip("#")
    return np.array([int(c[i:i + 2], 16) for i in (0, 2, 4)], np.uint8)


class Canvas:
    """A white picture over a data box (equal scale), lines in data coordinates, a light grid."""

    def __init__(self, lo, hi, size=480, pad=16):
        lo, hi = np.asarray(lo, float), np.asarray(hi, float)
        span = np.maximum(hi - lo, 1e-9)
        self.scale = (size - 2 * pad) / span.max()
        self.w = int(span[0] * self.scale) + 2 * pad
        self.h = int(span[1] * self.scale) + 2 * pad
        self.lo, self.pad = lo, pad
        self.img = np.full((self.h, self.w, 3), 255, np.uint8)

    def px(self, P):
        P = np.atleast_2d(np.asarray(P, float))
        x = (P[:, 0] - self.lo[0]) * self.scale + self.pad
        y = self.h - 1 - ((P[:, 1] - self.lo[1]) * self.scale + self.pad)
        return x, y

    def grid(self, step=None, color="#e9ecef"):
        span = (np.array([self.w, self.h]) - 2 * self.pad) / self.scale
        if step is None:
            raw = span.max() / 8
            e = 10 ** math.floor(math.log10(raw))
            step = next(s * e for s in (1, 2, 5, 10) if s * e >= raw)
        c = hex_rgb(color)
        hi = self.lo + span
        for x in np.arange(math.ceil(self.lo[0] / step) * step, hi[0] + 1e-9, step):
            self.line([[x, self.lo[1]], [x, hi[1]]], color, 1, c)
        for y in np.arange(math.ceil(self.lo[1] / step) * step, hi[1] + 1e-9, step):
            self.line([[self.lo[0], y], [hi[0], y]], color, 1, c)
        return step

    def line(self, P, color="#868e96", width=1, rgb=None):
        P = np.asarray(P, float)
        if len(P) < 2:
            return
        c = hex_rgb(color) if rgb is None else rgb
        x, y = self.px(P)
        for i in range(len(P) - 1):
            n = int(max(abs(x[i + 1] - x[i]), abs(y[i + 1] - y[i]))) + 2
            t = np.linspace(0, 1, n)
            xs = x[i] + (x[i + 1] - x[i]) * t
            ys = y[i] + (y[i + 1] - y[i]) * t
            r = (width - 1) // 2
            for dx in range(-r, width - r):
                for dy in range(-r, width - r):
                    xi = np.round(xs).astype(int) + dx
                    yi = np.round(ys).astype(int) + dy
                    ok = (xi >= 0) & (xi < self.w) & (yi >= 0) & (yi < self.h)
                    self.img[yi[ok], xi[ok]] = c

    def dot(self, p, color="#c92a2a", r=3):
        x, y = self.px(p)
        c = hex_rgb(color)
        for dx in range(-r, r + 1):
            for dy in range(-r, r + 1):
                if dx * dx + dy * dy <= r * r:
                    xi, yi = int(round(x[0])) + dx, int(round(y[0])) + dy
                    if 0 <= xi < self.w and 0 <= yi < self.h:
                        self.img[yi, xi] = c


def colormap(values, lo=None, hi=None, diverging=False):
    """(h, w) values to (h, w, 3) colours: viridis-like ramp, or blue - white - red; NaN grey."""
    v = np.asarray(values, float)
    ok = np.isfinite(v)
    out = np.full(v.shape + (3,), 221, np.uint8)
    if not ok.any():
        return out
    if diverging:
        lim = hi if hi is not None else float(np.nanpercentile(np.abs(v[ok]), 98)) or 1e-3
        t = np.clip(v / lim, -1, 1)
        c = np.empty(v.shape + (3,))
        pos = t >= 0
        c[pos] = np.stack([np.ones(pos.sum()), 1 - t[pos], 1 - t[pos]], -1)
        c[~pos] = np.stack([1 + t[~pos], 1 + t[~pos], np.ones((~pos).sum())], -1)
    else:
        lo = float(np.nanmin(v)) if lo is None else lo
        hi = float(np.nanmax(v)) if hi is None else hi
        t = np.clip((v - lo) / max(hi - lo, 1e-12), 0, 1)
        stops = np.array([[68, 1, 84], [59, 82, 139], [33, 145, 140], [94, 201, 98], [253, 231, 37]], float) / 255
        k = np.clip((t * 4).astype(int), 0, 3)
        f = (t * 4 - k)[..., None]
        c = stops[k] * (1 - f) + stops[k + 1] * f
    out[ok] = (np.clip(c[ok], 0, 1) * 255).astype(np.uint8)
    return out



#
# An element: {"name", "kind": plane | sphere | cylinder | cone | torus | circle | point | line, "center", "normal" (plane, circle),
# "axis" (cylinder, cone, torus, line), "radius", "minor_radius" (torus), "half_angle_deg" (cone), "sigma", "form_error", "points",
# "source": {"tool", "mesh" (the body id it was measured on), ...}}. Kept with the design (extras "scan_elements"), in world mm as
# the scan stands now: aligning the scan moves them with it. Marks (vertex indices per mesh) are for this session only.

ELEMENTS = "scan_elements"
_MARKS = {}


def elements(d):
    """name -> element (a copy: change them through put_element / set_elements)."""
    return extra_get(d, ELEMENTS, {}) or {}


def element(d, name):
    if isinstance(name, dict):
        return name
    els = elements(d)
    if name not in els:
        raise KeyError("no element %r (have %s)" % (name, ", ".join(els) or "none"))
    return els[name]


def set_elements(d, els, label="Scan elements"):
    extra_set(d, ELEMENTS, els or None, label)


def put_element(d, el, label=None):
    """Adds (or replaces, by name) an element; an unnamed one is called "<Kind> <n>". Returns it."""
    els = elements(d)
    name = el.get("name")
    if not name:
        i = 1
        while "%s %d" % (el["kind"].capitalize(), i) in els:
            i += 1
        name = "%s %d" % (el["kind"].capitalize(), i)
    el = json.loads(json.dumps(dict(el, name=name), default=_plain))
    els[name] = el
    set_elements(d, els, label or ("Measure " + name))
    return el


def marks(d, mesh_id):
    return _MARKS.get((id(d._doc), mesh_id), np.zeros(0, np.int64))


def set_marks(d, mesh_id, idx):
    _MARKS[(id(d._doc), mesh_id)] = np.unique(np.asarray(idx, np.int64))
    return int(len(_MARKS[(id(d._doc), mesh_id)]))


def clear_marks(d, mesh_id=None):
    for k in [k for k in _MARKS if k[0] == id(d._doc) and (mesh_id is None or k[1] == mesh_id)]:
        del _MARKS[k]


# ---- planes and axes as the tools take them

# As CleanCAD's own planes (and sketches on them): XZ looks along +Y (normal -Y), u = X, v = Z; YZ: u = Y, v = Z.
_STD = {"XY": ((0, 0, 1), (1, 0, 0)), "YZ": ((1, 0, 0), (0, 1, 0)), "XZ": ((0, -1, 0), (1, 0, 0)), "ZX": ((0, -1, 0), (1, 0, 0))}


def get_plane(d, plane):
    """(origin, unit normal, u or None) from "XY" / "YZ" / "XZ", a plane or circle element (name or dict), a construction plane's
    name, {"origin" | "point", "normal", "u"?} or (origin, normal)."""
    if isinstance(plane, dict):
        if "kind" in plane:
            return np.asarray(plane["center"], float), unit(plane["normal"]), None
        o = plane.get("origin", plane.get("point", (0, 0, 0)))
        u = plane.get("u")
        return np.asarray(o, float), unit(plane["normal"]), None if u is None else np.asarray(u, float)
    if isinstance(plane, (tuple, list)) and len(plane) == 2:
        return np.asarray(plane[0], float), unit(plane[1]), None
    if isinstance(plane, str):
        key = plane.upper().lstrip("+")
        if key in _STD:
            n, u = _STD[key]
            return np.zeros(3), np.array(n, float), np.array(u, float)
        els = elements(d)
        if plane in els:
            el = els[plane]
            if "normal" not in el:
                raise ValueError("element %r is a %s, not a plane" % (plane, el["kind"]))
            return np.asarray(el["center"], float), unit(el["normal"]), None
        for p in d.info().get("planes") or []:
            if plane in (p["name"], p["id"]):
                return np.asarray(p["origin"], float), unit(p["normal"]), None
    raise ValueError("a plane: XY / YZ / XZ, a plane element or construction plane, {origin, normal} or (origin, normal); got %r" % (plane,))


def get_axis(d, axis):
    """(origin, unit direction) from "X" / "Y" / "Z", an element with an axis (cylinder, cone, torus, line; a circle's normal), a
    construction axis's name, {"origin", "dir"} or (origin, dir)."""
    if isinstance(axis, str) and axis.upper().lstrip("+-") in ("X", "Y", "Z"):
        k = "XYZ".index(axis.upper().lstrip("+-"))
        return np.zeros(3), np.eye(3)[k] * (-1 if axis.startswith("-") else 1)
    if isinstance(axis, dict) and "kind" not in axis:
        return np.asarray(axis.get("origin", (0, 0, 0)), float), unit(axis.get("dir", axis.get("direction")))
    if isinstance(axis, (tuple, list)) and len(axis) == 2:
        return np.asarray(axis[0], float), unit(axis[1])
    if isinstance(axis, str):
        els = elements(d)
        if axis not in els:
            for a in d.info().get("axes") or []:
                if axis in (a["name"], a["id"]):
                    return np.asarray(a["origin"], float), unit(a["direction"])
        el = element(d, axis)
    else:
        el = axis
    v = el.get("axis") or el.get("normal")
    if v is None:
        raise ValueError("element %r has no axis" % el.get("name"))
    return np.asarray(el["center"], float), unit(v)

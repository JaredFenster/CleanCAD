'CleanCAD regression coverage.'
import math

import numpy as np




def least_squares(fun, x0, jac=None, max_nfev=200, ftol=1e-8, xtol=1e-8, **_):
    """Levenberg-Marquardt on fun(x) (a residual vector): jac(x) its Jacobian (else finite differences). Returns an
    object with .x, as scipy's least_squares(method="lm") does."""
    x = np.asarray(x0, float).copy()
    r = np.asarray(fun(x), float)
    cost = float(r @ r)
    lam = 1e-3
    nfev = 1

    def jacobian(x, r):
        if jac is not None:
            return np.asarray(jac(x), float)
        J = np.empty((len(r), len(x)))
        for j in range(len(x)):
            h = 1e-7 * max(1.0, abs(x[j]))
            xp = x.copy()
            xp[j] += h
            J[:, j] = (np.asarray(fun(xp), float) - r) / h
        return J
    J = jacobian(x, r)
    while nfev < max_nfev:
        g = J.T @ r
        A = J.T @ J
        d = np.maximum(np.diag(A), 1e-12)
        improved = False
        for _k in range(12):
            try:
                step = np.linalg.solve(A + lam * np.diag(d), -g)
            except np.linalg.LinAlgError:
                lam *= 10
                continue
            xn = x + step
            rn = np.asarray(fun(xn), float)
            nfev += 1
            cn = float(rn @ rn)
            if np.isfinite(cn) and cn < cost:
                small = (cost - cn) <= ftol * max(cost, 1e-300) or np.linalg.norm(step) <= xtol * (np.linalg.norm(x) + xtol)
                x, r, cost = xn, rn, cn
                lam = max(lam / 3, 1e-12)
                improved = True
                break
            lam *= 4
            if nfev >= max_nfev:
                break
        if not improved or small:
            break
        J = jacobian(x, r)

    class _Result:
        pass
    out = _Result()
    out.x = x
    out.cost = cost / 2
    return out


def nearest(points, query, chunk=2048):
    """(distance, index) of each query point's nearest in points (2D or 3D), chunked brute force on a grid of cells."""
    P = np.asarray(points, float)
    Q = np.asarray(query, float)
    dist = np.full(len(Q), np.inf)
    idx = np.zeros(len(Q), int)
    if not len(P) or not len(Q):
        return dist, idx
    step = max(1, int(4e6 // max(len(P), 1)))
    step = min(step, chunk)
    for i0 in range(0, len(Q), step):
        q = Q[i0:i0 + step]
        d2 = ((q[:, None, :] - P[None, :, :]) ** 2).sum(-1)
        k = np.argmin(d2, axis=1)
        idx[i0:i0 + step] = k
        dist[i0:i0 + step] = np.sqrt(d2[np.arange(len(q)), k])
    return dist, idx


def median_filter_bool(mask, size, wrap):
    """A running majority (the median of 0 / 1) over `size` neighbours, wrapping round a closed chain."""
    m = np.asarray(mask, int)
    h = size // 2
    pad = np.r_[m[-h:], m, m[:h]] if wrap else np.r_[np.full(h, m[0]), m, np.full(h, m[-1])]
    c = np.r_[0, np.cumsum(pad)]
    s = c[size:] - c[:-size]
    return s[:len(m)] * 2 > size


def minimize_scalar(f, lo, hi, xatol=1e-5, iters=80):
    """Golden-section minimum of f on [lo, hi]."""
    g = (math.sqrt(5) - 1) / 2
    a, b = float(lo), float(hi)
    c, d = b - g * (b - a), a + g * (b - a)
    fc, fd = f(c), f(d)
    for _ in range(iters):
        if abs(b - a) <= xatol:
            break
        if fc < fd:
            b, d, fd = d, c, fc
            c = b - g * (b - a)
            fc = f(c)
        else:
            a, c, fc = c, d, fd
            d = a + g * (b - a)
            fd = f(d)
    return (a + b) / 2


def find_peaks(y, prominence):
    """Indices of local maxima standing at least `prominence` above the deeper of the lowest points either side before
    a higher one (scipy.signal.find_peaks's prominence, for a 1D array)."""
    y = np.asarray(y, float)
    n = len(y)
    if n < 3:
        return np.zeros(0, int), {}
    cand = np.flatnonzero((y[1:-1] > y[:-2]) & (y[1:-1] >= y[2:])) + 1
    out = []
    for i in cand:
        left = y[:i][::-1]
        hl = np.flatnonzero(left > y[i])
        lmin = left[: hl[0]].min() if len(hl) else left.min()
        right = y[i + 1:]
        hr = np.flatnonzero(right > y[i])
        rmin = right[: hr[0]].min() if len(hr) else right.min()
        if y[i] - max(lmin, rmin) >= prominence:
            out.append(i)
    return np.asarray(out, int), {}


def loop_length(P):
    return float(np.linalg.norm(np.diff(P, axis=0), axis=1).sum()) if len(P) > 1 else 0.0


def resample_step(P, step):
    """A polyline's points every `step` along it (its two ends kept)."""
    P = np.asarray(P, float)
    d = np.r_[0, np.cumsum(np.linalg.norm(np.diff(P, axis=0), axis=1))]
    L = d[-1]
    if L < 1e-12:
        return P[:1].copy()
    n = max(2, int(round(L / step)) + 1)
    s = np.linspace(0, L, n)
    keep = np.r_[True, np.diff(d) > 1e-12]
    return np.c_[np.interp(s, d[keep], P[keep, 0]), np.interp(s, d[keep], P[keep, 1])]


def segment_points(sg, step=0.2):
    """A fitted outline segment ({"kind": line | arc | circle, ...}) as a dense polyline."""
    if sg["kind"] == "line":
        a, b = np.asarray(sg["p0"], float), np.asarray(sg["p1"], float)
        n = max(2, int(np.linalg.norm(b - a) / step) + 1)
        t = np.linspace(0, 1, n)[:, None]
        return a + t * (b - a)
    if sg["kind"] == "circle":
        c, r = np.asarray(sg["center"], float), float(sg["r"])
        t = np.linspace(0, 2 * math.pi, max(16, int(2 * math.pi * r / step)))
        return c + r * np.c_[np.cos(t), np.sin(t)]
    if sg["kind"] == "spline":
        return np.asarray(sg["dense"] if "dense" in sg else sg["points"], float)
    c, r = np.asarray(sg["center"], float), float(sg["r"])
    a0 = math.atan2(sg["p0"][1] - c[1], sg["p0"][0] - c[0])
    a1 = math.atan2(sg["p1"][1] - c[1], sg["p1"][0] - c[0])
    am = math.atan2(sg["mid"][1] - c[1], sg["mid"][0] - c[0])
    sw = (a1 - a0) % (2 * math.pi)
    if (am - a0) % (2 * math.pi) > sw:          # the other way round
        sw -= 2 * math.pi
    t = a0 + np.linspace(0, 1, max(4, int(abs(sw) * r / step) + 1)) * sw
    return c + r * np.c_[np.cos(t), np.sin(t)]


def polyline_distance(P, poly, closed=False):
    """From each point to a polyline."""
    P = np.asarray(P, float)
    Q = np.vstack([poly, poly[:1]]) if closed else np.asarray(poly, float)
    A, B = Q[:-1], Q[1:]
    AB = B - A
    best = np.full(len(P), np.inf)
    step = max(1, int(2e6 // max(len(A), 1)))
    for i0 in range(0, len(P), step):
        X = P[i0:i0 + step]
        t = np.clip(((X[:, None] - A) * AB).sum(-1) / np.maximum((AB * AB).sum(-1), 1e-12), 0, 1)
        best[i0:i0 + step] = np.linalg.norm(X[:, None] - (A + t[..., None] * AB), axis=-1).min(1)
    return best


def residuals(P, segs):
    """From each point to the nearest of a profile's segments (meshkit's fitting.residuals)."""
    if not segs:
        return np.zeros(len(P))
    return polyline_distance(P, np.vstack([segment_points(s) for s in segs]), False) if len(segs) == 1 else \
        np.min([polyline_distance(P, segment_points(s)) for s in segs], axis=0)




def _unit(v):
    v = np.asarray(v, float)
    n = np.linalg.norm(v)
    if n < 1e-12:
        raise ValueError("zero-length direction")
    return v / n


def _r(v, k=4):
    if v is None:
        return None
    if np.isscalar(v):
        return round(float(v), k)
    return [round(float(x), k) for x in np.asarray(v, float).ravel()]


def _length(uv, closed):
    if len(uv) < 2:
        return 0.0
    Q = np.vstack([uv, uv[:1]]) if closed else uv
    return float(np.linalg.norm(np.diff(Q, axis=0), axis=1).sum())


def _area(uv):
    x, y = uv[:, 0], uv[:, 1]
    return 0.5 * float(np.dot(x, np.roll(y, -1)) - np.dot(y, np.roll(x, -1)))


def _centroid(uv, closed):
    if not closed or len(uv) < 3:
        return uv.mean(0)
    x, y = uv[:, 0], uv[:, 1]
    xn, yn = np.roll(x, -1), np.roll(y, -1)
    cr = x * yn - xn * y
    a = cr.sum() / 2
    if abs(a) < 1e-12:
        return uv.mean(0)
    return np.array([((x + xn) * cr).sum(), ((y + yn) * cr).sum()]) / (6 * a)


def _segments_of(chains, max_segs=8000):
    segs = []
    for c in chains:
        Q = np.vstack([c["uv"], c["uv"][:1]]) if c["closed"] else c["uv"]
        segs.append(np.stack([Q[:-1], Q[1:]], 1))
    S = np.concatenate(segs) if segs else np.zeros((0, 2, 2))
    if len(S) > max_segs:
        S = S[np.linspace(0, len(S) - 1, max_segs).round().astype(int)]
    return S


def _smooth_mask(mk, uv, closed, mm=1.0):
    """A per-point mask with runs shorter than ~mm flipped to their surroundings (rays that
    graze a wall decide single points either way)."""
    if len(mk) < 5:
        return mk
    sp = np.median(np.linalg.norm(np.diff(uv, axis=0), axis=1)) or 0.1
    k = int(max(3, min(51, 2 * round(mm / sp / 2) + 1)))
    return median_filter_bool(mk, min(k, len(mk) - (1 - len(mk) % 2)), closed)


def _ray_hits(P, N, S, eps=0.05):
    """For points P with directions N: does the ray P + t N (t > eps) cross a segment?"""
    hit = np.zeros(len(P), bool)
    A, B = S[:, 0], S[:, 1]
    E = B - A
    for i0 in range(0, len(P), 400):
        p, n = P[i0:i0 + 400, None, :], N[i0:i0 + 400, None, :]
        den = n[..., 0] * E[None, :, 1] - n[..., 1] * E[None, :, 0]
        w = A[None] - p
        with np.errstate(divide="ignore", invalid="ignore"):
            t = (w[..., 0] * E[None, :, 1] - w[..., 1] * E[None, :, 0]) / den
            s = (w[..., 0] * n[..., 1] - w[..., 1] * n[..., 0]) / den
        ok = (np.abs(den) > 1e-12) & (t > eps) & (s >= 0) & (s <= 1)
        hit[i0:i0 + 400] = ok.any(1)
    return hit


def _runs(mask, closed):
    """Index runs [i0, i1] (inclusive) where mask holds; a closed chain's run across the
    seam is one run (indices then wrap)."""
    n = len(mask)
    if mask.all():
        return [(0, n - 1, True)]
    idx = np.flatnonzero(np.diff(np.r_[0, mask.astype(int), 0]))
    runs = [(int(a), int(b) - 1, False) for a, b in zip(idx[::2], idx[1::2])]
    if closed and len(runs) > 1 and runs[0][0] == 0 and runs[-1][1] == n - 1:
        last = runs.pop()
        first = runs.pop(0)
        runs.append((last[0], first[1] + n, False))
    return runs


def _take(uv, i0, i1):
    n = len(uv)
    if i1 < n:
        return uv[i0:i1 + 1]
    return np.concatenate([uv[i0:], uv[:i1 - n + 1]])


def _split_by(chains, masks, why):
    out = []
    for ci, (c, mk) in enumerate(zip(chains, masks)):
        if mk.all():
            out.append(c)
            continue
        for i0, i1, whole in _runs(mk, c["closed"]):
            seg = _take(c["uv"], i0, i1)
            if len(seg) < 3:
                continue
            run = dict(c.get("run") or {}, chain=c.get("index", ci), **{"from": i0,
                                                                     "to": i1, "by": why})
            nc = dict(c, uv=seg, closed=False, run=run)
            if c.get("raw") is not None:
                nc["raw"] = _take(c["raw"], i0, i1)
            out.append(nc)
    return out


def _box_mask(fr, uv, within):
    if "world" in within:
        lo, hi = (np.asarray(within["world"][k], float) for k in ("min", "max"))
        W = fr.to_world(uv)
        return np.all((W >= lo - 1e-9) & (W <= hi + 1e-9), axis=1)
    lo, hi = (np.asarray(within[k], float) for k in ("min", "max"))
    if lo.size == 3:              # a world box given as min / max
        W = fr.to_world(uv)
        return np.all((W >= lo - 1e-9) & (W <= hi + 1e-9), axis=1)
    return np.all((uv >= lo - 1e-9) & (uv <= hi + 1e-9), axis=1)


def _close_gaps(chains, gap):
    """Join chain ends nearer than gap, nearest first (two chains' ends or a chain's own)."""
    chains = [dict(c) for c in chains]
    gaps = []
    while True:
        ends = [(i, e) for i, c in enumerate(chains) if not c["closed"] for e in (0, 1)]
        best = None
        for a in range(len(ends)):
            for b in range(a + 1, len(ends)):
                (i, ei), (j, ej) = ends[a], ends[b]
                if i == j and len(chains[i]["uv"]) < 4:
                    continue
                pa = chains[i]["uv"][-1 if ei else 0]
                pb = chains[j]["uv"][-1 if ej else 0]
                dd = float(np.linalg.norm(pa - pb))
                if dd < gap and (best is None or dd < best[0]):
                    best = (dd, i, ei, j, ej)
        if best is None:
            break
        dd, i, ei, j, ej = best
        gaps.append(dd)
        if i == j:
            chains[i]["closed"] = True
            chains[i]["bridged"] = True
            continue
        A = chains[i]["uv"] if ei else chains[i]["uv"][::-1]
        B = chains[j]["uv"] if not ej else chains[j]["uv"][::-1]
        ra, rb = chains[i].get("raw"), chains[j].get("raw")
        raw = np.concatenate([ra if ei else ra[::-1], rb if not ej else rb[::-1]]) \
            if ra is not None and rb is not None else None
        new = dict(chains[i], uv=np.vstack([A, B]), closed=False, raw=raw,
                   joined=sorted(set(chains[i].get("joined", [chains[i].get("index", i)])) |
                                 set(chains[j].get("joined", [chains[j].get("index", j)]))))
        chains = [c for k, c in enumerate(chains) if k not in (i, j)] + [new]
    return chains, {"gaps": len(gaps), "largest": _r(max(gaps)) if gaps else 0.0}



# =========================================================================== fitting pieces

def _resample(uv, closed, step):
    """Points evenly every `step` mm along a chain (a closed one without its end point)."""
    Q = np.vstack([uv, uv[:1]]) if closed else uv
    d = np.r_[0, np.cumsum(np.linalg.norm(np.diff(Q, axis=0), axis=1))]
    L = d[-1]
    if L < 1e-9:
        return uv[:1].copy()
    n = max(2, int(round(L / step)))
    s = np.linspace(0, L, n + 1 if closed else n)
    if closed:
        s = s[:-1]
    keep = np.r_[True, np.diff(d) > 1e-12]
    return np.c_[np.interp(s, d[keep], Q[keep, 0]), np.interp(s, d[keep], Q[keep, 1])]


def chain_scatter(uv, closed, window=2.5):
    """The chain's noise, mm: the median rms of the points about a local quadratic fitted
    over +-window mm round each place (corners lift a few places only; the median ignores
    them). Scan noise is correlated over a triangle or two, so a shorter window reads less
    than a fit of real pieces later sees."""
    h = 0.2
    Q = _resample(uv, closed, h)
    n = len(Q)
    k = int(window / h)
    if n < 2 * k + 3:
        k = max(2, (n - 1) // 2 - 1)
        if n < 2 * k + 1 or k < 2:
            return 0.01
    centres = range(0, n, max(1, k // 3)) if closed else range(k, n - k, max(1, k // 3))
    e = []
    for i in centres:
        idx = np.arange(i - k, i + k + 1) % n
        P = Q[idx]
        c = P.mean(0)
        t = P[-1] - P[0]
        ln = np.linalg.norm(t)
        if ln < 1e-9:
            continue
        t = t / ln
        x = (P - c) @ t
        y = (P - c) @ np.array([-t[1], t[0]])
        A = np.c_[x * x, x, np.ones_like(x)]
        co = np.linalg.lstsq(A, y, rcond=None)[0]
        e.append(float(np.sqrt(np.mean((y - A @ co) ** 2))))
    if not e:
        return 0.01
    return float(min(max(np.median(e), 0.003), 2.0))


def _fit_line(Q):
    c = Q.mean(0)
    w, V = np.linalg.eigh(np.cov((Q - c).T)) if len(Q) > 2 else (None, None)
    if V is None:
        d = _unit(Q[-1] - Q[0])
    else:
        d = V[:, 1]
        if d @ (Q[-1] - Q[0]) < 0:
            d = -d
    return c, d


def _fit_circle(Q, start=None):
    if start is None:
        A = np.c_[2 * Q, np.ones(len(Q))]
        cu, cv, k = np.linalg.lstsq(A, (Q ** 2).sum(1), rcond=None)[0]
        start = (np.array([cu, cv]), math.sqrt(max(k + cu * cu + cv * cv, 1e-12)))
    c0, r0 = start

    def res(p):
        return np.linalg.norm(Q - p[:2], axis=1) - p[2]

    def jac(p):
        D = Q - p[:2]
        n = np.maximum(np.linalg.norm(D, axis=1), 1e-12)
        return np.c_[-D / n[:, None], -np.ones(len(Q))]
    sol = least_squares(res, np.r_[c0, r0], jac=jac, max_nfev=100, ftol=1e-12, xtol=1e-12)
    return sol.x[:2], abs(float(sol.x[2]))


def _dist(pc, Q):
    """Signed distances of Q to a piece's unbounded curve."""
    if pc["kind"] == "line":
        d = pc["d"]
        return (Q - pc["p"])[:, 1] * d[0] - (Q - pc["p"])[:, 0] * d[1]
    return np.linalg.norm(Q - pc["c"], axis=1) - pc["r"]


def _refit(pc, Q):
    """Fit a piece of its kind to points Q (all of them)."""
    pc = dict(pc)
    if pc["kind"] == "line":
        pc["p"], pc["d"] = _fit_line(Q)
    else:
        c, r = _fit_circle(Q, (pc["c"], pc["r"]) if "c" in pc else None)
        pc["c"], pc["r"] = c, r
    return pc


def _new_piece(kind, Q, arc=None):
    if kind == "line":
        return _refit({"kind": "line"}, Q)
    pc = {"kind": "arc"}
    if arc is not None:
        pc["c"], pc["r"] = np.asarray(arc[0], float), float(arc[1])
    return _refit(pc, Q)


def _meet(p1, p2, near, max_off):
    """Where two consecutive pieces join: their intersection nearest `near`, else the
    middle of near's two feet on them."""
    cands = []
    if p1["kind"] == "line" and p2["kind"] == "line":
        d1, d2 = p1["d"], p2["d"]
        den = d1[0] * d2[1] - d1[1] * d2[0]
        if abs(den) > 1e-9:
            w = p2["p"] - p1["p"]
            t = (w[0] * d2[1] - w[1] * d2[0]) / den
            cands.append(p1["p"] + t * d1)
    elif "line" in (p1["kind"], p2["kind"]):
        ln, ci = (p1, p2) if p1["kind"] == "line" else (p2, p1)
        f = ln["p"] + ((ci["c"] - ln["p"]) @ ln["d"]) * ln["d"]
        h = np.linalg.norm(ci["c"] - f)
        if h <= ci["r"]:
            s = math.sqrt(max(ci["r"] ** 2 - h * h, 0))
            cands += [f + s * ln["d"], f - s * ln["d"]]
    else:
        c1, r1, c2, r2 = p1["c"], p1["r"], p2["c"], p2["r"]
        dd = np.linalg.norm(c2 - c1)
        if 1e-9 < dd <= r1 + r2 and dd >= abs(r1 - r2):
            a = (r1 * r1 - r2 * r2 + dd * dd) / (2 * dd)
            h = math.sqrt(max(r1 * r1 - a * a, 0))
            e = (c2 - c1) / dd
            m = c1 + a * e
            nrm = np.array([-e[1], e[0]])
            cands += [m + h * nrm, m - h * nrm]
    if cands:
        best = min(cands, key=lambda q: np.linalg.norm(q - near))
        if np.linalg.norm(best - near) <= max_off:
            return best, "meet"
    f1, f2 = _foot(p1, near), _foot(p2, near)
    return (f1 + f2) / 2, "near"


def _foot(pc, q):
    if pc["kind"] == "line":
        return pc["p"] + ((q - pc["p"]) @ pc["d"]) * pc["d"]
    v = q - pc["c"]
    n = np.linalg.norm(v)
    return pc["c"] + pc["r"] * (v / n if n > 1e-12 else np.array([1.0, 0.0]))


def _ang(v):
    return math.atan2(v[1], v[0])


def _finish_arc(pc, Q):
    """Travel sense of an arc (from its points) and its start / sweep from its ends."""
    th = np.unwrap(np.arctan2(Q[:, 1] - pc["c"][1], Q[:, 0] - pc["c"][0]))
    ccw = th[-1] >= th[0]
    a0 = _ang(pc["a"] - pc["c"])
    a1 = _ang(pc["b"] - pc["c"])
    sw = (a1 - a0) % (2 * math.pi) if ccw else -((a0 - a1) % (2 * math.pi))
    span = abs(th[-1] - th[0])
    if abs(abs(sw) - span) > math.pi:        # ends nearly coincide: trust the points
        sw = math.copysign(2 * math.pi - abs(sw), sw) if abs(sw) < math.pi else sw
    pc["ccw"], pc["start"], pc["sweep"] = bool(ccw), a0, sw
    return pc


def _assign(pieces, Q, bounds, closed, window):
    """Move each joint (index between two pieces' point runs) to where it fits best."""
    n = len(pieces)
    joints = range(n if closed else n - 1) if n > 1 else []
    for t in joints:
        i0, k, i1 = bounds[t][0], bounds[t][1], bounds[(t + 1) % n][1]
        lo, hi = max(i0 + 2, k - window), min((i1 if i1 > k else i1 + len(Q)) - 2,
                                               k + window)
        if hi <= lo:
            continue
        ks = np.arange(lo, hi + 1)
        idx = np.arange(lo - 1, hi + 2) % len(Q)
        P = Q[idx]
        da = _dist(pieces[t], P) ** 2
        db = _dist(pieces[(t + 1) % n], P) ** 2
        # cost of the joint at ks[j]: points before it on a, from it on b
        ca = np.cumsum(da)
        cb = np.cumsum(db[::-1])[::-1]
        cost = [ca[j] + cb[j + 1] for j in range(len(ks))]
        knew = int(ks[int(np.argmin(cost))])
        bounds[t] = (bounds[t][0], knew)
        bounds[(t + 1) % n] = (knew, bounds[(t + 1) % n][1])
    return bounds


def _seg_pts(Q, i, j, closed):
    if j >= i:
        return Q[i:j + 1]
    return np.vstack([Q[i:], Q[:j + 1]])


def default_tolerance(scatter, size=0.0):
    'CleanCAD default tolerance.'
    return max(0.3, 8 * scatter, size / 1000.0)


def fit_pieces(uv, closed, tol=None, detail=0.5, arcs=None, scatter=None, max_radius=None,
               raw=None, simplify=True, smooth=True):
    """Lines, arcs (or one circle) through a chain, each refined by least squares on its
    points with the joints moved to where they fit best. Then drawn the way a designer
    would (simplify): pieces are merged / dropped / made lines wherever the result still
    holds the tolerance (max error <= tol, rms per piece <= tol / 2.5, the local mean
    square up by no more than (tol / 5)^2, joints on the scan); and (smooth) every joint
    the scan runs through smoothly is made tangent - the chain refitted as one
    tangent-continuous line / arc chain (corners only where a tangent join would break
    the tolerance). Returns {"pieces": [{"kind", "p", "d" | "c", "r", "a", "b", "pts",
    "join_a", "join_b" ('tangent' | 'meet' | 'near'), ...}], "closed", "scatter",
    "tolerance", "Q", "smooth": [bool per joint], "kinks", "collinearPieces"}."""
    uv = np.asarray(uv, float)
    scatter = chain_scatter(uv, closed) if scatter is None else scatter
    diag = float(np.linalg.norm(uv.max(0) - uv.min(0)))
    tol = tol if tol is not None else default_tolerance(scatter, diag)
    f = 2 ** ((0.5 - float(detail)) * 3)          # detail 0: 2.8 x tol, 1: 0.35 x tol
    tol_s = tol * f
    per = _length(uv, closed)
    step = min(max(0.1, min(tol_s, 0.3)), max(per / 3000, 0.1))
    max_radius = max_radius or 25 * diag
    out = {"closed": closed, "scatter": scatter, "tolerance": tol}
    # a closed chain that is one circle
    if closed and arcs in (None, 1):
        Q = _resample(uv, True, step)
        c, r = _fit_circle(Q)
        e = np.abs(np.linalg.norm(Q - c, axis=1) - r)
        if e.max() <= 1.5 * tol_s and r < max_radius:
            pc = {"kind": "circle", "c": c, "r": r, "pts": Q}
            if raw is not None:
                pc["n_raw"] = int(np.sum(raw))
            out.update(pieces=[pc], Q=Q)
            return out
    if arcs:
        Q, bounds, pieces = _n_arcs(uv, closed, int(arcs), step)
    else:
        # simplify: split finely, then merge up (least squares, the cheapest first)
        Q, segs = outline_segments(uv, closed, tol_s / 3 if simplify else tol_s,
                                   min_len=max(1.0, (2 if simplify else 6) * tol_s) * f,
                                   max_radius=max_radius, step=step)
        if closed:
            Q = Q[:-1]
            nq = len(Q)
            segs = [(k, i % nq, j % nq, a) for k, i, j, a in segs]
        pieces = [_new_piece(k, _seg_pts(Q, i, j, closed), a) for k, i, j, a in segs]
        bounds = [(i, j) for _, i, j, _ in segs]
        win = max(3, int(round(2.0 / step)))
        min_len = max(1.5, 4 * tol_s)
        if simplify and len(pieces) > 1:
            pieces, bounds = _merge_up(Q, pieces, bounds, closed, tol_s, max_radius)
        for _ in range(3):
            bounds = _assign(pieces, Q, bounds, closed, win)
            pieces = [_refit(pc, _seg_pts(Q, i, j, closed)) for pc, (i, j) in
                      zip(pieces, bounds)]
        for _ in range(len(pieces)):          # stubs go to their neighbours
            pieces, bounds, gone = _absorb_stubs(pieces, bounds, Q, closed, min_len, step)
            if not gone:
                break
            for _ in range(2):
                bounds = _assign(pieces, Q, bounds, closed, win)
                pieces = [_refit(pc, _seg_pts(Q, i, j, closed)) for pc, (i, j) in
                          zip(pieces, bounds)]
        # an arc that bows no more than the noise is a line
        for t, pc in enumerate(pieces):
            if pc["kind"] != "line":
                P = _seg_pts(Q, *bounds[t], closed)
                ln = _refit({"kind": "line"}, P)
                ra = np.sqrt(np.mean(_dist(pc, P) ** 2))
                rl = np.sqrt(np.mean(_dist(ln, P) ** 2))
                L = float(np.linalg.norm(P[-1] - P[0]))
                sag = L * L / (8 * pc["r"])
                if rl <= max(1.15 * ra, ra + 0.5 * scatter) or sag < tol_s / 3:
                    pieces[t] = ln
        if simplify and len(pieces) > 1:
            pieces, bounds = _simplify(Q, pieces, bounds, closed, tol_s, max_radius, win,
                                       min_len)
    # joints
    flags = None
    if smooth and not arcs and len(pieces) > 1:
        _join_pieces(pieces, bounds, Q, closed, tol)
        g1 = _smooth_chain(Q, closed, pieces, bounds, tol_s, max_radius,
                           max(3, int(round(2.0 / step))), max(1.5, 4 * tol_s))
        if g1 is not None:
            pieces, bounds, flags = g1
    n = len(pieces)
    for t in range(n):
        i, j = bounds[t]
        pieces[t]["pts"] = _seg_pts(Q, i, j, closed)
    if flags is None:
        _join_pieces(pieces, bounds, Q, closed, tol)
    for t in range(n if closed else n - 1):
        a, b = pieces[t], pieces[(t + 1) % n]
        a["sb"] = b["sa"] = _joint_sigma(a, b, a["b"], max(scatter, 0.003))
    for pc in pieces:
        if pc["kind"] == "arc":
            _finish_arc(pc, pc["pts"])
    _count_raw(pieces, uv, raw)
    out.update(pieces=pieces, Q=Q)
    out.update(_joint_report(pieces, closed, flags))
    return out


def _join_pieces(pieces, bounds, Q, closed, tol):
    """End points of free-fitted pieces: neighbours meet (or nearly), open ends on the feet
    of the chain's end points; arcs get their sense and sweep."""
    n = len(pieces)
    for t in range(n if closed else n - 1):
        a, b = pieces[t], pieces[(t + 1) % n]
        k = bounds[t][1]
        J, how = _meet(a, b, Q[k % len(Q)], max(3 * tol, 1.0))
        a["b"], b["a"] = J, J
        a["join_b"] = b["join_a"] = how
    if not closed:
        pieces[0]["a"] = _foot(pieces[0], Q[bounds[0][0]])
        pieces[-1]["b"] = _foot(pieces[-1], Q[bounds[-1][1]])
    for pc, (i, j) in zip(pieces, bounds):
        if pc["kind"] == "arc":
            _finish_arc(pc, _seg_pts(Q, i, j, closed))


def _travel(pc, q, P, at_end):
    """Unit travel direction of a piece at q (P: its points in travel order)."""
    if pc["kind"] == "line":
        t = np.asarray(pc["d"], float)
        return t if t @ (P[-1] - P[0]) >= 0 else -t
    t = _tangent_at(pc, q)
    k = min(3, len(P) - 1)
    w = (P[-1] - P[-1 - k]) if at_end else (P[k] - P[0])
    return t if t @ w >= 0 else -t


def _turn(ta, tb):
    return math.atan2(ta[0] * tb[1] - ta[1] * tb[0], float(ta @ tb))


def _joint_report(pieces, closed, flags):
    """Per joint: tangent or a corner and how far it turns; corners left ('kinks') and
    lines in a row that nearly line up ('collinearPieces') - where the fit kept pieces a
    designer might not have drawn."""
    n = len(pieces)
    joints, kinks, coll = [], [], []
    for t in range(n if closed else n - 1):
        a, b = pieces[t], pieces[(t + 1) % n]
        J = a["b"]
        ta, tb = _travel(a, J, a["pts"], True), _travel(b, J, b["pts"], False)
        deg = math.degrees(_turn(ta, tb))
        tan = bool(flags[t]) if flags is not None else abs(deg) < 1.0
        joints.append({"after": t, "tangent": tan, "turnDeg": _r(deg, 2)})
        if not tan:
            kinks.append({"pieces": [t, (t + 1) % n], "turnDeg": _r(deg, 2)})
        if a["kind"] == "line" and b["kind"] == "line" and abs(deg) < 5:
            coll.append({"pieces": [t, (t + 1) % n], "angleDeg": _r(abs(deg), 2)})
    return {"smooth": [j["tangent"] for j in joints], "joints": joints, "kinks": kinks,
            "collinearPieces": coll}


# --------------------------------------------------------------------------- simplify

def _occam(P, tol, cap, max_radius):
    """The simplest piece that holds P: a line if it does (max <= tol, rms <= cap), else
    whichever of line / arc fits better."""
    ln = _new_piece("line", P)
    if len(P) < 5:
        return ln
    el = _dist(ln, P)
    ar = _new_piece("arc", P)
    if ar["r"] > max_radius:
        return ln
    sag = float(np.sum((P[-1] - P[0]) ** 2)) / (8 * ar["r"])
    if np.abs(el).max() <= tol and np.sqrt(np.mean(el ** 2)) <= cap and sag <= tol / 2:
        return ln
    return ar if np.sum(_dist(ar, P) ** 2) < np.sum(el ** 2) else ln


def _merge_up(Q, pieces, bounds, closed, tol, max_radius):
    """Neighbours merged into one least-squares piece (a line where one holds), the
    cheapest merge first, while the merged piece keeps max <= tol and rms <= tol / 2.5."""
    cap = tol / 2.5
    pieces, bounds = list(pieces), list(bounds)
    errs = [_piece_err(Q, pc, b, closed)[0] for pc, b in zip(pieces, bounds)]
    memo = {}

    def merged(b):
        if b not in memo:
            pc = _occam(_seg_pts(Q, b[0], b[1], closed), tol, cap, max_radius)
            memo[b] = (pc, _piece_err(Q, pc, b, closed))
        return memo[b]
    while len(pieces) > (2 if closed else 1):
        n = len(pieces)
        best = None
        for t in range(n if closed else n - 1):
            u = (t + 1) % n
            b = (bounds[t][0], bounds[u][1])
            pc, e = merged(b)
            if e[2] > tol or e[1] > cap:
                continue
            d = e[0] - errs[t] - errs[u]
            if best is None or d < best[0]:
                best = (d, t, u, b, pc, e[0])
        if best is None:
            break
        _, t, u, b, pc, e = best
        pieces[t], bounds[t], errs[t] = pc, b, e
        del pieces[u], bounds[u], errs[u]
    return pieces, bounds


def _piece_err(Q, pc, b, closed):
    e = _dist(pc, _seg_pts(Q, b[0], b[1], closed))
    return float(np.sum(e ** 2)), float(np.sqrt(np.mean(e ** 2))), float(np.abs(e).max()), \
        len(e)


def _drop_bounds(bounds, k, nq, closed):
    """Bounds with piece k taken out, its points split between its neighbours."""
    b2 = list(bounds)
    n = len(b2)
    i, j = b2[k]
    if closed or 0 < k < n - 1:
        pv, nx = (k - 1) % n, (k + 1) % n
        mid = (i + ((j - i) % nq if closed else j - i) // 2) % nq
        b2[pv] = (b2[pv][0], mid)
        b2[nx] = (mid, b2[nx][1])
    elif k == 0:
        b2[1] = (b2[0][0], b2[1][1])
    else:
        b2[n - 2] = (b2[n - 2][0], b2[n - 1][1])
    del b2[k]
    return b2


def _simplify(Q, pieces, bounds, closed, tol, max_radius, win, min_len):
    """Fewer, plainer pieces while the fit still holds: greedily (the cheapest first) drop
    a piece into its neighbours or make an arc a line, refitting the pieces it touches and
    moving their joints, when every piece keeps max <= tol and rms <= tol / 2.5, the
    touched points' mean square rises by no more than (tol / 5)^2, every touched joint
    lies on the scan (within tol / 2), and a joint that turns sharply only takes the place
    of a short piece (a small round the tolerance swallows, not a blend)."""
    cap, dms = tol / 2.0, (tol / 5.0) ** 2
    nq = len(Q)
    pieces, bounds = list(pieces), list(bounds)

    def near(k):
        idx = np.arange(k - win, k + win + 1)
        return Q[idx % nq] if closed else Q[idx[(idx >= 0) & (idx < nq)]]

    def turn_at(p2, b2, q):
        m = len(p2)
        a, c = p2[q], p2[(q + 1) % m]
        J, _ = _meet(a, c, Q[b2[q][1] % nq], max(3 * tol, 1.0))
        Pa, Pc = _seg_pts(Q, *b2[q], closed), _seg_pts(Q, *b2[(q + 1) % m], closed)
        return J, abs(math.degrees(_turn(_travel(a, J, Pa, True), _travel(c, J, Pc, False))))

    while len(pieces) > (2 if closed else 1):
        n = len(pieces)
        base = [_piece_err(Q, pc, b, closed) for pc, b in zip(pieces, bounds)]
        lens = [_length(_seg_pts(Q, *b, closed), False) for b in bounds]
        best = None
        for k in range(n):
            for op in ("drop", "line") if pieces[k]["kind"] == "arc" else ("drop",):
                if op == "drop":
                    b2 = _drop_bounds(bounds, k, nq, closed)
                    p2 = pieces[:k] + pieces[k + 1:]
                    m = len(p2)
                    kk = sorted({(k - 1) % m, k % m} if closed else
                                {max(k - 1, 0), min(k, m - 1)})
                else:
                    b2, p2 = list(bounds), list(pieces)
                    p2[k] = _new_piece("line", _seg_pts(Q, *b2[k], closed))
                    m, kk = n, [k]
                for _ in range(2):
                    for q in kk:
                        P = _seg_pts(Q, *b2[q], closed)
                        p2[q] = _refit(p2[q], P) if op == "line" else _occam(P, tol, cap,
                                                                              max_radius)
                    b2 = _assign(p2, Q, b2, closed, win)
                errs = [_piece_err(Q, p2[q], b2[q], closed) for q in range(m)]
                if any(e[2] > tol or e[1] > cap for e in errs):
                    continue
                d = sum(e[0] for e in errs) - sum(e[0] for e in base)
                if d > dms * sum(errs[q][3] for q in kk):
                    continue
                js = sorted({(q - 1) % m for q in kk} | set(kk)) if closed else \
                    sorted(({kk[0] - 1} if kk[0] > 0 else set()) | {q for q in kk
                                                                     if q < m - 1})
                ok = True
                for q in js:
                    J, deg = turn_at(p2, b2, q)
                    if np.linalg.norm(near(b2[q][1]) - J, axis=1).min() > tol / 2:
                        ok = False
                    elif op == "drop" and deg > 20:
                        # a sharp joint stands for the dropped piece only if it was short
                        nb = [lens[(k - 1) % n], lens[(k + 1) % n]] if closed else \
                            [lens[x] for x in (k - 1, k + 1) if 0 <= x < n]
                        if lens[k] > max(min_len, 0.15 * min(nb)):
                            ok = False
                if not ok:
                    continue
                if best is None or d < best[0]:
                    best = (d, p2, b2)
        if best is None:
            break
        pieces, bounds = best[1], best[2]
    return pieces, bounds


# --------------------------------------------------------------------------- tangent chains

def _rot(v):
    return np.array([-v[1], v[0]])


class _Chain:
    """A chain of lines and arcs as a designer draws it, fitted to points: per piece its
    start, heading, length and (arcs) curvature; consecutive pieces held together at their
    ends (heavily weighted rows) and, at smooth joints, in heading (pulled in by weight W,
    so a fit can start from kinked free pieces). The points of each piece (index runs of
    Q) are fitted by their distances to its curve, in the curvature form (no centre), so a
    nearly straight arc stays well behaved."""
    WP = 100.0

    def __init__(self, Q, closed, kinds, bounds):
        self.Q, self.closed, self.kinds, self.bounds = Q, closed, list(kinds), list(bounds)
        self.n = len(kinds)
        self.arcs = [k for k in range(self.n) if kinds[k] == "arc"]
        self.wind = (1 if _area(Q) > 0 else -1) if closed else 0
        self.smooth = [True] * self.n
        self.W = 100.0

    def unpack(self, x):
        n = self.n
        S = x[:4 * n].reshape(n, 4)
        K = np.zeros(n)
        K[self.arcs] = x[4 * n:]
        return S[:, 3], K, S

    def _pts(self, k):
        return _seg_pts(self.Q, *self.bounds[k], self.closed)

    def _joints(self):
        n = self.n
        return [(k, (k + 1) % n) for k in range(n if self.closed else n - 1)]

    @staticmethod
    def _end(p, th, L, k):
        h = 0.5 * k * L
        e = np.array([math.cos(th + h), math.sin(th + h)])
        sc = np.sinc(h / math.pi)
        dsc = (h * math.cos(h) - math.sin(h)) / (h * h) if abs(h) > 1e-4 else -h / 3.0
        end = p + L * sc * e
        te = np.array([math.cos(th + k * L), math.sin(th + k * L)])
        return end, te, 0.5 * L * L * (dsc * e + sc * _rot(e))

    def resid(self, x, points_only=False):
        L, K, S = self.unpack(x)
        out = []
        for k in range(self.n):
            p, th = S[k, :2], S[k, 2]
            v = self._pts(k) - p
            A = v @ np.array([-math.sin(th), math.cos(th)]) - 0.5 * K[k] * (v * v).sum(1)
            out.append(2 * A / (1 + np.sqrt(np.maximum(1 - 2 * K[k] * A, 0.0))))
        if points_only:
            return out
        for a, b in self._joints():
            end, _, _ = self._end(S[a, :2], S[a, 2], L[a], K[a])
            out.append(self.WP * (end - S[b, :2]))
            if self.smooth[b]:
                d = S[b, 2] - S[a, 2] - K[a] * L[a]
                out.append([self.W * math.atan2(math.sin(d), math.cos(d))])
        if not self.closed:
            t0 = np.array([math.cos(S[0, 2]), math.sin(S[0, 2])])
            end, te, _ = self._end(S[-1, :2], S[-1, 2], L[-1], K[-1])
            out.append([(self.Q[0] - S[0, :2]) @ t0, (self.Q[-1] - end) @ te])
        return np.concatenate([np.ravel(o) for o in out])

    def jac(self, x):
        L, K, S = self.unpack(x)
        n, m = self.n, len(x)
        cK = {k: 4 * n + i for i, k in enumerate(self.arcs)}
        rows = []
        for k in range(n):
            P = self._pts(k)
            p, th = S[k, :2], S[k, 2]
            t = np.array([math.cos(th), math.sin(th)])
            nrm = _rot(t)
            v = P - p
            A = v @ nrm - 0.5 * K[k] * (v * v).sum(1)
            sq = np.sqrt(np.maximum(1 - 2 * K[k] * A, 1e-12))
            den = (1 + sq) ** 2
            gA = (2 * (1 + sq) + 2 * A * K[k] / sq) / den
            J = np.zeros((len(P), m))
            J[:, 4 * k:4 * k + 2] = gA[:, None] * (-nrm[None, :] + K[k] * v)
            J[:, 4 * k + 2] = -gA * (v @ t)
            if k in cK:
                J[:, cK[k]] = gA * (-0.5 * (v * v).sum(1)) + 2 * A * A / (sq * den)
            rows.append(J)
        for a, b in self._joints():
            end, te, de = self._end(S[a, :2], S[a, 2], L[a], K[a])
            J = np.zeros((2, m))
            J[:, 4 * a:4 * a + 2] = np.eye(2)
            J[:, 4 * a + 2] = _rot(end - S[a, :2])
            J[:, 4 * a + 3] = te
            if a in cK:
                J[:, cK[a]] = de
            J[:, 4 * b:4 * b + 2] -= np.eye(2)
            rows.append(self.WP * J)
            if self.smooth[b]:
                J = np.zeros((1, m))
                J[0, 4 * b + 2] += 1
                J[0, 4 * a + 2] -= 1
                J[0, 4 * a + 3] -= K[a]
                if a in cK:
                    J[0, cK[a]] -= L[a]
                rows.append(self.W * J)
        if not self.closed:
            J = np.zeros((2, m))
            t0 = np.array([math.cos(S[0, 2]), math.sin(S[0, 2])])
            J[0, 0:2] = -t0
            J[0, 2] = (self.Q[0] - S[0, :2]) @ _rot(t0)
            k = n - 1
            end, te, de = self._end(S[k, :2], S[k, 2], L[k], K[k])
            w = self.Q[-1] - end
            # d[(Q - end) . te]: -dend . te + w . dte ; dte = rot(te) dheading
            J[1, 4 * k:4 * k + 2] = -te
            J[1, 4 * k + 2] = -_rot(end - S[k, :2]) @ te + w @ _rot(te)
            J[1, 4 * k + 3] = -(te @ te) + K[k] * (w @ _rot(te))
            if k in cK:
                J[1, cK[k]] = -de @ te + L[k] * (w @ _rot(te))
            rows.append(J)
        return np.vstack(rows)

    def x_from(self, pieces):
        """Parameters reproducing free-fitted pieces (joints shared, arcs finished)."""
        S, K = [], []
        for k, pc in enumerate(pieces):
            P = self._pts(k)
            ta = _travel(pc, pc["a"], P, False)
            th = math.atan2(ta[1], ta[0])
            if pc["kind"] == "line":
                L = max(float(np.linalg.norm(pc["b"] - pc["a"])), 0.05)
            else:
                ra = pc["a"] - pc["c"]
                ccw = ra[0] * ta[1] - ra[1] * ta[0] > 0
                sw = abs(pc["sweep"]) if "sweep" in pc else \
                    abs(_turn(ta, _travel(pc, pc["b"], P, True)))
                L = max(sw * pc["r"], 0.05)
                K.append((1.0 if ccw else -1.0) / pc["r"])
            S.append([pc["a"][0], pc["a"][1], th, L])
        return np.r_[np.ravel(S), K].astype(float)

    def solve(self, x, smooth, ramp=(3.0, 100.0), ftol=1e-6):
        self.smooth = list(smooth)
        for w in ramp:
            self.W = w
            x = least_squares(self.resid, x, jac=self.jac, method="lm", max_nfev=200,
                              ftol=ftol, xtol=ftol).x
        return x

    def ok(self, x):
        """No piece run backwards / shrunk to nothing."""
        return bool(np.all(self.unpack(x)[0] > 1e-3))

    def fit(self, x, smooth, win, rounds=3, ftol=1e-6):
        """Solve, move the joints to where the points fit best, solve again."""
        for it in range(rounds):
            x = self.solve(x, smooth, (3.0, 100.0) if it == 0 else (100.0,), ftol)
            if it == rounds - 1:
                break
            nb = _assign(self.pieces(x), self.Q, list(self.bounds), self.closed, win)
            if nb == self.bounds:
                break
            self.bounds = nb
        return x

    def errors(self, x):
        """(sum of squares, rms, max, points) per piece."""
        return [(float(np.sum(e ** 2)), float(np.sqrt(np.mean(e ** 2))),
                 float(np.abs(e).max()), len(e)) for e in self.resid(x, points_only=True)]

    def pieces(self, x):
        L, K, S = self.unpack(x)
        out = []
        for k in range(self.n):
            p, th = S[k, :2].copy(), S[k, 2]
            t = np.array([math.cos(th), math.sin(th)])
            if self.closed or k < self.n - 1:
                b = S[(k + 1) % self.n, :2].copy()
            else:
                b = self._end(p, th, L[k], K[k])[0]
            if self.kinds[k] == "line" or abs(K[k]) < 1e-9:
                out.append({"kind": "line", "p": p, "d": t, "a": p, "b": b})
            else:
                out.append({"kind": "arc", "c": p + _rot(t) / K[k], "r": 1 / abs(K[k]),
                            "a": p, "b": b})
        return out

    def drop(self, x, k):
        """Kinds, bounds and parameters with piece k taken out (its points shared by its
        neighbours, the one before it run on to the next)."""
        L, K, S = self.unpack(x)
        S = S.copy()
        n = self.n
        b2 = _drop_bounds(self.bounds, k, len(self.Q), self.closed)
        if (self.closed or k > 0):
            S[(k - 1) % n, 3] += L[k] / 2
        if k == 0 and not self.closed:
            S[1, :2] = S[0, :2]
            S[1, 3] += L[0]
        keep = [q for q in range(n) if q != k]
        kinds = [self.kinds[q] for q in keep]
        x2 = np.r_[np.ravel(S[keep]), [K[q] for q in keep if self.kinds[q] == "arc"]]
        return kinds, b2, x2

    def as_line(self, x, k):
        L, K, S = self.unpack(x)
        kinds = list(self.kinds)
        kinds[k] = "line"
        return kinds, list(self.bounds), np.r_[np.ravel(S), [K[q] for q in range(self.n)
                                                             if kinds[q] == "arc"]]


def _smooth_chain(Q, closed, pieces, bounds, tol, max_radius, win, min_len, most=240):
    """Free-fitted pieces (joined) refitted as one tangent-continuous chain: a joint is
    tangent unless the two pieces held tangent on their own points break the tolerance
    (max > tol, rms > tol / 2.5, or a mean square up by more than (tol / 5)^2) - then a
    corner. In the chain, pieces are dropped (a blend the tangent chain does without) and
    arcs become lines while every piece keeps max <= tol and rms <= tol / 2 and the
    chain rms <= tol / 3 (corners the pair test kept are tried tangent first); where the chain breaks the tolerance the worst joint is let go to
    a corner. The choices are made on every s-th point (at most `most`), the chain then
    refitted on all. Returns (pieces, bounds, tangent flags per joint) or None (the free
    pieces stand)."""
    nq = len(Q)
    s = max(1, int(math.ceil(nq / float(most))))
    if s > 1:
        ns = len(Q[::s])
        bs = [((i + s // 2) // s % ns, (j + s // 2) // s % ns) if closed else
              (min((i + s // 2) // s, ns - 1), min((j + s // 2) // s, ns - 1))
              for i, j in bounds]
        if not closed:
            bs[0], bs[-1] = (0, bs[0][1]), (bs[-1][0], ns - 1)
        if any(((j - i) % ns if closed else j - i) < 2 for i, j in bs):
            s = 1
    if s == 1:
        return _smooth_chain_on(Q, closed, pieces, bounds, tol, max_radius, win, min_len)
    got = _smooth_chain_on(Q[::s], closed, pieces, bs, tol, max_radius, max(2, win // s),
                           min_len, final=True)
    if got is None:
        return None
    ch, x, sm = got
    b2 = [(i * s % nq, j * s % nq) if closed else (i * s, min(j * s, nq - 1))
          for i, j in ch.bounds]
    if not closed:
        b2[-1] = (b2[-1][0], nq - 1)
    full = _Chain(Q, closed, ch.kinds, b2)
    try:
        x = full.fit(x, sm, win, rounds=2)
    except Exception:
        return None
    return _chain_out(full, x, sm, tol, closed)


def _chain_out(ch, x, sm, tol, closed):
    errs = ch.errors(x)
    if max(e[2] for e in errs) > 1.5 * tol:
        return None
    out = ch.pieces(x)
    m = ch.n
    L, K, S = ch.unpack(x)
    for a, b in ch._joints():         # a corner the fit left (nearly) tangent is tangent
        if not sm[b] and not (ch.kinds[a] == ch.kinds[b] == "line"):
            d = S[b, 2] - S[a, 2] - K[a] * L[a]
            if abs(math.atan2(math.sin(d), math.cos(d))) < math.radians(0.5):
                sm = list(sm)
                sm[b] = True
    flags = [sm[(t + 1) % m] for t in range(m if closed else m - 1)]
    for t in range(m if closed else m - 1):
        a, b = out[t], out[(t + 1) % m]
        a["join_b"] = b["join_a"] = "tangent" if flags[t] else "meet"
    return out, ch.bounds, flags


def _smooth_chain_on(Q, closed, pieces, bounds, tol, max_radius, win, min_len, final=False):
    cap, dms = tol / 2.0, (tol / 5.0) ** 2
    n = len(pieces)
    nj = n if closed else n - 1
    tang = []
    for t in range(nj):
        a, b = pieces[t], pieces[(t + 1) % n]
        if a["kind"] == "line" and b["kind"] == "line":
            tang.append(False)
            continue
        i, j = bounds[t][0], bounds[(t + 1) % n][1]
        P = _seg_pts(Q, i, j, closed)
        k = (bounds[t][1] - i) % len(Q) if closed else bounds[t][1] - i
        if k < 2 or len(P) - k < 3:
            tang.append(True)
            continue
        e = np.r_[_dist(a, P[:k + 1]), _dist(b, P[k:])]
        res = [(float(np.mean(e ** 2)), float(np.abs(e).max()))]
        ch = _Chain(P, False, [a["kind"], b["kind"]], [(0, k), (k, len(P) - 1)])
        try:
            xx = ch.fit(ch.x_from([a, b]), [True, True], win, rounds=2)
            e = np.concatenate(ch.resid(xx, points_only=True))
            res.append((float(np.mean(e ** 2)), float(np.abs(e).max())))
        except Exception:
            res = None
        tang.append(res is None or (res[1][1] <= tol and res[1][0] <= cap * cap and
                                    res[1][0] - res[0][0] <= dms))
    # flags per piece start (joint before piece k; k = 0: the closing joint)
    sm = [tang[(k - 1) % n] if (closed or k > 0) else True for k in range(n)]
    ch = _Chain(Q, closed, [p["kind"] for p in pieces], bounds)
    try:
        x = ch.fit(ch.x_from(pieces), sm, win)
    except Exception:
        return None

    def worse(errs, before, aff):
        if any(e[1] > cap for e in errs):
            return True
        mx = max(e[2] for e in errs)
        if mx > max(tol, max(e[2] for e in before)):
            return True
        tot = math.sqrt(sum(e[0] for e in errs) / max(sum(e[3] for e in errs), 1))
        return tot > max(tol / 3, math.sqrt(sum(e[0] for e in before) /
                                            max(sum(e[3] for e in before), 1)))

    def trial(kinds, b2, x2, sm2):
        c2 = _Chain(Q, closed, kinds, b2)
        try:
            xx = c2.fit(x2, sm2, win, rounds=2, ftol=1e-4)
        except Exception:
            return None, None
        return (c2, xx) if c2.ok(xx) else (None, None)
    # corners the pair test kept that the whole chain holds tangent
    for b in range(n):
        if sm[b] or not (closed or b > 0) or ch.kinds[b - 1] == ch.kinds[b] == "line":
            continue
        sm2 = list(sm)
        sm2[b] = True
        c2, xx = trial(ch.kinds, ch.bounds, x, sm2)
        errs = ch.errors(x)
        if c2 is not None and not worse(c2.errors(xx), errs, 0):
            ch, x, sm = c2, xx, sm2
    # pieces dropped (the shortest first: a blend the tangent chain does without) and arcs
    # that hold as lines (the flattest first), while the tolerance holds
    failed = set()
    for _ in range(2 * n):
        errs = ch.errors(x)
        L, K, _ = ch.unpack(x)
        done = False
        tries = [("drop", q, L[q]) for q in range(ch.n)] + \
            [("line", q, L[q] ** 2 * abs(K[q]) / 8) for q in range(ch.n)
             if ch.kinds[q] == "arc" and L[q] ** 2 * abs(K[q]) / 8 < tol]
        tries.sort(key=lambda t: (t[0] != "line", t[2]))
        for op, q, _v in tries:
            if ch.n <= (2 if closed else 1):
                break
            key = (op, tuple(ch.kinds), tuple(np.round(ch.pieces(x)[q]["a"], 1)))
            if key in failed:
                continue
            nb = [(q - 1) % ch.n, q, (q + 1) % ch.n] if closed else \
                [r for r in (q - 1, q, q + 1) if 0 <= r < ch.n]
            aff = sum(errs[r][3] for r in set(nb))
            if op == "drop":
                kinds, b2, x2 = ch.drop(x, q)
                sm2 = sm[:q] + sm[q + 1:]
                j = q % len(sm2)
                if closed or 0 < q < ch.n - 1:
                    # the joint left is tangent if either was (two lines meet at a corner)
                    sm2[j] = bool(sm[q] or sm[(q + 1) % ch.n]) and not (
                        kinds[j - 1] == kinds[j] == "line")
            else:
                kinds, b2, x2 = ch.as_line(x, q)
                sm2 = list(sm)
            c2, xx = trial(kinds, b2, x2, sm2)
            if c2 is not None and op == "drop" and not sm2[j] and (closed or 0 < q < ch.n - 1):
                # a corner takes the place of a piece only if that was short (a small round
                # the tolerance swallows, not a face)
                L2, K2, S2 = c2.unpack(xx)
                d = S2[j, 2] - S2[j - 1, 2] - K2[j - 1] * L2[j - 1]
                nb = [L[(q - 1) % ch.n], L[(q + 1) % ch.n]]
                if abs(math.atan2(math.sin(d), math.cos(d))) > math.radians(20) and \
                        L[q] > max(min_len, 0.15 * min(nb)):
                    c2 = None
            if c2 is None or worse(c2.errors(xx), errs, aff):
                failed.add(key)
                continue
            ch, x, sm = c2, xx, sm2
            done = True
            break
        if not done:
            break
    # where the chain breaks the tolerance, let the joint nearest the worst point go
    for _ in range(3):
        errs = ch.errors(x)
        if max(e[2] for e in errs) <= tol:
            break
        q = int(np.argmax([e[2] for e in errs]))
        e = np.abs(ch.resid(x, points_only=True)[q])
        at = int(np.argmax(e))
        cand = [(q + 1) % ch.n, q] if at > len(e) / 2 else [q, (q + 1) % ch.n]
        cand = [c for c in cand if sm[c] and (closed or c > 0)]
        if not cand:
            break
        sm2 = list(sm)
        sm2[cand[0]] = False
        c2, xx = trial(ch.kinds, ch.bounds, x, sm2)
        if c2 is None or max(e[2] for e in c2.errors(xx)) >= max(e[2] for e in errs):
            break
        ch, x, sm = c2, xx, sm2
    if final:
        return ch, x, sm
    return _chain_out(ch, x, sm, tol, closed)


def _count_raw(pieces, uv, raw):
    """n_raw per piece: how many of the mesh's own crossing points lie on it (nearest)."""
    if raw is None or not len(pieces):
        return
    R = uv[np.asarray(raw, bool)]
    pts = np.concatenate([pc["pts"] for pc in pieces])
    lab = np.concatenate([np.full(len(pc["pts"]), k) for k, pc in enumerate(pieces)])
    if not len(R):
        return
    _, j = nearest(pts, R)
    cnt = np.bincount(lab[j], minlength=len(pieces))
    for pc, k in zip(pieces, cnt):
        pc["n_raw"] = int(k)


def _absorb_stubs(pieces, bounds, Q, closed, min_len, step):
    """The shortest piece under min_len (a real small round - an arc turning 30 deg or more
    - stays) is taken out, its points split between its neighbours."""
    n = len(pieces)
    if n < 3 if closed else n < 2:
        return pieces, bounds, False
    lens = []
    for t, (i, j) in enumerate(bounds):
        k = (j - i) % len(Q) if closed else j - i
        L = k * step
        keep = pieces[t]["kind"] != "line" and L / max(pieces[t]["r"], 1e-9) > math.radians(30)
        lens.append(L if not keep else np.inf)
    t = int(np.argmin(lens))
    if lens[t] >= min_len or (not closed and t in (0, n - 1) and n < 3):
        return pieces, bounds, False
    i, j = bounds[t]
    if closed:
        mid = (i + ((j - i) % len(Q)) // 2) % len(Q)
        pv, nx = (t - 1) % n, (t + 1) % n
        bounds[pv] = (bounds[pv][0], mid)
        bounds[nx] = (mid, bounds[nx][1])
    elif t == 0:
        bounds[1] = (bounds[0][0], bounds[1][1])
    elif t == n - 1:
        bounds[n - 2] = (bounds[n - 2][0], bounds[n - 1][1])
    else:
        mid = (i + j) // 2
        bounds[t - 1] = (bounds[t - 1][0], mid)
        bounds[t + 1] = (mid, bounds[t + 1][1])
    del pieces[t], bounds[t]
    pieces = [_refit(pc, _seg_pts(Q, a, b, closed)) for pc, (a, b) in zip(pieces, bounds)]
    return pieces, bounds, True


def _tangent_at(pc, q):
    if pc["kind"] == "line":
        return pc["d"]
    v = q - pc["c"]
    return _unit(np.array([-v[1], v[0]]))


def _joint_sigma(a, b, q, s):
    """How well a joint is placed along its pieces: s / sin(turn) for a clear corner, at
    most sqrt(2 R s) where the pieces run on tangent (the place along a tangent join is
    loose)."""
    ta, tb = _tangent_at(a, q), _tangent_at(b, q)
    sn = abs(float(ta[0] * tb[1] - ta[1] * tb[0]))
    rs = [p["r"] for p in (a, b) if p["kind"] != "line"]
    cap = math.sqrt(2 * min(rs) * s) if rs else np.inf
    return float(min(s / max(sn, 1e-6), cap, 1e3))


def _n_arcs(uv, closed, n, step):
    """A chain as n arcs end to end: breaks spread by length, then moved one by one to
    where the two arcs beside them fit best."""
    Q = _resample(uv, closed, step)
    N = len(Q)
    if N < 4 * n:
        raise ValueError("chain too short for %d arcs" % n)
    if closed:
        b = list(np.linspace(0, N, n + 1).round().astype(int)[:-1])
        bounds = [(b[t], b[(t + 1) % n]) for t in range(n)]
    else:
        b = list(np.linspace(0, N - 1, n + 1).round().astype(int))
        bounds = [(b[t], b[t + 1]) for t in range(n)]

    def cost(bd):
        tot = 0.0
        pcs = []
        for i, j in bd:
            P = _seg_pts(Q, i, j, closed)
            pc = _new_piece("arc", P)
            pcs.append(pc)
            tot += float(np.sum(_dist(pc, P) ** 2))
        return tot, pcs
    best, pieces = cost(bounds)
    span = max(2, N // (4 * n))
    for _ in range(4):
        improved = False
        for t in range(n if closed else n - 1):
            for dk in (-span, span, -span // 2, span // 2, -1, 1):
                bd = list(bounds)
                k = (bd[t][1] + dk) % N if closed else bd[t][1] + dk
                nxt = (t + 1) % n
                if not closed and not (bd[t][0] + 3 < k < bd[nxt][1] - 3):
                    continue
                bd[t] = (bd[t][0], k)
                bd[nxt] = (k, bd[nxt][1])
                if any(len(_seg_pts(Q, i, j, closed)) < 4 for i, j in bd):
                    continue
                c, pcs = cost(bd)
                if c < best - 1e-9:
                    best, bounds, pieces, improved = c, bd, pcs, True
        if not improved:
            span = max(1, span // 2)
    return Q, bounds, pieces


# --------------------------------------------------------------------------- evidence

_CORR = 0.5     # mm along a section over which scan noise is taken as correlated


def _evidence(pc, scatter):
    """residual, sigma and the numbers nominal reads, for one piece."""
    P = pc["pts"]
    r = _dist(pc, P)
    n = len(P)
    rms = float(np.sqrt(np.mean(r ** 2)))
    s = max(float(np.sqrt(np.sum(r ** 2) / max(n - 3, 1))), scatter)
    L = _piece_length(pc)
    n_eff = float(min(n, max(3.0, L / _CORR)))
    if pc.get("n_raw") is not None:
        n_eff = float(min(n_eff, max(3.0, pc["n_raw"])))
    pc["residual"] = {"rms": _r(rms), "max": _r(np.abs(r).max()), "points": int(n)}
    if pc["kind"] == "line":
        t = (P - pc["p"]) @ pc["d"]
        spread = math.sqrt(max(np.sum((t - t.mean()) ** 2) * n_eff / n, 1e-12))
        pc["sigma"] = {"dirDeg": math.degrees(s / spread), "placeMm": s / math.sqrt(n_eff)}
    else:
        D = P - pc["c"]
        rr = np.maximum(np.linalg.norm(D, axis=1), 1e-12)
        J = np.c_[-D / rr[:, None], -np.ones(n)]
        try:
            cov = np.linalg.inv(J.T @ J) * s * s * n / n_eff
            sr = math.sqrt(max(cov[2, 2], 0))
            sc = math.sqrt(max(np.linalg.eigvalsh(cov[:2, :2]).max(), 0))
        except np.linalg.LinAlgError:
            sr = sc = float("inf")
        pc["sigma"] = {"radiusMm": sr, "centerMm": sc}
    pc["s"] = s
    return pc


def _piece_length(pc):
    if pc["kind"] == "line":
        return float(np.linalg.norm(pc["b"] - pc["a"])) if "a" in pc else 0.0
    if pc["kind"] == "circle":
        return 2 * math.pi * pc["r"]
    return abs(pc.get("sweep", 0.0)) * pc["r"]


def nominal(value, sigma, steps=(10, 5, 1, 0.5, 0.1), floor=0.02):
    """The round value a designer would draw beside a measured one: the coarsest step
    whose multiple lies within max(2 sigma, floor) of it (else the finest step's)."""
    v = float(value)
    lim = max(2 * (sigma if np.isfinite(sigma) else 0.0), floor)
    best = round(v / steps[-1]) * steps[-1]
    for st in steps:
        q = round(v / st) * st
        if abs(q - v) <= lim and (q != 0 or abs(v) < lim):
            best = q
            break
    off = best - v
    return {"measured": _r(v), "nominal": _r(best, 4), "off": _r(off),
            "sigmas": _r(abs(off) / sigma, 2) if sigma and np.isfinite(sigma) and sigma > 0
            else None}


def _lean(deg):
    a = deg % 180.0
    return min(a, abs(a - 90), 180 - a)


def piece_report(pc, fr, pid, brief=False):
    """A piece as the read tools give it: sheet and world, with its evidence."""
    W = lambda q: _r(fr.to_world(q)[0])
    if pc["kind"] == "line":
        d = pc["b"] - pc["a"]
        ang = math.degrees(_ang(d))
        L = float(np.linalg.norm(d))
        row = {"id": pid, "kind": "line", "a": _r(pc["a"]), "b": _r(pc["b"]),
               "length": _r(L), "angleDeg": _r(ang, 3), "leanDeg": _r(_lean(ang), 3),
               "world": {"a": W(pc["a"]), "b": W(pc["b"])}}
        sg = pc.get("sigma", {})
        if not brief and sg:
            row["sigma"] = {"dirDeg": _r(sg["dirDeg"]), "placeMm": _r(sg["placeMm"])}
            sl = _q(pc.get("sa", sg["placeMm"]), pc.get("sb", sg["placeMm"]))
            row["nominal"] = {"length": nominal(L, sl),
                              "angleDeg": nominal(ang, sg["dirDeg"], steps=(45, 15, 5, 1, 0.5),
                                                  floor=0.05)}
    else:
        row = {"id": pid, "kind": pc["kind"], "center": _r(pc["c"]), "radius": _r(pc["r"])}
        row["world"] = {"center": W(pc["c"])}
        if pc["kind"] == "arc":
            row.update(a=_r(pc["a"]), b=_r(pc["b"]), start=_r(pc["start"]),
                       sweep=_r(pc["sweep"]))
            mid = pc["c"] + pc["r"] * np.array([math.cos(pc["start"] + pc["sweep"] / 2),
                                                math.sin(pc["start"] + pc["sweep"] / 2)])
            row["world"].update(a=W(pc["a"]), b=W(pc["b"]), mid=W(mid))
        sg = pc.get("sigma", {})
        if not brief and sg:
            row["sigma"] = {"radiusMm": _r(sg["radiusMm"]), "centerMm": _r(sg["centerMm"])}
            row["nominal"] = {"radius": nominal(pc["r"], sg["radiusMm"])}
    if "residual" in pc:
        row["residual"] = pc["residual"] if not brief else {"rms": pc["residual"]["rms"]}
    if brief:
        row = {k: row[k] for k in ("id", "kind", "radius", "world", "residual") if k in row}
    return row


# --------------------------------------------------------------------------- candidates

def _sig_mm(pc):
    sg = pc.get("sigma") or {}
    if pc["kind"] == "line":
        return sg.get("placeMm")
    v = [sg.get("radiusMm"), sg.get("centerMm")]
    v = [x for x in v if x is not None]
    return max(v) if v else None


def _q(*xs):
    """Combined sigma (None if any is unknown)."""
    if any(x is None or not np.isfinite(x) for x in xs):
        return None
    return math.sqrt(sum(x * x for x in xs))


def _cand(kind, ids, off, unit, sigma, constraints, **kw):
    c = {"kind": kind, "pieces": list(ids), "off": _r(off), "unit": unit,
         "sigma": _r(sigma) if sigma is not None else None,
         "sigmas": _r(abs(off) / sigma, 2) if sigma else None, "constraints": constraints}
    c.update(kw)
    return c


def find_candidates(pieces, net=None, neighbours=None, axes=True, limit=60):
    """Relations the pieces nearly hold. pieces: dicts with "id", "kind" ('line' | 'arc' |
    'circle'), geometry (line: "a", "b"; arc / circle: "c", "r"; arc: "a", "b"), "sigma" (as
    _evidence gives), "refs" {"a", "b", "c": point ids for constraints}; neighbours: set of
    frozenset id pairs that are joined. Returns candidates nearest the mark first."""
    net = dict({"angleDeg": 5.0, "mm": 1.0}, **(net or {}))
    na, nm = float(net["angleDeg"]), float(net["mm"])
    nb = neighbours or set()
    lines = [p for p in pieces if p["kind"] == "line"]
    rounds = [p for p in pieces if p["kind"] in ("arc", "circle")]
    sg = lambda p, k: (p.get("sigma") or {}).get(k)
    out = []

    def ldir(p):
        return _unit(np.asarray(p["b"], float) - np.asarray(p["a"], float))

    def pt_line(q, p):
        d = ldir(p)
        w = np.asarray(q, float) - np.asarray(p["a"], float)
        return float(w[1] * d[0] - w[0] * d[1])
    level = {}
    for p in lines:
        ang = math.degrees(_ang(ldir(p))) % 180
        offh = min(ang, 180 - ang)
        offv = abs(ang - 90)
        if offh <= na:
            level[p["id"]] = "h"
            out.append(_cand("horizontal", [p["id"]], offh, "deg", sg(p, "dirDeg"),
                             [["horizontal", p["id"]]]))
        elif offv <= na:
            level[p["id"]] = "v"
            out.append(_cand("vertical", [p["id"]], offv, "deg", sg(p, "dirDeg"),
                             [["vertical", p["id"]]]))
        if axes:
            for ax, k, kind in (("X", 1, "h"), ("Y", 0, "v")):
                if level.get(p["id"]) == kind:
                    off = max(abs(p["a"][k]), abs(p["b"][k]))
                    if off <= nm:
                        out.append(_cand("onDatum", [p["id"]], off, "mm", sg(p, "placeMm"),
                                         [["collinear", ax, p["id"]]], datum=ax))
    for i, p in enumerate(lines):
        for q in lines[i + 1:]:
            dp, dq = ldir(p), ldir(q)
            cr = abs(float(dp[0] * dq[1] - dp[1] * dq[0]))
            ang = math.degrees(math.asin(min(1.0, cr)))
            same_axis = level.get(p["id"]) and level.get(p["id"]) == level.get(q["id"])
            cross_axis = level.get(p["id"]) and level.get(q["id"]) and not same_axis
            sd = _q(sg(p, "dirDeg"), sg(q, "dirDeg"))
            if ang <= na:
                if not same_axis:
                    out.append(_cand("parallel", [p["id"], q["id"]], ang, "deg", sd,
                                     [["parallel", p["id"], q["id"]]]))
                off = max(abs(pt_line(q["a"], p)), abs(pt_line(q["b"], p)))
                if off <= nm:
                    out.append(_cand("collinear", [p["id"], q["id"]], off, "mm",
                                     _q(sg(p, "placeMm"), sg(q, "placeMm")),
                                     [["collinear", p["id"], q["id"]]]))
            elif 90 - ang <= na and not cross_axis:
                out.append(_cand("perpendicular", [p["id"], q["id"]], 90 - ang, "deg", sd,
                                 [["perpendicular", p["id"], q["id"]]]))
            Lp = float(np.linalg.norm(np.subtract(p["b"], p["a"])))
            Lq = float(np.linalg.norm(np.subtract(q["b"], q["a"])))
            if abs(Lp - Lq) <= nm:
                sl = _q(sg(p, "lengthMm") or sg(p, "placeMm"), sg(q, "lengthMm") or
                        sg(q, "placeMm"))
                out.append(_cand("equal", [p["id"], q["id"]], abs(Lp - Lq), "mm", sl,
                                 [["equal", p["id"], q["id"]]], what="length"))
            if frozenset((p["id"], q["id"])) in nb:
                dot = float(dp @ dq)
                a = math.degrees(math.atan2(cr, dot))
                for nomv in (15, 5):
                    q_ = round(a / nomv) * nomv
                    if abs(q_ - a) <= na and q_ % 90 != 0:
                        out.append(_cand("angle", [p["id"], q["id"]], abs(q_ - a), "deg", sd,
                                         [{"dim": "angle", "refs": [p["id"], q["id"]],
                                           "expr": "%g deg" % q_}],
                                         nominal={"measured": _r(a, 3), "nominal": q_}))
                        break
    for p in rounds:
        for q in pieces:
            if q is p or frozenset((p["id"], q["id"])) not in nb:
                continue
            if q["kind"] == "line":
                h = abs(pt_line(p["c"], q))
                off = abs(h - p["r"])
                s = _q(sg(q, "placeMm"), sg(p, "radiusMm"), sg(p, "centerMm"))
            elif q["kind"] in ("arc", "circle") and q["id"] > p["id"]:
                dc = float(np.linalg.norm(np.subtract(p["c"], q["c"])))
                off = min(abs(dc - abs(p["r"] - q["r"])), abs(dc - (p["r"] + q["r"])))
                s = _q(sg(p, "radiusMm"), sg(q, "radiusMm"), sg(p, "centerMm"),
                       sg(q, "centerMm"))
            else:
                continue
            if off <= nm:
                out.append(_cand("tangent", [p["id"], q["id"]], off, "mm", s,
                                 [["tangent", p["id"], q["id"]]]))
    order = {p["id"]: i for i, p in enumerate(pieces)}
    for i, p in enumerate(rounds):
        for q in rounds[i + 1:]:
            near = p["kind"] == "circle" and q["kind"] == "circle" or (
                p.get("chain") == q.get("chain") and _gap(order, p, q, pieces) <= 2)
            s = _q(sg(p, "radiusMm"), sg(q, "radiusMm"))
            if near and abs(p["r"] - q["r"]) <= nm:
                out.append(_cand("equal", [p["id"], q["id"]], abs(p["r"] - q["r"]), "mm", s,
                                 [["equal", p["id"], q["id"]]], what="radius"))
            dc = float(np.linalg.norm(np.subtract(p["c"], q["c"])))
            if dc <= nm and p["refs"].get("c") != q["refs"].get("c"):
                out.append(_cand("concentric", [p["id"], q["id"]], dc, "mm",
                                 _q(sg(p, "centerMm"), sg(q, "centerMm")),
                                 [["concentric", p["id"], q["id"]]]))
            if axes:
                for ax, k in (("Y", 0), ("X", 1)):
                    mc = np.array(p["c"], float)
                    mc[k] = -mc[k]
                    off = float(np.linalg.norm(mc - np.asarray(q["c"], float)))
                    if off <= nm and abs(p["c"][k]) > nm and abs(p["r"] - q["r"]) <= nm:
                        out.append(_cand("symmetric", [p["id"], q["id"]], max(
                            off, abs(p["r"] - q["r"])), "mm",
                            _q(sg(p, "centerMm"), sg(q, "centerMm")),
                            [["symmetric", p["refs"]["c"], q["refs"]["c"], ax],
                             ["equal", p["id"], q["id"]]], axis=ax))
    if axes:
        for p in rounds:
            for ax, k in (("X", 1), ("Y", 0)):
                off = abs(p["c"][k])
                if off <= nm:
                    out.append(_cand("onDatum", [p["id"]], off, "mm", sg(p, "centerMm"),
                                     [["coincident", p["refs"]["c"], ax]], datum=ax))
        for i, p in enumerate(lines):
            for q in lines[i + 1:]:
                for ax, k in (("Y", 0), ("X", 1)):
                    A, B = np.asarray(p["a"], float), np.asarray(p["b"], float)
                    C, D = np.asarray(q["a"], float), np.asarray(q["b"], float)
                    mA, mB = A.copy(), B.copy()
                    mA[k], mB[k] = -mA[k], -mB[k]
                    o1 = max(np.linalg.norm(mA - C), np.linalg.norm(mB - D))
                    o2 = max(np.linalg.norm(mA - D), np.linalg.norm(mB - C))
                    off, pair = (o1, ((p["refs"]["a"], q["refs"]["a"]), (p["refs"]["b"],
                                                                         q["refs"]["b"]))) \
                        if o1 <= o2 else (o2, ((p["refs"]["a"], q["refs"]["b"]),
                                               (p["refs"]["b"], q["refs"]["a"])))
                    if off <= nm and min(abs(A[k]), abs(B[k])) > 1e-6 and \
                            np.linalg.norm(mA - A) > nm:
                        cons = [["symmetric", x, y, ax] for x, y in pair if x != y]
                        out.append(_cand("symmetric", [p["id"], q["id"]], off, "mm",
                                         _q(sg(p, "lengthMm") or sg(p, "placeMm"),
                                            sg(q, "lengthMm") or sg(q, "placeMm")), cons,
                                         axis=ax))
    out = [c for c in out if c["off"] is not None]
    out.sort(key=lambda c: (c["sigmas"] if c["sigmas"] is not None else 1e9, c["off"]))
    return out[:limit]


def _gap(order, p, q, pieces):
    i, j = order[p["id"]], order[q["id"]]
    n = len([x for x in pieces if x.get("chain") == p.get("chain")])
    d = abs(i - j)
    return min(d, n - d) if p.get("closed_chain") else d



def _cand_view(pcs):
    """Pieces as candidates() reads them (plain lists for the geometry)."""
    out = []
    for pc in pcs:
        v = {"id": pc["id"], "kind": pc["kind"], "sigma": pc.get("sigma"),
             "refs": pc.get("refs", {}), "chain": pc.get("chain"),
             "closed_chain": pc.get("closed_chain")}
        if pc["kind"] == "line":
            v["a"], v["b"] = list(pc["a"]), list(pc["b"])
            if v["sigma"] is not None and ("sa" in pc or "sb" in pc):
                sp = v["sigma"]["placeMm"]
                v["sigma"] = dict(v["sigma"], lengthMm=_q(pc.get("sa", sp), pc.get("sb", sp)))
        else:
            v["c"], v["r"] = list(pc["c"]), float(pc["r"])
            if pc["kind"] == "arc":
                v["a"], v["b"] = list(pc["a"]), list(pc["b"])
        out.append(v)
    return out



def _offset_piece(pc, side, r):
    if pc["kind"] == "line":
        nl = np.array([-pc["d"][1], pc["d"][0]])
        return {"kind": "line", "p": pc["p"] + side * r * nl, "d": pc["d"]}
    return {"kind": "arc", "c": pc["c"], "r": pc["r"] + side * r}


def _fillet_geom(pa, pb, side_a, side_b, r, P):
    """Centre and tangent points of a round of radius r between two pieces near P."""
    oa, ob = _offset_piece(pa, side_a, r), _offset_piece(pb, side_b, r)
    if oa["kind"] == "arc" and oa["r"] <= 0 or ob["kind"] == "arc" and ob["r"] <= 0:
        return None
    C, how = _meet(oa, ob, P, 50 * r + 10)
    if how != "meet":
        return None
    return C, _foot(pa, C), _foot(pb, C)


def _in_wedge(X, C, Ta, Tb):
    a, b = Ta - C, Tb - C
    cr = a[0] * b[1] - a[1] * b[0]
    xa = a[0] * (X - C)[:, 1] - a[1] * (X - C)[:, 0]
    xb = (X - C)[:, 0] * b[1] - (X - C)[:, 1] * b[0]
    return (xa * np.sign(cr) >= 0) & (xb * np.sign(cr) >= 0)


def _round_cost(pa, pb, side_a, side_b, P, far_a, far_b, X, r):
    g = _fillet_geom(pa, pb, side_a, side_b, r, P)
    if g is None:
        return np.inf, None
    C, Ta, Tb = g
    w = _in_wedge(X, C, Ta, Tb)
    d = np.full(len(X), np.inf)
    d[w] = np.abs(np.linalg.norm(X[w] - C, axis=1) - r)
    ua = ((X - Ta) @ (far_a - Ta)) >= 0
    ub = ((X - Tb) @ (far_b - Tb)) >= 0
    d = np.minimum(d, np.where(ua, np.abs(_dist(pa, X)), np.inf))
    d = np.minimum(d, np.where(ub, np.abs(_dist(pb, X)), np.inf))
    d = np.minimum(d, np.minimum(np.linalg.norm(X - Ta, axis=1), np.linalg.norm(X - Tb,
                                                                                axis=1)))
    return float(np.sum(d ** 2)), (C, Ta, Tb, w)



# =========================================================================== stacks

def _axis_crossing(fr, axis_pd):
    p, a = axis_pd
    den = a @ fr.n
    if abs(den) < 1e-9:
        return None
    t = ((fr.o - p) @ fr.n) / den
    return fr.to_uv(p + t * a)[0]


def _chain_summary(c, fr, pieces=False, detail=0.5, tolerance=None, axis=None):
    uv = c["uv"]
    cen = _centroid(uv, c["closed"])
    lo, hi = uv.min(0), uv.max(0)
    row = {"index": c.get("index"), "closed": c["closed"], "centre": _r(cen),
           "world": _r(fr.to_world(cen)[0]), "area": _r(abs(_area(uv)), 3) if c["closed"]
           else 0.0, "box": {"min": _r(lo), "max": _r(hi)}, "size": _r(hi - lo),
           "length": _r(_length(uv, c["closed"]), 3)}
    for k in ("run", "joined"):
        if k in c:
            row[k] = c[k]
    if len(uv) >= 8:
        sc = chain_scatter(uv, c["closed"])
        cc, r = _fit_circle(_resample(uv, c["closed"], 0.25))
        e = np.linalg.norm(uv - cc, axis=1) - r
        rms = float(np.sqrt(np.mean(e ** 2)))
        if rms <= max(2 * sc, 0.004 * r):
            row["circle"] = {"center": _r(cc), "radius": _r(r), "rms": _r(rms),
                             "world": _r(fr.to_world(cc)[0])}
    if axis is not None:
        x = _axis_crossing(fr, axis)
        if x is not None:
            cc = np.asarray(row["circle"]["center"]) if "circle" in row else cen
            d = cc - x
            row["fromAxis"] = {"mm": _r(np.linalg.norm(d)),
                               "towardDeg": _r(math.degrees(math.atan2(d[1], d[0])), 2)}
    if pieces and len(uv) >= 8:
        fp = fit_pieces(uv, c["closed"], tolerance, detail, raw=c.get("raw"))
        row["pieces"] = []
        for k, pc in enumerate(fp["pieces"]):
            _evidence(pc, fp["scatter"])
            row["pieces"].append(piece_report(pc, fr, "p%d" % k, brief=True))
    return row


def _slope(h, y):
    h, y = np.asarray(h, float), np.asarray(y, float)
    if len(h) < 2 or np.ptp(h) < 1e-9:
        return 0.0, 0.0
    A = np.c_[h, np.ones_like(h)]
    co, *_ = np.linalg.lstsq(A, y, rcond=None)
    return float(co[0]), float(np.sqrt(np.mean((A @ co - y) ** 2)))


def _round_track(h, y):
    """A circle through (h, y) points (a round's or dome's radius), vs a line."""
    h, y = np.asarray(h, float), np.asarray(y, float)
    if len(h) < 4:
        return None
    P = np.c_[h, y]
    try:
        c, r = _fit_circle(P)
    except Exception:
        return None
    rms = float(np.sqrt(np.mean((np.linalg.norm(P - c, axis=1) - r) ** 2)))
    _, lin = _slope(h, y)
    return {"radius": _r(r), "center": _r(c), "rms": _r(rms), "linearRms": _r(lin)}


def _tracks(levels, fr0, axis):
    """Chains followed across the offsets by their centre (a track starts anew where a
    chain opens or closes, or its size / area changes by more than ~30 %)."""
    tracks = []
    for lv in levels:
        h = lv["offset"]
        used = set()
        for ch in lv["chains"]:
            best = None
            for ti, tr in enumerate(tracks):
                if ti in used or tr["last_h"] == h:
                    continue
                last = tr["levels"][-1]
                if last["closed"] != ch["closed"]:
                    continue
                d = np.linalg.norm(np.subtract(last["centre"], ch["centre"]))
                sz = max(max(last["size"]), max(ch["size"]), 1e-6)
                if d > 0.5 * sz:
                    continue
                if ch["closed"] and last["area"] > 0 and not (
                        0.7 < ch["area"] / last["area"] < 1.0 / 0.7):
                    continue
                if not ch["closed"] and not (0.7 < max(ch["size"]) / max(max(last["size"]),
                                                                        1e-9) < 1 / 0.7):
                    continue
                if best is None or d < best[0]:
                    best = (d, ti)
            if best is None:
                tracks.append({"levels": [], "offsets": [], "last_h": None})
                ti = len(tracks) - 1
            else:
                ti = best[1]
            used.add(ti)
            tracks[ti]["levels"].append(ch)
            tracks[ti]["offsets"].append(h)
            tracks[ti]["last_h"] = h
    out = []
    for tr in tracks:
        H = np.asarray(tr["offsets"], float)
        L = tr["levels"]
        row = {"offsets": _r(H, 3), "chains": [c["index"] for c in L],
               "closed": L[0]["closed"]}
        if len(H) >= 2:
            cu = [c["circle"]["center"] if "circle" in c else c["centre"] for c in L]
            su, _ = _slope(H, [p[0] for p in cu])
            sv, _ = _slope(H, [p[1] for p in cu])
            drift = math.hypot(su, sv)
            ax = _unit(fr0.n + su * fr0.u + sv * fr0.v)
            row["tiltDeg"] = _r(math.degrees(math.atan(drift)), 3)
            row["axis"] = _r(ax)
            row["towardDeg"] = _r(math.degrees(math.atan2(sv, su)), 2) if drift > 1e-9 else None
            lo = np.array([c["box"]["min"] for c in L])
            hi = np.array([c["box"]["max"] for c in L])
            dr = {}
            for name, y, sgn in (("+u", hi[:, 0], 1), ("-u", lo[:, 0], -1),
                                 ("+v", hi[:, 1], 1), ("-v", lo[:, 1], -1)):
                sl, _ = _slope(H, y)
                dr[name] = _r(math.degrees(math.atan(sgn * sl)), 3)
            row["draftDeg"] = dr
            if all("circle" in c for c in L):
                sr, _ = _slope(H, [c["circle"]["radius"] for c in L])
                row["taperDeg"] = _r(math.degrees(math.atan(sr)), 3)
            if len(H) >= 4:
                best = None
                series = [("+u", hi[:, 0]), ("-u", lo[:, 0]), ("+v", hi[:, 1]),
                          ("-v", lo[:, 1])]
                if all("circle" in c for c in L):
                    series.append(("radius", [c["circle"]["radius"] for c in L]))
                for name, y in series:
                    rt = _round_track(H, y)
                    if rt and rt["rms"] < 0.5 * rt["linearRms"] and (
                            best is None or rt["linearRms"] > best["linearRms"]):
                        best = dict(rt, side=name)
                if best:
                    row["round"] = best
        if axis is not None and any("fromAxis" in c for c in L):
            row["fromAxis"] = [c.get("fromAxis") for c in L]
        out.append(row)
    return out


# =========================================================================== outline

def _rdp(P, tol, closed):
    """Ramer-Douglas-Peucker corner indices of a polyline (a closed one split at its two
    farthest points)."""
    Pp = np.vstack([P, P[:1]]) if closed else P

    def rec(i, j):
        if j <= i + 1:
            return [i, j]
        A, B = Pp[i], Pp[j]
        d = B - A
        L = np.linalg.norm(d)
        Q = Pp[i + 1:j]
        e = np.abs((Q - A)[:, 0] * d[1] - (Q - A)[:, 1] * d[0]) / L if L > 1e-12 else \
            np.linalg.norm(Q - A, axis=1)
        k = int(np.argmax(e))
        if e[k] <= tol:
            return [i, j]
        return rec(i, i + 1 + k)[:-1] + rec(i + 1 + k, j)
    if closed:
        far = int(np.argmax(np.linalg.norm(P - P[0], axis=1)))
        idx = rec(0, far)[:-1] + rec(far, len(P))[:-1]
        return [i % len(P) for i in idx]
    return rec(0, len(P) - 1)


def _poly_dev(uv, closed, C, Cclosed):
    Q = np.vstack([C, C[:1]]) if Cclosed else C
    A, B = Q[:-1], Q[1:]
    AB = B - A
    best = np.full(len(uv), np.inf)
    for i0 in range(0, len(uv), 2000):
        X = uv[i0:i0 + 2000]
        t = np.clip(((X[:, None] - A) * AB).sum(-1) / np.maximum((AB * AB).sum(-1), 1e-12),
                    0, 1)
        best[i0:i0 + 2000] = np.linalg.norm(X[:, None] - (A + t[..., None] * AB),
                                            axis=-1).min(1)
    return best


# =========================================================================== periodic

def read_periodic(uv, closed, fr, normals=None):
    """Regular teeth along a chain: the trend (a line or an arc through the chain), the
    chain's offset off it along the trend, crests and troughs at its extremes, the pitch
    as a regular comb through the crests, depth, riser and facet (the shorter and longer
    part of a tooth), the crest and trough envelopes and the profile as a polyline."""
    P = np.asarray(uv, float)
    c0, d0 = _fit_line(P)
    el = (P - c0)[:, 1] * d0[0] - (P - c0)[:, 0] * d0[1]
    cc, rr = _fit_circle(P)
    ec = np.linalg.norm(P - cc, axis=1) - rr
    line = np.sqrt(np.mean(ec ** 2)) >= 0.8 * np.sqrt(np.mean(el ** 2)) or \
        rr > 20 * np.ptp(P, axis=0).max()
    if line:
        s = (P - c0) @ d0
        h = el
        trend = {"kind": "line", "point": _r(c0), "angleDeg": _r(math.degrees(_ang(d0)), 3)}
    else:
        th = np.unwrap(np.arctan2(P[:, 1] - cc[1], P[:, 0] - cc[0]))
        s = th * rr
        h = ec
        trend = {"kind": "arc", "center": _r(cc), "radius": _r(rr)}
    crests_by = "side"
    if normals is not None:               # crests stand out of the material
        tn = np.array([-d0[1], d0[0]]) if line else None
        if line:
            out_ = float(np.mean(np.asarray(normals) @ tn))
        else:
            rad = (P - cc) / np.maximum(np.linalg.norm(P - cc, axis=1), 1e-12)[:, None]
            out_ = float(np.mean(np.sum(np.asarray(normals) * rad, axis=1)))
        if abs(out_) > 0.1:
            crests_by = "material"
            if out_ < 0:
                h = -h
    elif line:
        pass
    order = np.argsort(s)
    s, h, P = s[order], h[order], P[order]
    # an even grid along the trend
    ds = max(np.ptp(s) / 4000, 0.02)
    g = np.arange(s[0], s[-1], ds)
    hg = np.interp(g, s, h)
    rng = float(np.ptp(hg))
    if rng < 1e-6:
        return {"teeth": 0, "note": "no relief along the chain"}
    prom = 0.3 * rng
    ip, _ = find_peaks(hg, prominence=prom)
    it, _ = find_peaks(-hg, prominence=prom)
    if len(ip) < 2:
        return {"teeth": int(len(ip)), "note": "fewer than two crests: no teeth read"}
    sc = g[ip]
    k = np.arange(len(sc))
    A = np.c_[k, np.ones_like(k)]
    (pitch, s0), *_ = np.linalg.lstsq(A, sc, rcond=None)
    spread = float(np.sqrt(np.mean((A @ np.array([pitch, s0]) - sc) ** 2)))

    def at_s(sv):
        return np.c_[np.interp(sv, s, P[:, 0]), np.interp(sv, s, P[:, 1])]
    crestP, troughP = at_s(g[ip]), at_s(g[it])
    depths, risers, facets = [], [], []
    for j, si in enumerate(g[ip]):
        before = g[it][g[it] < si]
        after = g[it][g[it] > si]
        if len(before) and len(after):
            tb, ta = before.max(), after.min()
            hb, ha = np.interp(tb, g, hg), np.interp(ta, g, hg)
            depths.append(float(hg[ip[j]] - (hb + ha) / 2))
            a_, b_ = si - tb, ta - si
            risers.append(min(a_, b_))
            facets.append(max(a_, b_))

    def env(Q):
        if len(Q) < 2:
            return None
        cl, dl = _fit_line(Q)
        e1 = (Q - cl)[:, 1] * dl[0] - (Q - cl)[:, 0] * dl[1]
        out = {"kind": "line", "point": _r(cl), "angleDeg": _r(math.degrees(_ang(dl)), 3),
               "rms": _r(np.sqrt(np.mean(e1 ** 2))), "worst": _r(np.abs(e1).max())}
        if len(Q) >= 3:
            c2, r2 = _fit_circle(Q)
            e2 = np.linalg.norm(Q - c2, axis=1) - r2
            if np.sqrt(np.mean(e2 ** 2)) < 0.7 * np.sqrt(np.mean(e1 ** 2)):
                pc = {"kind": "arc", "c": c2, "r": r2, "pts": Q}
                _evidence(pc, max(float(np.sqrt(np.mean(e2 ** 2))), 1e-3))
                out = {"kind": "arc", "center": _r(c2), "radius": _r(r2),
                       "radiusSigma": _r(pc["sigma"]["radiusMm"]),
                       "rms": _r(np.sqrt(np.mean(e2 ** 2))), "worst": _r(np.abs(e2).max())}
        out["corners"] = np.round(Q, 4).tolist()
        out["world"] = np.round(fr.to_world(Q), 4).tolist()
        return out
    corners = sorted([(si, "crest") for si in g[ip]] + [(si, "trough") for si in g[it]])
    shape = at_s(np.array([c[0] for c in corners]))
    span = (s >= corners[0][0]) & (s <= corners[-1][0])
    dev = _poly_dev(P[span], False, shape, False)
    along = "trend"
    if line:
        a = math.degrees(_ang(d0)) % 180
        along = "u" if min(a, 180 - a) < 2 else ("v" if abs(a - 90) < 2 else "trend")
    out = {"teeth": int(len(ip)), "pitch": _r(pitch), "along": along, "trend": trend,
           "spread": _r(spread), "crestsBy": crests_by,
           "depth": {"mean": _r(np.mean(depths)), "min": _r(np.min(depths)),
                     "max": _r(np.max(depths))} if depths else None,
           "riser": _r(np.mean(risers)) if risers else None,
           "facet": _r(np.mean(facets)) if facets else None,
           "crests": env(crestP), "troughs": env(troughP),
           "first": {"kind": corners[0][1], "at": _r(shape[0]), "s": _r(corners[0][0] - s0)},
           "profile": {"count": len(shape)},
           "shape": {"kind": "polyline", "closed": False,
                     "points": np.round(shape, 4).tolist()},
           "fit": {"rms": _r(np.sqrt(np.mean(dev ** 2))), "worst": _r(dev.max())}}
    if spread > 0.05 * abs(pitch):
        out["note"] = "teeth spread %.3f mm off a regular comb (%.0f %% of the pitch)" % (
            spread, 100 * spread / abs(pitch))
    return out




def _arc_through(P):
    """Best circle through the two end points of P (centre on their bisector): (centre, r,
    max error) or None if P is (nearly) straight."""
    A, B = P[0], P[-1]
    m = (A + B) / 2
    d = B - A
    L = np.linalg.norm(d)
    if L < 1e-9:
        return None
    n = np.array([-d[1], d[0]]) / L
    # |P - (m + t n)| = |A - (m + t n)|  ->  linear in t for each point; least squares
    q = P - m
    h = L / 2
    a_ = 2 * (q @ n)
    b_ = (q * q).sum(1) - h * h
    ok = np.abs(a_) > 1e-12
    if ok.sum() < 3:
        return None
    t = float(np.dot(a_[ok], b_[ok]) / np.dot(a_[ok], a_[ok]))
    C = m + t * n
    r = math.hypot(h, t)
    err = np.abs(np.linalg.norm(P - C, axis=1) - r)
    return C, r, float(err.max())


def _line_err(P):
    A, B = P[0], P[-1]
    d = B - A
    L = np.linalg.norm(d)
    if L < 1e-12:
        return np.linalg.norm(P - A, axis=1)
    return np.abs((P - A) @ np.array([-d[1], d[0]]) / L)


def _line_meet(a0, a1, b0, b1):
    """Intersection of the infinite lines a0-a1 and b0-b1 (None if parallel)."""
    d1, d2 = a1 - a0, b1 - b0
    den = d1[0] * d2[1] - d1[1] * d2[0]
    if abs(den) < 1e-12:
        return None
    t = ((b0 - a0)[0] * d2[1] - (b0 - a0)[1] * d2[0]) / den
    return a0 + t * d1


def _defillet(segs, closed, rmax):
    """Arcs of radius <= rmax between two lines -> sharp corners (+ the fillet list)."""
    segs = [dict(sg) for sg in segs]
    fillets = []
    i = 0
    while i < len(segs):
        sg = segs[i]
        n = len(segs)
        ip, inx = (i - 1) % n, (i + 1) % n
        if sg["kind"] == "arc" and sg["r"] <= rmax and n >= 3 and \
                (closed or 0 < i < n - 1) and segs[ip]["kind"] == "line" and \
                segs[inx]["kind"] == "line":
            A = _line_meet(np.asarray(segs[ip]["p0"]), np.asarray(segs[ip]["p1"]),
                           np.asarray(segs[inx]["p0"]), np.asarray(segs[inx]["p1"]))
            if A is not None and np.linalg.norm(A - np.asarray(sg["mid"])) < 3 * sg["r"]:
                segs[ip]["p1"] = A.tolist()
                segs[inx]["p0"] = A.tolist()
                fillets.append({"at": A.tolist(), "r": float(sg["r"])})
                del segs[i]
                continue
        i += 1
    return segs, fillets


def _absorb_short(Q, segs, tol, max_radius, min_len):
    """Segments shorter than min_len are merged into a neighbour (whichever fits better,
    within 2 x tol): tiny segments make sliver faces that break fillets and booleans."""
    segs = list(segs)
    changed = True
    while changed and len(segs) > 2:
        changed = False
        for t, sg in enumerate(segs):
            if np.linalg.norm(Q[sg[2]] - Q[sg[1]]) >= min_len:
                continue
            best = None
            for u in (t - 1, t + 1):
                if not 0 <= u < len(segs):
                    continue
                a_, b_ = sorted((t, u))
                i, j = segs[a_][1], segs[b_][2]
                R = Q[i:j + 1]
                el = _line_err(R).max()
                cands = [(el, ("line", i, j, None))]
                arc = _arc_through(R)
                if arc and arc[1] < max_radius:
                    cands.append((arc[2], ("arc", i, j, arc)))
                err, seg = min(cands, key=lambda c: c[0])
                if err <= 2 * tol and (best is None or err < best[0]):
                    best = (err, a_, seg)
            if best:
                segs[best[1]:best[1] + 2] = [best[2]]
                changed = True
                break
    return segs


def _merge_runs(Q, segs, tol, max_radius):
    """Merge neighbouring segments wherever one line or arc still fits both."""
    segs = list(segs)
    merged = True
    while merged and len(segs) > 1:
        merged = False
        for t in range(len(segs) - 1):
            i, j = segs[t][1], segs[t + 1][2]
            R = Q[i:j + 1]
            if _line_err(R).max() <= tol:
                segs[t:t + 2] = [("line", i, j, None)]
                merged = True
                break
            arc = _arc_through(R)
            if arc and arc[2] <= tol and arc[1] < max_radius:
                segs[t:t + 2] = [("arc", i, j, arc)]
                merged = True
                break
    return segs


def _tdir(sg, end):
    """Unit travel direction of a segment at its start (end=False) or end."""
    if sg["kind"] == "line":
        d = np.subtract(sg["p1"], sg["p0"])
    else:
        C = np.asarray(sg["center"])
        p = np.asarray(sg["p1"] if end else sg["p0"])
        rad = p - C
        d = np.array([-rad[1], rad[0]])
        M = np.asarray(sg["mid"]) - C
        P0 = np.asarray(sg["p0"]) - C
        ccw = (P0[0] * M[1] - P0[1] * M[0]) > 0
        d = d if ccw else -d
    return d / np.linalg.norm(d)


def _joins(segs, closed, tangent_deg):
    """Per joint: smooth enough (turn < tangent_deg, not line-line) to be tangent."""
    n = len(segs)
    out = []
    for t in range(n if closed else n - 1):
        a_, b_ = _tdir(segs[t], True), _tdir(segs[(t + 1) % n], False)
        ang = math.degrees(math.acos(np.clip(a_ @ b_, -1, 1)))
        out.append(ang < tangent_deg and not (segs[t]["kind"] == segs[(t + 1) % n]["kind"]
                                              == "line"))
    return out


def _mirror_seg(sg):
    """A segment mirrored about u = 0, direction reversed."""
    f = lambda q: [-q[0], q[1]]
    out = {"kind": sg["kind"], "p0": f(sg["p1"]), "p1": f(sg["p0"])}
    if sg["kind"] == "arc":
        out.update(center=f(sg["center"]), r=sg["r"], mid=f(sg["mid"]))
    return out


def _merge_across(s1, s2, tol):
    """s1 ends on the axis where s2 starts (its mirror image): one segment if they are
    really one curve crossing the axis (an arc centred on it, a line square to it)."""
    J = np.asarray(s1["p1"])
    if s1["kind"] == s2["kind"] == "arc" and abs(s1["center"][0]) < tol:
        return {"kind": "arc", "p0": s1["p0"], "p1": s2["p1"], "mid": J.tolist(),
                "center": [0.0, s1["center"][1]], "r": s1["r"]}
    if s1["kind"] == s2["kind"] == "line":
        d = np.subtract(s1["p1"], s1["p0"])
        if abs(d[1]) < 0.02 * np.linalg.norm(d):
            return {"kind": "line", "p0": s1["p0"], "p1": s2["p1"]}
    return None


def fit_outline_symmetric(P, tol=0.2, fillets_max=None, tangent_deg=4.0):
    """A closed outline symmetric about the u = 0 axis (the sketch's Y axis): both halves
    folded together, one half fitted (fit_outline, open, from the top axis crossing round
    to the bottom one), mirrored, and the curves that cross the axis merged. Returns a
    meshkit-style profile; arcs / lines come in mirrored pairs (intent snapping makes them
    symmetric constraints)."""
    P = np.asarray(P, float)
    if np.linalg.norm(P[0] - P[-1]) < 1e-9:
        P = P[:-1]
    H = np.vstack([P[P[:, 0] >= 0], P[P[:, 0] < 0] * [-1, 1]])
    c = np.array([0.0, H[:, 1].mean()])
    ang = np.arctan2(H[:, 1] - c[1], H[:, 0])          # +pi/2 (top) .. -pi/2 (bottom)
    bins = np.linspace(math.pi / 2, -math.pi / 2, 181)
    R = []
    for a0, a1 in zip(bins[:-1], bins[1:]):
        sel = (ang <= a0) & (ang > a1)
        if sel.any():
            R.append(np.median(H[sel], axis=0))
    R = np.array(R)
    top = H[np.abs(H[:, 0]) < max(tol, 0.5)]
    vt = np.median(top[top[:, 1] > c[1], 1]) if (top[:, 1] > c[1]).any() else R[0, 1]
    vb = np.median(top[top[:, 1] < c[1], 1]) if (top[:, 1] < c[1]).any() else R[-1, 1]
    R = np.vstack([[0.0, vt], R[R[:, 0] > 1e-6], [0.0, vb]])
    half = fit_outline(R, closed=False, tol=tol, fillets_max=fillets_max)
    segs = half["segments"]
    segs[0]["p0"] = [0.0, segs[0]["p0"][1]]
    segs[-1]["p1"] = [0.0, segs[-1]["p1"][1]]
    mir = [_mirror_seg(sg) for sg in reversed(segs)]
    full = segs + mir
    m = _merge_across(full[len(segs) - 1], full[len(segs)], tol)    # bottom crossing
    # (the half-fit absorbed short segments; a short one at the axis is merged across)
    if m:
        full[len(segs) - 1:len(segs) + 1] = [m]
    m = _merge_across(full[-1], full[0], tol)                        # top crossing
    if m:
        full = [m] + full[1:-1]
    fl = list(half.get("fillets", []))
    fl += [{"at": [-f["at"][0], f["at"][1]], "r": f["r"]} for f in fl if abs(f["at"][0]) > tol]
    res = residuals(P, full)
    return {"segments": full, "tangent_joins": _joins(full, True, tangent_deg), "closed": True,
            "fillets": fl, "family": {"name": "outline_symmetric",
                                      "params": {"segments": len(full)}},
            "fit_report": {"median_mm": float(np.median(res)),
                           "p90_mm": float(np.percentile(res, 90)), "max_mm": float(res.max())}}


def outline_segments(P, closed=True, tol=0.2, min_len=None, max_radius=None, step=None):
    """The split-and-fit segmentation fit_outline uses: (Q, segs) where Q is the outline
    resampled evenly (a closed one starts at a real joint and ends on its first point) and
    segs are ("line" | "arc", i, j, arc) runs Q[i:j + 1] (arc: (centre, r, max error))."""
    P = np.asarray(P, float)
    if closed and np.linalg.norm(P[0] - P[-1]) < 1e-9:
        P = P[:-1]
    per = loop_length(np.vstack([P, P[:1]]) if closed else P)
    step = step or max(tol / 2, per / 4000)
    Q = resample_step(np.vstack([P, P[:1]]) if closed else P, step)
    if closed:
        Q = Q[:-1]
        # start at the sharpest corner, so the seam is a real joint
        d0 = Q - np.roll(Q, 1, 0)
        d1 = np.roll(Q, -1, 0) - Q
        k = max(2, int(1.0 / step))
        a0, a1 = Q - np.roll(Q, k, 0), np.roll(Q, -k, 0) - Q
        turn = np.abs(np.arctan2(a0[:, 0] * a1[:, 1] - a0[:, 1] * a1[:, 0], (a0 * a1).sum(1)))
        Q = np.roll(Q, -int(np.argmax(turn)), 0)
        Q = np.vstack([Q, Q[:1]])
    min_len = min_len or max(1.0, 4 * tol)    # shorter segments are absorbed (slivers)
    # an arc bigger than the outline itself is a nearly straight line: numerically touchy
    # in a sketch (its centre swings far for tiny changes) and rarely design intent
    max_radius = max_radius or float(np.linalg.norm(Q.max(0) - Q.min(0)))

    def fit(i, j):
        R = Q[i:j + 1]
        if _line_err(R).max() <= tol:
            return [("line", i, j, None)]
        if len(R) >= 4:
            arc = _arc_through(R)
            if arc and arc[2] <= tol and arc[1] < max_radius:
                return [("arc", i, j, arc)]
        if j - i < 4:
            return [("line", i, j, None)]
        e = _line_err(R)
        e[0] = e[-1] = -1
        k = i + int(np.argmax(e))
        k = min(max(k, i + 2), j - 2)
        return fit(i, k) + fit(k, j)
    segs = fit(0, len(Q) - 1)
    if closed and len(segs) > 2:
        # restart the loop at the strongest joint of this first pass, so the seam is a real
        # joint (a loop with no sharp corner would otherwise split a line or arc in two)
        def tdir_at(i, fwd):
            a_, b_ = (Q[i], Q[min(i + 3, len(Q) - 1)]) if fwd else (Q[max(i - 3, 0)], Q[i])
            d = b_ - a_
            return d / max(np.linalg.norm(d), 1e-12)
        joints = [sg[1] for sg in segs[1:]]
        turn = [abs(math.atan2(*(lambda u, v: (u[0] * v[1] - u[1] * v[0], u @ v))(
            tdir_at(j, False), tdir_at(j, True)))) for j in joints]
        k = joints[int(np.argmax(turn))]
        Q = np.vstack([Q[k:-1], Q[:k + 1]])
        segs = fit(0, len(Q) - 1)
    segs = _merge_runs(Q, segs, tol, max_radius)
    if closed and len(segs) > 2:
        # the pair across the seam (last + first) is never compared above: if it would
        # merge, restart the loop at the end of the first segment and fit again
        k = segs[0][2]
        R = np.vstack([Q[segs[-1][1]:-1], Q[:k + 1]])
        arc = _arc_through(R)
        if _line_err(R).max() <= tol or (arc and arc[2] <= tol and arc[1] < max_radius):
            Q = np.vstack([Q[k:-1], Q[:k + 1]])
            segs = _merge_runs(Q, fit(0, len(Q) - 1), tol, max_radius)
    segs = _absorb_short(Q, segs, tol, max_radius, min_len)
    return Q, segs


def fit_outline(P, closed=True, tol=0.2, min_len=None, max_radius=None, tangent_deg=4.0,
                fillets_max=None):
    """Lines and arcs through an ordered outline (n, 2) within tol (max distance), found by
    recursive split-and-fit: a run becomes a line, else an arc through its ends, else it is
    split at its worst point. Then neighbours are merged where the fit still holds, and
    joints that turn less than tangent_deg are marked tangent. Deterministic and fast; the
    mechanical-profile fitter. fillets_max: an arc of at most that radius between two lines
    is a fillet: the lines are run to a sharp corner and the arc is reported in
    profile["fillets"] ({"at": corner (u, v), "r"}) to be added back as a fillet feature,
    the way it is designed. Returns a meshkit-style profile."""
    P = np.asarray(P, float)
    if closed and np.linalg.norm(P[0] - P[-1]) < 1e-9:
        P = P[:-1]
    Q, segs = outline_segments(P, closed, tol, min_len, max_radius)
    out = []
    for kind, i, j, arc in segs:
        A, B = Q[i], Q[j]
        if kind == "line":
            out.append({"kind": "line", "p0": A.tolist(), "p1": B.tolist()})
        else:
            C, r, _ = arc
            M = Q[(i + j) // 2]
            M = C + r * (M - C) / np.linalg.norm(M - C)
            out.append({"kind": "arc", "p0": A.tolist(), "p1": B.tolist(), "center": C.tolist(),
                        "r": r, "mid": M.tolist()})

    fillets = []
    if fillets_max:
        out, fillets = _defillet(out, closed, fillets_max)

    joins = _joins(out, closed, tangent_deg)
    res = residuals(P, out)
    return {"segments": out, "tangent_joins": joins, "closed": closed, "fillets": fillets,
            "family": {"name": "outline", "params": {"segments": len(out)}},
            "fit_report": {"median_mm": float(np.median(res)),
                           "p90_mm": float(np.percentile(res, 90)), "max_mm": float(res.max())}}




def catmull_closed(F, per_span=16):
    """A closed centripetal-free (uniform) Catmull-Rom curve through F: what a closed fit spline through those points
    looks like, near enough to check a fit against."""
    F = np.asarray(F, float)
    n = len(F)
    t = np.linspace(0, 1, per_span, endpoint=False)[:, None]
    out = []
    for i in range(n):
        p0, p1, p2, p3 = F[i - 1], F[i], F[(i + 1) % n], F[(i + 2) % n]
        out.append(0.5 * ((2 * p1) + (-p0 + p2) * t + (2 * p0 - 5 * p1 + 4 * p2 - p3) * t * t +
                          (-p0 + 3 * p1 - 3 * p2 + p3) * t ** 3))
    return np.vstack(out)


def fit_closed_spline(P, n_points=None, tol=0.2, max_points=48):
    """Fit points of a closed spline through a section loop (n, 2): the loop smoothed (a circular Gaussian over a few
    times the tolerance along it), n points evenly along it, starting at the top and counter-clockwise (so loft
    sections line up). n_points=None grows n until the p90 distance from the loop to the spline is within tol.
    Returns a profile {"segments": [{"kind": "spline", "points", "closed": True}], "family", "fit_report"}."""
    P = np.asarray(P, float)
    if np.linalg.norm(P[0] - P[-1]) < 1e-9:
        P = P[:-1]
    if _area(P) < 0:
        P = P[::-1]
    c = P.mean(0)
    k = int(np.argmax(P[:, 1] - c[1] - 1e-3 * np.abs(P[:, 0] - c[0])))
    P = np.roll(P, -k, 0)
    L = _length(P, True)
    m = 2000
    Q = _resample(P, True, L / m)
    m = len(Q)
    # a circular Gaussian of width ~ the tolerance's worth of arc: noise goes, corners stay within tol
    h = L / m
    sig = max(1.0, 2.0 * tol / h)
    w = int(min(3 * sig, m // 4))
    if w >= 1:
        ker = np.exp(-0.5 * (np.arange(-w, w + 1) / sig) ** 2)
        ker /= ker.sum()
        pad = np.vstack([Q[-w:], Q, Q[:w]])
        Q = np.c_[np.convolve(pad[:, 0], ker, "valid"), np.convolve(pad[:, 1], ker, "valid")]
    dl = np.linalg.norm(np.diff(np.vstack([Q, Q[:1]]), axis=0), axis=1)
    arc = np.r_[0, np.cumsum(dl)][:-1] / dl.sum()

    def at(n):
        idx = np.searchsorted(arc, np.linspace(0, 1, n, endpoint=False))
        return Q[np.clip(idx, 0, len(Q) - 1)]

    def p90(F):
        d = polyline_distance(P, catmull_closed(F), True)
        return float(np.percentile(d, 90)), d
    ns = [int(n_points)] if n_points else list(range(8, max_points + 1, 4))
    best = None
    for n in ns:
        F = at(n)
        e, d = p90(F)
        best = (F, e, d)
        if e <= tol:
            break
    F, e, d = best
    return {"segments": [{"kind": "spline", "points": F.tolist(), "closed": True, "dense": catmull_closed(F).tolist()}],
            "tangent_joins": [True], "family": {"name": "spline", "params": {"n": len(F)}},
            "fit_report": {"median_mm": float(np.median(d)), "p90_mm": e, "max_mm": float(d.max()), "n_points": len(P)}}


# ---- sheets: where a section's [u, v] are in the world

def _axis_words(d):
    d = np.asarray(d, float)
    k = int(np.argmax(np.abs(d)))
    s = "+" if d[k] > 0 else "-"
    name = "XYZ"[k]
    if abs(d[k]) > 1 - 1e-9:
        return s + name
    return "%s%s (%.1f deg off)" % (s, name, math.degrees(math.acos(min(1.0, abs(d[k])))))


class Frame:
    """A sheet: origin + u * U + v * V, normal N = U x V (a sketch's coordinates on its plane)."""

    def __init__(self, o, u, v, kind="plane", ref=None, desc=""):
        self.o = np.asarray(o, float)
        self.u = _unit(u)
        v = np.asarray(v, float)
        v = v - (v @ self.u) * self.u
        self.v = _unit(v)
        self.n = np.cross(self.u, self.v)
        self.kind, self.ref, self.desc = kind, ref, desc

    def shifted(self, d):
        return Frame(self.o + d * self.n, self.u, self.v, self.kind, None, self.desc)

    def to_uv(self, P):
        D = np.atleast_2d(np.asarray(P, float)) - self.o
        return np.c_[D @ self.u, D @ self.v]

    def to_world(self, UV):
        UV = np.atleast_2d(np.asarray(UV, float))
        return self.o + UV[:, :1] * self.u + UV[:, 1:2] * self.v

    def height(self, P):
        return (np.atleast_2d(np.asarray(P, float)) - self.o) @ self.n

    def plane(self):
        """As a sketch / feature plane: {"frame": {"origin", "x", "normal"}}."""
        return {"frame": {"origin": [float(x) for x in self.o], "x": [float(x) for x in self.u],
                          "normal": [float(x) for x in self.n]}}

    def info(self):
        return {"origin": _r(self.o), "normal": _r(self.n), "basisU": _r(self.u), "basisV": _r(self.v),
                "words": "u runs along %s, v along %s; the normal (extrude direction, positive offsets) is %s; "
                         "[0, 0] lies at world %s" % (_axis_words(self.u), _axis_words(self.v), _axis_words(self.n),
                                                      _r(self.o, 3))}

    def same_plane(self, other, tol=1e-4):
        return abs(abs(self.n @ other.n) - 1) < 1e-7 and abs((other.o - self.o) @ self.n) < tol




def read_corner_round(pa, pb, P, Xa, Xb, reach=None):
    """The round of a corner where pieces pa and pb (dicts as fit_pieces makes: line {"p", "d", "a", "b"}, arc {"c",
    "r", "a", "b"}) meet at P, fitted to points Xa, Xb (each piece's slice points). Returns {"radius", "sigma",
    "center", "ta", "tb", "points", "residual", "warning"?} or raises ValueError."""
    def far(pc):
        a, b = np.asarray(pc["a"], float), np.asarray(pc["b"], float)
        return b if np.linalg.norm(a - P) < np.linalg.norm(b - P) else a
    far_a, far_b = far(pa), far(pb)
    La = float(np.linalg.norm(far_a - P))
    Lb = float(np.linalg.norm(far_b - P))
    W = min(0.6 * La, 0.6 * Lb) if reach is None else float(reach)
    mid_a = P + (far_a - P) * min(W / 2, 0.3 * La) / max(La, 1e-12)
    mid_b = P + (far_b - P) * min(W / 2, 0.3 * Lb) / max(Lb, 1e-12)
    side_a = 1.0 if _dist(pa, mid_b[None])[0] > 0 else -1.0
    side_b = 1.0 if _dist(pb, mid_a[None])[0] > 0 else -1.0
    X = [x[np.linalg.norm(x - P, axis=1) <= W] for x in (Xa, Xb) if x is not None and len(x)]
    X = np.concatenate(X) if X else np.zeros((0, 2))
    if len(X) < 3:
        raise ValueError("no slice points about the corner: give radius")

    def tdist(r):
        g = _fillet_geom(pa, pb, side_a, side_b, r, P)
        return np.inf if g is None else max(np.linalg.norm(g[1] - P), np.linalg.norm(g[2] - P))
    hi = 1e-3
    while hi < 1e4 and tdist(hi) < 0.9 * W:
        hi *= 1.5
    rmax = hi / 1.5 if hi > 1e-3 else 1e-3
    args = (pa, pb, side_a, side_b, P, far_a, far_b, X)
    rs = np.geomspace(max(1e-3, rmax / 2000), rmax, 60)
    cost = [_round_cost(*args, r)[0] for r in rs]
    k = int(np.argmin(cost))
    r = minimize_scalar(lambda q: _round_cost(*args, q)[0], rs[max(k - 1, 0)], rs[min(k + 1, len(rs) - 1)])
    S0, geo = _round_cost(*args, r)
    if geo is None:
        raise ValueError("no round fits that corner")
    C, Ta, Tb, w = geo
    npts = int(w.sum())
    h = max(r * 0.02, 1e-4)
    S1, S2 = _round_cost(*args, r + h)[0], _round_cost(*args, max(r - h, 1e-4))[0]
    curv = (S1 - 2 * S0 + S2) / (h * h)
    s2 = S0 / max(len(X) - 1, 1)
    u_, v_ = Ta - C, Tb - C
    arc_len = r * abs(math.atan2(u_[0] * v_[1] - u_[1] * v_[0], u_ @ v_))
    n_eff = min(max(npts, 1), max(3.0, arc_len / _CORR))
    sig = math.sqrt(2 * s2 / curv * max(npts, 1) / n_eff) if curv > 0 else float("inf")
    dd = np.abs(np.linalg.norm(X[w] - C, axis=1) - r) if npts else np.zeros(1)
    out = {"radius": float(r), "sigma": sig, "center": C, "ta": Ta, "tb": Tb, "points": npts, "on": X[w],
           "residual": {"rms": _r(np.sqrt(np.mean(dd ** 2))), "max": _r(dd.max()), "points": npts}}
    if npts < 3 or r >= 0.97 * rmax or k == 0:
        out["warning"] = "radius not read (%s)" % ("%d points on the round" % npts if npts < 3 else
                                                  "at the search's limit R%.3f: give radius or a larger reach" % rmax)
    return out



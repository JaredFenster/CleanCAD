'CleanCAD regression coverage.'
import base64
import json
import math
import os
import tempfile
import time

import numpy as np

from . import _native
from .design import OpError

OUT_DIR = os.path.join(tempfile.gettempdir(), "cleancad-review")
KIND_COLOR = {"missing": "#d62828", "too much": "#1d4ed8", "excess": "#1d4ed8", "off": "#f59e0b"}
VIEWS = {"iso": (1, -1.2, 0.9), "top": (0, 0, 1), "bottom": (0, 0, -1), "front": (0, -1, 0), "back": (0, 1, 0), "right": (1, 0, 0),
         "left": (-1, 0, 0)}
_RENDER_VIEW = {"iso": "iso", "top": "top", "bottom": "bottom", "front": "front", "back": "back", "right": "right", "left": "left"}

# Per-design session state (design uuid ->): reviews, the last volume compare, the deviation map, notes, marks, thickness.
_SESSION = {}


def _state(d):
    return _SESSION.setdefault(d._definition()["uuid"], {})


# ============================================================================ small helpers

def _r(x, n=3):
    if x is None:
        return None
    if isinstance(x, (list, tuple, np.ndarray)):
        return [_r(v, n) for v in x]
    x = float(x)
    return None if not math.isfinite(x) else round(x, n)


def _unit(v):
    v = np.asarray(v, float)
    n = np.linalg.norm(v)
    return v / n if n > 1e-300 else v


def _unit_rows(X):
    return X / np.maximum(np.linalg.norm(X, axis=1), 1e-300)[:, None]


def _box(b):
    if b is None:
        return None
    if isinstance(b, dict):
        return np.asarray(b["min"], float), np.asarray(b["max"], float)
    return np.asarray(b[0], float), np.asarray(b[1], float)


def _in_box(P, box):
    lo, hi = box
    return np.all((P >= lo) & (P <= hi), axis=1)


def _plane_basis(n):
    n = _unit(n)
    a = np.eye(3)[np.argmin(np.abs(n))]
    u = _unit(a - (a @ n) * n)
    return u, np.cross(n, u)


def _version(d):
    """What changes when the model does: the timeline's statuses and the bodies' volumes."""
    info = d.info()
    return hash(json.dumps([[f["name"], f["status"]] for f in info["timeline"]] + [[b["id"], round(b.get("volume") or 0, 6)]
                                                                                   for b in info["bodies"]]))


# ============================================================================ natives

def _closest(V, F, P):
    """Nearest points of P on the triangles (V, F): (Q, tri, signed d), d > 0 on the side the surface faces."""
    P = np.ascontiguousarray(np.asarray(P, np.float64).reshape(-1, 3))
    if not len(P):
        return np.zeros((0, 3)), np.zeros(0, np.int64), np.zeros(0)
    if not hasattr(_native, "closest_points"):
        raise RuntimeError("this build of CleanCAD has no closest_points (rebuild _cleancad)")
    q, t, dist = _native.closest_points(np.ascontiguousarray(V, np.float64).tobytes(), np.ascontiguousarray(F, np.int32).tobytes(),
                                        P.tobytes())
    return (np.frombuffer(q, np.float64).reshape(-1, 3), np.frombuffer(t, np.int32).astype(np.int64),
            np.frombuffer(dist, np.float64))


def _nearest_points(S, P):
    """Nearest of points S to each of P: (distance, index), through the triangle query on degenerate triangles."""
    S = np.asarray(S, float)
    idx = np.arange(len(S))
    Q, t, dd = _closest(S, np.c_[idx, idx, idx], P)
    return np.abs(dd), t


def _areas(V, F):
    return 0.5 * np.linalg.norm(np.cross(V[F[:, 1]] - V[F[:, 0]], V[F[:, 2]] - V[F[:, 0]]), axis=1)


def _face_normals(V, F):
    return _unit_rows(np.cross(V[F[:, 1]] - V[F[:, 0]], V[F[:, 2]] - V[F[:, 0]]))


def _vertex_normals(V, F):
    n = np.cross(V[F[:, 1]] - V[F[:, 0]], V[F[:, 2]] - V[F[:, 0]])
    N = np.zeros_like(V)
    for i in range(3):
        np.add.at(N, F[:, i], n)
    return _unit_rows(N)


def _volume(V, F):
    A, B, C = V[F[:, 0]], V[F[:, 1]], V[F[:, 2]]
    return float(np.einsum("ij,ij->i", A, np.cross(B, C)).sum() / 6.0)


# ============================================================================ connected pieces, without scipy

def _union(n, a, b):
    """Labels 0..n-1 joined along pairs (a[i], b[i]): each item's smallest member."""
    lab = np.arange(n)
    a = np.asarray(a, np.int64)
    b = np.asarray(b, np.int64)
    if not len(a):
        return lab
    for _ in range(200):
        la, lb = lab[a], lab[b]
        m = np.minimum(la, lb)
        if not ((la != m) | (lb != m)).any():
            break
        np.minimum.at(lab, la, m)
        np.minimum.at(lab, lb, m)
        while True:
            nl = lab[lab]
            if np.array_equal(nl, lab):
                break
            lab = nl
    return lab


def _cell_pairs(keys, offsets):
    """Pairs of rows of `keys` (unique int cells, (n, 3)) that are neighbours by one of `offsets`."""
    lo = keys.min(0) - 1
    k = keys - lo
    dims = k.max(0) + 2
    code = (k[:, 0] * dims[1] + k[:, 1]) * dims[2] + k[:, 2]
    order = np.argsort(code)
    sc = code[order]
    A, B = [], []
    for o in offsets:
        o = np.asarray(o)
        c2 = ((k[:, 0] + o[0]) * dims[1] + (k[:, 1] + o[1])) * dims[2] + (k[:, 2] + o[2])
        j = np.searchsorted(sc, c2)
        j = np.minimum(j, len(sc) - 1)
        hit = sc[j] == c2
        A.append(np.flatnonzero(hit))
        B.append(order[j[hit]])
    return np.concatenate(A), np.concatenate(B)


_HALF26 = [(dx, dy, dz) for dx in (-1, 0, 1) for dy in (-1, 0, 1) for dz in (-1, 0, 1) if (dx, dy, dz) > (0, 0, 0)]
_HALF6 = [(1, 0, 0), (0, 1, 0), (0, 0, 1)]


def _label_keys(keys, offsets=_HALF26):
    """Connected groups of integer cells: a label per row, 0..k-1."""
    if not len(keys):
        return np.zeros(0, np.int64)
    a, b = _cell_pairs(keys, offsets)
    lab = _union(len(keys), a, b)
    _, lab = np.unique(lab, return_inverse=True)
    return lab.ravel()


def clusters(P, grain):
    """Connected groups (index arrays into P) of points: cells `grain` across, touching cells joined."""
    P = np.asarray(P, float)
    if not len(P):
        return []
    cell = np.floor(P / float(grain)).astype(np.int64)
    keys, inv = np.unique(cell, axis=0, return_inverse=True)
    lab = _label_keys(keys)[inv.ravel()]
    order = np.argsort(lab, kind="stable")
    cuts = np.flatnonzero(np.diff(lab[order])) + 1
    return np.split(order, cuts)


# ============================================================================ the scan and the bodies as triangles

def _body_id(d, body):
    return d.body(body if isinstance(body, str) else body["id"])["id"]


def _body_name(d, body):
    return d.body(body if isinstance(body, str) else body["id"])["name"]


def _meshes(d):
    return [b for b in d.bodies if b.get("kind") == "mesh"]


def _scan_id(d, mesh):
    if mesh is None:
        ms = _meshes(d)
        if len(ms) != 1:
            raise ValueError("say which mesh (have %s)" % (", ".join(b["name"] for b in ms) or "none"))
        return ms[0]["id"]
    return _body_id(d, mesh)


class _Scan:
    """A mesh body as numpy: V, F, normals (outward even if it's inside out), vertex areas, edge spacing, rims."""

    def __init__(self, d, mesh):
        from .scan import arrays
        self.id = _scan_id(d, mesh)
        self.name = _body_name(d, self.id)
        V, F = arrays(d, self.id)
        self.V, self.F = np.asarray(V, float), np.asarray(F, np.int64)
        V, F = self.V, self.F
        A, B, C = V[F[:, 0]], V[F[:, 1]], V[F[:, 2]]
        cr = np.cross(B - A, C - A)
        self.tri_area = 0.5 * np.linalg.norm(cr, axis=1)
        N = np.zeros_like(V)
        for j in range(3):
            np.add.at(N, F[:, j], cr)
        N = _unit_rows(N)
        va = np.zeros(len(V))
        for j in range(3):
            np.add.at(va, F[:, j], self.tri_area / 3)
        self.vertex_area = va
        E = np.sort(np.concatenate([F[:, [0, 1]], F[:, [1, 2]], F[:, [2, 0]]]), axis=1)
        L = np.linalg.norm(V[E[:, 0]] - V[E[:, 1]], axis=1)
        self.spacing = float(np.median(L)) if len(L) else 1.0
        _, cnt = np.unique(E[:, 0].astype(np.int64) * len(V) + E[:, 1], return_counts=True)
        self.boundary_edges = int((cnt == 1).sum())
        self.nonmanifold_edges = int((cnt > 2).sum())
        self.area = float(self.tri_area.sum())
        self.volume = _volume(V, F)
        self.inside_out = self.volume < 0
        self.normals = -N if self.inside_out else N
        self.tri_normals = _unit_rows(cr) * (-1 if self.inside_out else 1)

    def distance(self, P):
        """Signed distance of points to the scan (+ outside it), with the nearest points and triangles."""
        Q, t, dd = _closest(self.V, self.F, P)
        return (-dd if self.inside_out else dd), Q, t

    def sample(self, n, seed=1):
        rng = np.random.default_rng(seed)
        t = rng.choice(len(self.F), int(n), p=self.tri_area / self.tri_area.sum())
        u, v = rng.random(len(t)), rng.random(len(t))
        m = u + v > 1
        u[m], v[m] = 1 - u[m], 1 - v[m]
        A, B, C = (self.V[self.F[t, i]] for i in range(3))
        return A + u[:, None] * (B - A) + v[:, None] * (C - A)


def _feature_names(d):
    """Feature id -> name, and the timeline's order of names."""
    tl = d.info()["timeline"]
    return {f["id"]: f["name"] for f in tl}, [f["name"] for f in tl]


def _made_by_face(names, ids):
    """The feature a face's names say made it: the first name's feature."""
    for n in names or []:
        fid = n.split(":", 1)[0]
        if fid in ids:
            return ids[fid]
    return None


def made_by_map(d, body=None):
    """{body name: {"faces": [feature per face], "edges": [feature per edge]}}: the feature that made each face (its persistent name's),
    and for an edge the later of its faces' features. body: one body (its dict alone)."""
    ids, order = _feature_names(d)
    rank = {n: i for i, n in enumerate(order)}
    names = [body] if body is not None else [b["name"] for b in d.bodies if b.get("kind") != "mesh"]
    out = {}
    for n in names:
        t = d.topology(_body_id(d, n))
        faces = [_made_by_face(f.get("names"), ids) for f in t["faces"]]
        edges = []
        for e in t["edges"]:
            fs = [faces[i] for i in e.get("faces", []) if i is not None and i < len(faces) and faces[i]]
            edges.append(max(fs, key=lambda x: rank.get(x, -1)) if fs else None)
        out[_body_name(d, n)] = {"faces": faces, "edges": edges}
    return out[_body_name(d, names[0])] if body is not None else out


class _Bodies:
    """Several bodies as one triangle set, each triangle's (body, face) known: signed distance queries, face info, samples."""

    def __init__(self, d, bodies, deflection=0.02, angle=0.15):
        self.d = d
        self.ids = list(bodies)
        if not self.ids:
            raise ValueError("no bodies to compare")
        ids, _ = _feature_names(d)
        Vs, Fs, fids, bids, off = [], [], [], [], 0
        self.topo, self.names, self.made = [], [], []
        for bi, b in enumerate(self.ids):
            raw = d._doc.mesh_face_arrays(b, float(deflection), float(angle))
            V = np.frombuffer(raw[0], np.float64).reshape(-1, 3)
            F = np.frombuffer(raw[1], np.int32).reshape(-1, 3).astype(np.int64)
            fid = np.frombuffer(raw[2], np.int32).astype(np.int64)
            Vs.append(V)
            Fs.append(F + off)
            fids.append(fid)
            bids.append(np.full(len(F), bi))
            off += len(V)
            t = d.topology(b)
            self.topo.append(t)
            self.names.append(_body_name(d, b))
            self.made.append([_made_by_face(f.get("names"), ids) for f in t["faces"]])
        self.V, self.F = np.concatenate(Vs), np.concatenate(Fs)
        self.fid, self.bid = np.concatenate(fids), np.concatenate(bids)
        A, B, C = (self.V[self.F[:, i]] for i in range(3))
        cr = np.cross(B - A, C - A)
        self.tri_area = 0.5 * np.linalg.norm(cr, axis=1)
        self.normal = _unit_rows(cr)

    def query(self, P):
        Q, t, dd = _closest(self.V, self.F, P)
        return dd, Q, t

    def face(self, tri):
        b = int(self.bid[tri])
        i = int(self.fid[tri])
        f = self.topo[b]["faces"][i]
        return {"body": self.names[b], "face": i, "kind": f.get("type"), "made_by": self.made[b][i]}

    def face_key(self, tri):
        return self.bid[tri] * 100000 + self.fid[tri]

    def bid_of(self, name):
        return self.names.index(name)

    def area(self):
        return float(self.tri_area.sum())

    def samples(self, spacing=None, seed=0):
        area = self.tri_area.sum()
        n = int(np.clip(area / (spacing or 0.3) ** 2, 5000, 400000))
        rng = np.random.default_rng(seed)
        t = rng.choice(len(self.F), n, p=self.tri_area / area)
        u, v = rng.random(n), rng.random(n)
        m = u + v > 1
        u[m], v[m] = 1 - u[m], 1 - v[m]
        A, B, C = (self.V[self.F[t, i]] for i in range(3))
        return A + u[:, None] * (B - A) + v[:, None] * (C - A), t, self.normal[t]


def _model_ids(d, mesh_id, bodies):
    if bodies is None:
        return [b["id"] for b in d.bodies if b["id"] != mesh_id and b.get("kind") != "mesh"]
    if isinstance(bodies, str):
        bodies = [bodies]
    return [_body_id(d, b) for b in bodies]


def _body_set(d, mesh_id, bodies, tol=None):
    defl = 0.02 if tol is None else float(np.clip(tol / 10, 0.005, 0.02))
    return _Bodies(d, _model_ids(d, mesh_id, bodies), deflection=defl)


# ============================================================================ the reading

_DIRS = _unit_rows(np.array([[1, 0, 0], [-1, 0, 0], [0, 1, 0], [0, -1, 0], [0, 0, 1], [0, 0, -1]] +
                            [[x, y, z] for x in (1, -1) for y in (1, -1) for z in (1, -1)], float))


def _read(m, bs, facing_deg=90.0, unfacing="keep", skin=None):
    """Signed distance of every scan vertex to the bodies, each against a body surface facing its way. (d, tri, Q, counts)."""
    d, Q, t = bs.query(m.V)
    d, Q, t = d.copy(), Q.copy(), t.copy()
    ns = m.normals
    nb = bs.normal[t]
    counts = {"refaced": 0, "dropped": 0, "inner_skin": 0}
    if skin == "outer":
        inner = (d < 0) & (np.einsum("ij,ij->i", ns, nb) < 0)
        d[inner] = np.nan
        counts["inner_skin"] = int(inner.sum())
    if facing_deg is None:
        return d, t, Q, counts
    cosf = math.cos(math.radians(facing_deg))
    bad = np.flatnonzero((np.einsum("ij,ij->i", ns, nb) < cosf - 1e-9) & np.isfinite(d))
    if len(bad):
        # Against only the triangles that face each point's way, the points grouped by the direction nearest their normal.
        group = np.argmax(ns[bad] @ _DIRS.T, axis=1)
        fixed = np.zeros(len(bad), bool)
        margin = math.cos(min(math.pi, math.radians(facing_deg) + math.radians(45)))
        for g in np.unique(group):
            sel = np.flatnonzero(group == g)
            ok_t = np.flatnonzero(bs.normal @ _DIRS[g] >= margin)
            if not len(ok_t):
                continue
            Qn, tn, dn = _closest(bs.V, bs.F[ok_t], m.V[bad[sel]])
            tn = ok_t[tn]
            good = np.einsum("ij,ij->i", bs.normal[tn], ns[bad[sel]]) >= cosf
            idx = bad[sel[good]]
            d[idx], t[idx], Q[idx] = dn[good], tn[good], Qn[good]
            fixed[sel[good]] = True
        counts["refaced"] = int(fixed.sum())
        if unfacing == "drop" and (~fixed).any():
            d[bad[~fixed]] = np.nan
            counts["dropped"] = int((~fixed).sum())
    return d, t, Q, counts


def _patch(m, bs, d, t, idx, T, spacing):
    va = m.vertex_area[idx]
    ad = np.abs(d[idx])
    area = float(va.sum())
    P = m.V[idx]
    w = va / max(area, 1e-12)
    j = int(np.argmax(ad))
    fk = bs.face_key(t[idx])
    vals, cnt = np.unique(fk, return_counts=True)
    tri = int(t[idx][np.flatnonzero(fk == vals[cnt.argmax()])[0]])
    face = bs.face(tri)
    depth = float(np.median(ad))
    mean = float((d[idx] * w).sum())
    feature = area >= 4.0 and area >= 25 * spacing ** 2 and depth >= 2 * T
    return {"center": _r((P * w[:, None]).sum(0)), "box": {"min": _r(P.min(0)), "max": _r(P.max(0))}, "area": _r(area, 2),
            "count": int(len(idx)), "mean": _r(mean), "extreme": _r(d[idx][j]), "extreme_at": _r(P[j]), "depth": _r(depth),
            "volume": _r(float((va * np.maximum(ad - T, 0)).sum()), 3), "kind": "feature" if feature else "texture",
            "side": "outside" if mean > 0 else "inside", "body": face["body"], "face": face["face"], "made_by": face["made_by"]}


def _stats_block(x, T):
    a = np.abs(x)
    if len(a) == 0:
        return {"n": 0}
    return {"n": int(len(a)), "within": _r(100.0 * (a <= T).mean(), 2), "mean": _r(float(x.mean()), 4),
            "rms": _r(float(np.sqrt((x ** 2).mean())), 4), "p50": _r(float(np.median(a)), 4),
            "p95": _r(float(np.percentile(a, 95)), 4), "max": _r(float(a.max()), 3)}


def _far_clusters(m, d, idx, grain, n=2):
    out = []
    for c in sorted(clusters(m.V[idx], grain), key=len, reverse=True)[:n]:
        ii = idx[c]
        P = m.V[ii]
        out.append({"count": int(len(ii)), "area": _r(float(m.vertex_area[ii].sum()), 2), "center": _r(P.mean(0)),
                    "box": {"min": _r(P.min(0)), "max": _r(P.max(0))}, "extreme": _r(float(d[ii][np.argmax(np.abs(d[ii]))]))})
    return out


def default_tolerance(d):
    """The plan's tolerance if there's a plan (cc.scan.plan_*), else 0.3 mm."""
    plan = _plan(d)
    if plan and (plan.get("target") or {}).get("tolerance"):
        return float(plan["target"]["tolerance"])
    return 0.3


def _plan(d):
    """The plan another part of cc.scan keeps, if any (plan_get / plan_show), else None."""
    from . import scan
    for name in ("plan_get", "plan_show", "plan"):
        fn = getattr(scan, name, None)
        if callable(fn):
            try:
                p = fn(d)
                if isinstance(p, dict) and p.get("regions") is not None:
                    return p
            except Exception:
                pass
    return None


def _plan_verdict(d, score):
    from . import scan
    fn = getattr(scan, "plan_verdict", None)
    if not callable(fn):
        return {"plan": None, "why": "no plan (cc.scan has no plan_verdict)"}
    try:
        return fn(d, score=score)
    except Exception as e:
        return {"plan": None, "why": str(e)}


def compare_core(d, mesh=None, bodies=None, tolerance=None, reach=None, far=25.0, within=None, facing_deg=90.0, unfacing="keep",
                 skin=None, grain=None, patches=8, spots=8, faces=12, features=8, vertex_mask=None, patch_vertices=False, _m=None,
                 _bs=None, _read_cache=None):
    """The engine behind body_compare (the dict has numpy arrays under '_')."""
    m = _m or _Scan(d, mesh)
    T = float(tolerance or default_tolerance(d))
    reach = float(reach or 10 * T)
    bs = _bs or _body_set(d, m.id, bodies, T)
    spacing = m.spacing
    grain = grain or 3 * spacing
    dd, t, Q, cnt = _read_cache or _read(m, bs, facing_deg, unfacing, skin)
    mask = np.isfinite(dd)
    if within is not None:
        mask &= _in_box(m.V, _box(within))
    if vertex_mask is not None:
        mask &= vertex_mask
    ad = np.abs(np.nan_to_num(dd, nan=np.inf))
    read = mask & (ad <= reach)
    farm = mask & (ad > reach) & (ad <= reach + far) if far else np.zeros_like(mask)
    total = int(mask.sum())
    st = _stats_block(dd[read], T)
    n_rf = int(read.sum() + farm.sum())
    out = {"mesh": m.name, "bodies": bs.names, "tolerance": T, "reach": reach, "read": int(read.sum()),
           "share": _r(100.0 * read.sum() / max(total, 1), 2), **{k: v for k, v in st.items() if k != "n"},
           "withinT": _r(100.0 * float((read & (ad <= T)).sum()) / max(n_rf, 1), 2), "spacing": _r(spacing, 4), "side": cnt}
    over = np.flatnonzero(read & (ad > T))
    pl = []
    for sgn in (1, -1):
        idx = over[np.sign(dd[over]) == sgn]
        for c in clusters(m.V[idx], grain):
            if len(c) >= 3:
                pl.append(idx[c])
    pdicts = [_patch(m, bs, dd, t, ii, T, spacing) for ii in pl]
    order = np.argsort([-p["volume"] for p in pdicts])
    pdicts = [pdicts[i] for i in order]
    plv = [pl[i] for i in order]
    if patch_vertices:
        for p, ii in zip(pdicts, plv):
            p["vertices"] = ii[np.linspace(0, len(ii) - 1, min(8, len(ii))).astype(int)].tolist()
    out["patches_found"] = len(pdicts)
    out["over"] = int(len(over))
    out["feature_patches"] = sum(p["kind"] == "feature" for p in pdicts)
    tex = [p for p in pdicts if p["kind"] == "texture"]
    out["texture"] = {"patches": len(tex), "area": _r(sum(p["area"] for p in tex), 2), "volume": _r(sum(p["volume"] for p in tex), 3)}
    out["patches"] = pdicts[:patches]
    fi = np.flatnonzero(farm)
    out["far"] = {"inside": int((dd[fi] < 0).sum()), "outside": int((dd[fi] > 0).sum())}
    if len(fi):
        out["far"]["inside_places"] = _far_clusters(m, dd, fi[dd[fi] < 0], max(grain, 1.0))
        out["far"]["outside_places"] = _far_clusters(m, dd, fi[dd[fi] > 0], max(grain, 1.0))
    ri = np.flatnonzero(read)
    if spots and len(ri):
        o = ri[np.argsort(-ad[ri])][:5000]
        chosen = []
        for i in o:
            if all(np.linalg.norm(m.V[i] - m.V[j]) > 10 * grain for j in chosen):
                chosen.append(i)
                if len(chosen) >= spots:
                    break
        out["worst"] = [{"at": _r(m.V[i]), "d": _r(dd[i]), **bs.face(int(t[i]))} for i in chosen]
    if len(ri):
        fk = bs.face_key(t[ri])
        rows = []
        for k in np.unique(fk):
            sel = ri[fk == k]
            f = bs.face(int(t[sel[0]]))
            x = dd[sel]
            va = m.vertex_area[sel]
            rows.append({**f, "n": int(len(sel)), "within": _r(100.0 * (np.abs(x) <= T).mean(), 1), "mean": _r(float(x.mean())),
                         "rms": _r(float(np.sqrt((x ** 2).mean()))), "over_volume": float((va * np.maximum(np.abs(x) - T, 0)).sum())})
        rows.sort(key=lambda r: -r["over_volume"])
        for r in rows:
            r["over_volume"] = _r(r["over_volume"], 3)
        out["faces"] = rows[:faces]
        byf = {}
        for r in rows:
            g = byf.setdefault(r["made_by"] or "?", {"feature": r["made_by"], "n": 0, "in": 0.0, "sq": 0.0, "over_volume": 0.0, "faces": 0})
            g["n"] += r["n"]
            g["in"] += r["within"] * r["n"] / 100
            g["sq"] += r["rms"] ** 2 * r["n"]
            g["over_volume"] += r["over_volume"]
            g["faces"] += 1
        bf = [{"feature": g["feature"], "n": g["n"], "faces": g["faces"], "within": _r(100 * g["in"] / g["n"], 1),
               "rms": _r(math.sqrt(g["sq"] / g["n"])), "over_volume": _r(g["over_volume"], 3)} for g in byf.values()]
        bf.sort(key=lambda r: -r["over_volume"])
        out["by_feature"] = bf[:features]
    vc = _state(d).get("volume")
    if vc:
        out["volume"] = {k: vc[k] for k in ("excess", "missing", "unsure", "cell")}
        if vc.get("version") != _version(d):
            out["volume"]["stale"] = "volume compared before the last change"
    else:
        out["volume"] = "volume not compared yet: run volume_compare"
    out["_"] = {"d": dd, "t": t, "Q": Q, "read": read, "far": farm, "m": m, "bs": bs, "patch_idx": plv}
    return out


def _strip(out):
    out = dict(out)
    out.pop("_", None)
    return out


# ============================================================================ describe

def _poly_of_edges(bs, b):
    """Each topology edge of body b (index into bs) as a polyline from the per-face mesh: the mesh edges between its two faces."""
    tm = np.flatnonzero(bs.bid == b)
    F = bs.F[tm]
    fid = bs.fid[tm]
    H = np.c_[F[:, [0, 1]], F[:, [1, 2]], F[:, [2, 0]]].reshape(-1, 2)
    hf = np.repeat(fid, 3)
    key = np.sort(H, axis=1)
    code = key[:, 0] * (len(bs.V) + 1) + key[:, 1]
    order = np.argsort(code, kind="stable")
    sc = code[order]
    first = np.r_[True, sc[1:] != sc[:-1]]
    starts = np.flatnonzero(first)
    ends = np.r_[starts[1:], len(sc)]
    two = (ends - starts) == 2
    s = starts[two]
    fa, fb = hf[order[s]], hf[order[s + 1]]
    cross = fa != fb
    segs = key[order[s[cross]]]
    pa, pb = np.minimum(fa[cross], fb[cross]), np.maximum(fa[cross], fb[cross])
    # Open (boundary) mesh edges too, for free edges.
    out = {}
    for e_i, e in enumerate(bs.topo[b]["edges"]):
        fs = e.get("faces", [])
        if len(fs) != 2 or fs[0] == fs[1]:
            continue
        a, c = min(fs), max(fs)
        sel = segs[(pa == a) & (pb == c)]
        if not len(sel):
            continue
        out.setdefault((a, c), []).append(e_i)
        out[(a, c, "segs")] = sel
    polys = {}
    for k, es in list(out.items()):
        if len(k) != 2:
            continue
        sel = out[(k[0], k[1], "segs")]
        chains = _chains(sel)
        for e_i in es:
            e = bs.topo[b]["edges"][e_i]
            c = np.asarray(e.get("c", [0, 0, 0]), float)
            best = None
            for ch in chains:
                P = bs.V[ch]
                dist = float(np.min(np.linalg.norm(P - c, axis=1)))
                if len(es) > 1 and e.get("ends"):
                    dist += sum(float(np.min(np.linalg.norm(P - np.asarray(x, float), axis=1))) for x in e["ends"])
                if best is None or dist < best[0]:
                    best = (dist, P)
            if best is not None:
                polys[e_i] = best[1]
    return polys


def _chains(segs):
    """Mesh edges (k, 2) joined end to end into polylines (vertex index arrays)."""
    nb = {}
    for a, b in segs.tolist():
        nb.setdefault(a, []).append(b)
        nb.setdefault(b, []).append(a)
    seen = set()
    out = []
    starts = [v for v, n in nb.items() if len(n) != 2] + list(nb)
    for s in starts:
        if s in seen:
            continue
        chain = [s]
        seen.add(s)
        cur = s
        while True:
            nxt = [n for n in nb[cur] if n not in seen]
            if not nxt:
                if len(chain) > 2 and s in nb[cur]:
                    chain.append(s)
                break
            cur = nxt[0]
            seen.add(cur)
            chain.append(cur)
        if len(chain) >= 2:
            out.append(np.array(chain))
    return out


def _poly_at(P, s):
    """Point and tangent at fraction s along a polyline."""
    seg = np.linalg.norm(np.diff(P, axis=0), axis=1)
    L = np.r_[0, np.cumsum(seg)]
    x = s * L[-1]
    i = int(np.clip(np.searchsorted(L, x) - 1, 0, len(seg) - 1))
    f = (x - L[i]) / max(seg[i], 1e-300)
    return P[i] + f * (P[i + 1] - P[i]), _unit(P[i + 1] - P[i])


def _face_rows(bs, b):
    t = bs.topo[b]
    tm_all = bs.bid == b
    rows = []
    for i, f in enumerate(t["faces"]):
        kind = f.get("type")
        r = {"index": i, "kind": kind, "area": _r(f.get("size"), 3), "centroid": _r(f.get("c")), "made_by": bs.made[b][i]}
        sel = np.flatnonzero(tm_all & (bs.fid == i))
        if kind == "plane" and f.get("dir"):
            r["normal"] = _r(f["dir"], 4)
            if len(sel):
                # The face's outward normal from its triangles (dir may be the plane's, either way).
                n = (bs.normal[sel] * bs.tri_area[sel, None]).sum(0)
                if np.dot(n, f["dir"]) < 0:
                    r["normal"] = _r(-np.asarray(f["dir"]), 4)
        if f.get("r") is not None:
            r["radius"] = _r(f["r"], 4)
            r["diameter"] = _r(2 * f["r"], 4)
        if kind in ("cylinder", "cone", "torus") and f.get("dir") and len(sel):
            a = _unit(f["dir"])
            if a[np.argmax(np.abs(a))] < 0:
                a = -a
            r["axis"] = _r(a, 4)
            P = bs.V[np.unique(bs.F[sel])]
            u, v = _plane_basis(a)
            q = np.c_[P @ u, P @ v]
            A = np.column_stack([2 * q, np.ones(len(q))])
            sol, *_ = np.linalg.lstsq(A, (q * q).sum(1), rcond=None)
            h = P @ a
            c3 = sol[0] * u + sol[1] * v + a * float(h.mean())
            r["axis_at"] = _r(c3)
            r["length"] = _r(float(np.ptp(h)))
            n = (bs.normal[sel] * bs.tri_area[sel, None]).sum(0)
            cen = bs.V[bs.F[sel]].mean(1)
            radial = cen - c3 - np.outer((cen - c3) @ a, a)
            s = float(np.einsum("ij,ij->i", bs.normal[sel], _unit_rows(radial)).mean())
            r["side"] = "boss" if s > 0 else "bore"
            del n
        rows.append(r)
    return rows


def _edge_rows(bs, b, face_rows):
    t = bs.topo[b]
    polys = _poly_of_edges(bs, b)
    made = bs.made[b]
    ids, order = _feature_names(bs.d)
    rank = {n: i for i, n in enumerate(order)}
    tm_all = np.flatnonzero(bs.bid == b)
    rows = []
    for i, e in enumerate(t["edges"]):
        kind = e.get("type")
        kind = kind if kind in ("line", "circle") else "other"
        fs = sorted(set(x for x in e.get("faces", []) if x is not None))
        mb = [made[x] for x in fs if made[x]]
        r = {"index": i, "kind": kind, "length": _r(e.get("size"), 4), "mid": _r(e.get("c")), "ends": [_r(x) for x in e.get("ends", [])],
             "faces": fs, "made_by": max(mb, key=lambda x: rank.get(x, -1)) if mb else None}
        if e.get("seam"):
            r["seam"] = True
        if kind == "line" and e.get("dir"):
            r["dir"] = _r(e["dir"], 4)
        elif kind == "circle":
            if e.get("r") is not None:
                r["radius"] = _r(e["r"], 4)
            if e.get("dir"):
                r["dir"] = _r(e["dir"], 4)
            r["center"] = _r(e.get("c"))
        P = polys.get(i)
        if P is not None and len(fs) == 2:
            mid, tg = _poly_at(P, 0.5)
            if kind != "circle":
                r["mid"] = _r(mid)
            ang = _dihedral(bs, tm_all, fs, mid, tg)
            if ang is not None:
                r["angle_deg"] = _r(ang[0], 2)
                r["convex"] = None if ang[0] < 1.0 else bool(ang[1])
        r["_poly"] = P
        rows.append(r)
    return rows


def _face_side(bs, tm_all, f, p, tg):
    """At point p of an edge: face f's normal there and the direction into the face, square to the edge."""
    sel = tm_all[bs.fid[tm_all] == f]
    if not len(sel):
        return None
    cen = bs.V[bs.F[sel]].mean(1)
    k = sel[np.argsort(np.linalg.norm(cen - p, axis=1))[:3]]
    n = _unit((bs.normal[k] * bs.tri_area[k, None]).sum(0))
    u = _unit(np.cross(tg, n))
    c = bs.V[bs.F[k[0]]].mean(0)
    if np.dot(c - p, u) < 0:
        u = -u
    return n, u


def _dihedral(bs, tm_all, fs, p, tg):
    """(turn in degrees, convex) across an edge at p."""
    a = _face_side(bs, tm_all, fs[0], p, tg)
    b = _face_side(bs, tm_all, fs[1], p, tg)
    if a is None or b is None:
        return None
    na, ua = a
    nb, ub = b
    ang = math.degrees(math.acos(float(np.clip(na @ nb, -1, 1))))
    # Convex: face b runs away below face a's tangent plane.
    return ang, bool(np.dot(ub, na) < 0)


def _match(row, q, rows_faces, is_edge):
    if not q:
        return True
    pos = np.array(row["mid"] if is_edge else row["centroid"], float)
    if "box" in q and not _in_box(pos[None], _box(q["box"]))[0]:
        return False
    if "near" in q and np.linalg.norm(pos - np.asarray(q["near"]["at"], float)) > q["near"]["radius"]:
        return False
    if "through" in q and is_edge:
        P = row.get("_poly")
        at = np.asarray(q["through"]["at"], float)
        if P is None or np.min(np.linalg.norm(P - at, axis=1)) > q["through"].get("within", 0.01) + 1e-9:
            return False
    if "kind" in q:
        ks = q["kind"] if isinstance(q["kind"], (list, tuple)) else [q["kind"]]
        if row["kind"] not in ks:
            return False
    if "madeBy" in q or "made_by" in q:
        mbq = q.get("madeBy", q.get("made_by"))
        mbq = mbq if isinstance(mbq, (list, tuple)) else [mbq]
        if row.get("made_by") not in mbq:
            return False
    if is_edge:
        if "minLength" in q and (row["length"] or 0) < q["minLength"]:
            return False
        if "maxLength" in q and (row["length"] or 0) > q["maxLength"]:
            return False
        if q.get("sharp") and not (row.get("angle_deg") or 0) >= 1.0:
            return False
        if q.get("concave") and row.get("convex") is not False:
            return False
        if q.get("convex") and row.get("convex") is not True:
            return False
        if "faces" in q:
            fs = set(q["faces"])
            if len(fs) >= 2 and not fs.issubset(set(row["faces"])):
                return False
            if len(fs) == 1 and not fs & set(row["faces"]):
                return False
        if "sides" in q:
            want = q["sides"].get("madeBy", q["sides"].get("made_by", []))
            got = {rows_faces[i]["made_by"] for i in row["faces"]}
            if not set(want).issubset(got) or len(row["faces"]) < 2:
                return False
    else:
        if "minArea" in q and (row["area"] or 0) < q["minArea"]:
            return False
        if "maxArea" in q and (row["area"] or 0) > q["maxArea"]:
            return False
        if "faces" in q and row["index"] not in set(q["faces"]):
            return False
    if "radius" in q or "diameter" in q:
        r = q.get("radius", (q.get("diameter") or 0) / 2)
        tol = q.get("sizeWithin", max(0.05, 0.02 * r))
        if row.get("radius") is None or abs(row["radius"] - r) > tol:
            return False
    if "between" in q:
        wd = q.get("withinDeg", 10.0)
        want = [_unit(n) for n in q["between"]]
        if is_edge:
            ns = [np.asarray(rows_faces[fi]["normal"]) if rows_faces[fi].get("normal") else None for fi in row["faces"]]
        else:
            ns = [np.asarray(row["normal"]) if row.get("normal") else None]
        for w in want:
            if not any(n is not None and math.degrees(math.acos(np.clip(n @ w, -1, 1))) <= wd for n in ns):
                return False
    if "coaxial" in q:
        c = q["coaxial"]
        a = _unit(c["dir"])
        at = np.asarray(c["at"], float)
        tol = c.get("within", 0.05)
        ax = row.get("axis") or (row.get("dir") if row.get("kind") == "circle" else None)
        o = row.get("axis_at") or row.get("center")
        if ax is None or o is None or abs(abs(np.asarray(ax) @ a) - 1) > 1.5e-4:
            return False
        off = np.asarray(o) - at
        if np.linalg.norm(off - (off @ a) * a) > tol:
            return False
    if "where" in q and not _match(row, q["where"], rows_faces, is_edge):
        return False
    ex = q.get("exclude")
    if ex is not None:
        if isinstance(ex, (list, tuple)):
            if row["index"] in set(ex):
                return False
        elif _match(row, ex, rows_faces, is_edge):
            return False
    return True


def _public(row):
    return {k: v for k, v in row.items() if not k.startswith("_")}


def _at_feature(d, before):
    """The design as it stood just before feature `before`: a fork rolled back there (d itself is never touched)."""
    if before is None:
        return d
    from . import fork
    f = fork(d)
    names = [x[0] for x in d.timeline()]
    if before not in names:
        raise KeyError("no feature %r" % (before,))
    i = names.index(before)
    f.rollback(names[i - 1] if i else None)
    if not i:
        raise ValueError("%r is the first feature: there's nothing before it" % before)
    return f


def body_describe(d, body=None, edges=True, before=None, where=None, exclude=None, limit=None, sort=None):
    """A body's faces and edges by topology index: faces (kind, area, centroid, normal / axis, radius, length and boss | bore for round
    faces, made_by), edges (kind, length, mid, ends, faces either side, dir / radius, angle_deg and convex). where / exclude: queries
    with box, near, through, kind, between (+withinDeg), madeBy, min/maxLength, min/maxArea, radius / diameter (+sizeWithin), faces,
    coaxial, sharp, convex, concave, sides, where. sort 'largest' | 'smallest', limit per list. before=feature: the body as it stood
    before it. Without body, every body. {body: {"faces", "edges", "matched"}} (that body's dict alone when one)."""
    dd = _at_feature(d, before)
    names = [_body_name(dd, body)] if body else [b["name"] for b in dd.bodies if b.get("kind") != "mesh"]
    bs = _Bodies(dd, [_body_id(dd, n) for n in names])
    out = {}
    for bi, n in enumerate(names):
        fr = _face_rows(bs, bi)
        er = _edge_rows(bs, bi, fr) if edges else []
        q = dict(where or {})
        if exclude is not None:
            q["exclude"] = exclude
        fs = [r for r in fr if _match(r, q, fr, False)]
        es = [r for r in er if not r.get("seam") and _match(r, q, fr, True)]
        if sort:
            sgn = -1 if sort == "largest" else 1
            fs.sort(key=lambda r: sgn * (r["area"] or 0))
            es.sort(key=lambda r: sgn * (r["length"] or 0))
        res = {"faces": [_public(r) for r in fs[:limit]], "matched": {"faces": [len(fs), len(fr)]}}
        if edges:
            res["edges"] = [_public(r) for r in es[:limit]]
            res["matched"]["edges"] = [len(es), len([r for r in er if not r.get("seam")])]
        out[n] = res
    return out[names[0]] if len(names) == 1 else out


# ============================================================================ compare

def body_compare(d, mesh=None, bodies=None, tolerance=None, reach=None, far=25.0, within=None, patches=8, spots=8, faces=12, features=8,
                 grain=None, facing_deg=90.0, unfacing="keep", skin=None, feature=None, picture=False, at=None, detail="full",
                 patch_vertices=False, path=None):
    """How far the scan lies from the bodies: signed distance per scan vertex (+ the scan outside the model) against a body surface
    facing its way (facing_deg; unfacing 'keep' | 'drop'; skin='outer' leaves the inner skin out). read, share, within, mean, rms,
    p50, p95, withinT (% of read + far within T), patches over T (center, box, area, count, mean, extreme, depth, volume, kind
    feature | texture, side, face + made_by), worst spots, faces, by_feature, far {inside, outside} (scan past the reach: holes not
    cut, bosses not modelled) and volume (the last volume_compare). reach: 10 T. feature=name: only the scan read against that
    feature's faces, with a section picture across it (picture=True; at= picks the place; an SVG). detail='score': the figures, 5
    patches, far counts, 3 worst features."""
    T = float(tolerance or default_tolerance(d))
    m = _Scan(d, mesh)
    bs = _body_set(d, m.id, bodies, T)
    rd = _read(m, bs, facing_deg, unfacing, skin)
    vmask = None
    fsel = None
    if feature is not None:
        fsel = [(bs.names[b], i) for b in range(len(bs.names)) for i, mb in enumerate(bs.made[b]) if mb == feature]
        if not fsel:
            raise ValueError("feature %r made no face of %s" % (feature, ", ".join(bs.names)))
        keys = [bs.bid_of(b) * 100000 + i for b, i in fsel]
        vmask = np.isin(bs.face_key(rd[1]), keys)
    out = compare_core(d, mesh, bodies, T, reach, far, within, facing_deg, unfacing, skin, grain, patches, spots, faces, features, vmask,
                       patch_vertices, _m=m, _bs=bs, _read_cache=rd)
    raw = out["_"]
    if feature is not None:
        out["feature"] = feature
        out["feature_faces"] = [{"body": b, "face": i} for b, i in fsel]
        if picture:
            out["picture"] = _feature_section_picture(d, raw, fsel, feature, T, at, path)
    if detail == "score":
        res = {k: out[k] for k in ("mesh", "bodies", "tolerance", "reach", "read", "share", "within", "withinT", "mean", "rms", "p50", "p95",
                                   "volume", "patches_found", "feature_patches", "texture", "feature", "feature_faces") if k in out}
        res["patches"] = out["patches"][:5]
        res["far"] = {k: (v[:2] if isinstance(v, list) else v) for k, v in out["far"].items()}
        res["by_feature"] = out.get("by_feature", [])[:3]
        if "picture" in out:
            res["picture"] = out["picture"]
        out = res
    _state(d)["compare"] = {"T": T, "withinT": out.get("withinT"), "rms": out.get("rms"), "p95": out.get("p95"),
                            "feature_patches": out.get("feature_patches"), "time": time.time()}
    return _strip(out)


def _tri_section(V, F, o, n):
    """Segments (k, 2, 3) where the plane (o, n) cuts the triangles."""
    s = (V - o) @ n
    S = s[F]
    sg = S > 0
    cut = sg.any(1) & ~sg.all(1)
    F, S = F[cut], S[cut]
    if not len(F):
        return np.zeros((0, 2, 3))
    pts, hits = [], []
    for a, b in ((0, 1), (1, 2), (2, 0)):
        x = (S[:, a] > 0) != (S[:, b] > 0)
        tt = S[:, a] / np.where(x, S[:, a] - S[:, b], 1)
        pts.append(V[F[:, a]] + tt[:, None] * (V[F[:, b]] - V[F[:, a]]))
        hits.append(x)
    hits = np.stack(hits, 1)
    pts = np.stack(pts, 1)
    two = hits.sum(1) >= 2
    order = np.argsort(~hits[two], axis=1, kind="stable")[:, :2]
    P = pts[two]
    return np.stack([P[np.arange(len(P)), order[:, 0]], P[np.arange(len(P)), order[:, 1]]], 1)


def _svg_lines(groups, lim, title, path):
    """A square SVG of 2D segments: groups [(segments (k, 2, 2), colour, width, label)], within +-lim."""
    S = 600
    sc = S / (2 * lim)

    def xy(p):
        return (p[0] + lim) * sc, S - (p[1] + lim) * sc
    out = ['<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d" viewBox="0 0 %d %d">' % (S, S + 40, S, S + 40),
           '<rect width="100%%" height="100%%" fill="#ffffff"/>']
    step = 10 ** math.floor(math.log10(max(lim, 1e-9)))
    g = -math.floor(lim / step) * step
    while g <= lim:
        x, _ = xy((g, 0))
        _, y = xy((0, g))
        out.append('<line x1="%.1f" y1="0" x2="%.1f" y2="%d" stroke="#e5e7eb"/>' % (x, x, S))
        out.append('<line x1="0" y1="%.1f" x2="%d" y2="%.1f" stroke="#e5e7eb"/>' % (y, S, y))
        g += step
    for k, (segs, color, width, label) in enumerate(groups):
        d = []
        for s in segs:
            if np.all(np.abs(s) > lim):
                continue
            (x0, y0), (x1, y1) = xy(s[0]), xy(s[1])
            d.append("M%.2f %.2fL%.2f %.2f" % (x0, y0, x1, y1))
        out.append('<path d="%s" stroke="%s" stroke-width="%g" fill="none" stroke-linecap="round"/>' % (" ".join(d), color, width))
        out.append('<text x="%d" y="%d" font-family="sans-serif" font-size="12" fill="%s">%s</text>' % (8 + 120 * k, S + 16, color, label))
    out.append('<text x="8" y="%d" font-family="sans-serif" font-size="11" fill="#333">%s (grid %g mm)</text>' % (S + 34, title, step))
    out.append("</svg>")
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "w") as fh:
        fh.write("\n".join(out))
    return path


def _feature_section_picture(d, raw, fsel, feature, T, at, path):
    bs, m = raw["bs"], raw["m"]
    best = None
    for b, i in fsel:
        tm = (bs.bid == bs.bid_of(b)) & (bs.fid == i)
        Cf = bs.V[bs.F[tm]].mean(1)
        key = -float(np.min(np.linalg.norm(Cf - np.asarray(at, float), axis=1))) if at is not None else float(bs.tri_area[tm].sum())
        if best is None or key > best[0]:
            best = (key, tm)
    tri_mask = best[1]
    C = bs.V[bs.F[tri_mask]].mean(1)
    w = bs.tri_area[tri_mask]
    if at is not None:
        o = C[np.argmin(np.linalg.norm(C - np.asarray(at, float), axis=1))]
    else:
        o = (C * w[:, None]).sum(0) / w.sum()
        o = C[np.argmin(np.linalg.norm(C - o, axis=1))]
    X = C - (C * w[:, None]).sum(0) / w.sum()
    n = np.linalg.svd(X * np.sqrt(w)[:, None], full_matrices=False)[2][0] if len(C) >= 3 else np.array([1.0, 0, 0])
    u, v = _plane_basis(n)

    def uv(segs):
        Q = segs - o
        return np.stack([Q @ u, Q @ v], -1)
    bseg = uv(_tri_section(bs.V, bs.F, o, n))
    sseg = uv(_tri_section(m.V, m.F, o, n))
    fseg = uv(_tri_section(bs.V, bs.F[tri_mask], o, n))
    ext = float(np.abs(fseg).max()) if len(fseg) else 5.0
    lim = max(3.0, 2.5 * ext) + 5 * T
    path = path or os.path.join(OUT_DIR, "%s-%s-section-%d.svg" % (d.name, feature, int(time.time() * 1000)))
    if not path.lower().endswith(".svg"):
        path = os.path.splitext(path)[0] + ".svg"
    _svg_lines([(bseg, "#222222", 1.6, "model"), (sseg, "#d6336c", 1.0, "scan"), (fseg, "#1d4ed8", 3.0, feature)], lim,
               "%s: section at %s, normal %s (T=%.2g)" % (feature, _r(o, 1), _r(n, 2), T), path)
    return {"path": path, "origin": _r(o), "normal": _r(n, 4)}


# ============================================================================ volume compare

def _crossings(V, F, axis, lo, c, n, jitter):
    i, j = [k for k in range(3) if k != axis]
    A, B, C = V[F[:, 0]], V[F[:, 1]], V[F[:, 2]]
    u0 = lo[i] + 0.5 * c + jitter[0]
    v0 = lo[j] + 0.5 * c + jitter[1]
    us = np.stack([A[:, i], B[:, i], C[:, i]], 1)
    vs = np.stack([A[:, j], B[:, j], C[:, j]], 1)
    iu0 = np.maximum(np.ceil((us.min(1) - u0) / c), 0).astype(np.int64)
    iu1 = np.minimum(np.floor((us.max(1) - u0) / c), n[i] - 1).astype(np.int64)
    iv0 = np.maximum(np.ceil((vs.min(1) - v0) / c), 0).astype(np.int64)
    iv1 = np.minimum(np.floor((vs.max(1) - v0) / c), n[j] - 1).astype(np.int64)
    nu = np.maximum(iu1 - iu0 + 1, 0)
    nv = np.maximum(iv1 - iv0 + 1, 0)
    cnt = nu * nv
    keep = cnt > 0
    tri = np.repeat(np.flatnonzero(keep), cnt[keep])
    if len(tri) == 0:
        return np.zeros(0, np.int64), np.zeros(0)
    start = np.repeat(np.cumsum(cnt[keep]) - cnt[keep], cnt[keep])
    k = np.arange(len(tri)) - start
    nvt = nv[tri]
    cu = iu0[tri] + k // nvt
    cv = iv0[tri] + k % nvt
    pu = u0 + cu * c
    pv = v0 + cv * c
    ax_, ay_ = us[tri, 0], vs[tri, 0]
    bx, by = us[tri, 1] - ax_, vs[tri, 1] - ay_
    cx, cy = us[tri, 2] - ax_, vs[tri, 2] - ay_
    px, py = pu - ax_, pv - ay_
    den = bx * cy - by * cx
    ok = np.abs(den) > 1e-14
    den = np.where(ok, den, 1)
    l1 = (px * cy - py * cx) / den
    l2 = (bx * py - by * px) / den
    inside = ok & (l1 >= 0) & (l2 >= 0) & (l1 + l2 <= 1)
    W = np.stack([A[:, axis], B[:, axis], C[:, axis]], 1)[tri]
    w = W[:, 0] + l1 * (W[:, 1] - W[:, 0]) + l2 * (W[:, 2] - W[:, 0])
    col = cu * n[j] + cv
    return col[inside], w[inside]


def _parity(V, F, lo, c, n):
    """Inside votes per cell along x, y, z: (inside (3, *n), valid (3, *n))."""
    rng = np.random.default_rng(7)
    inside = np.zeros((3,) + tuple(n), bool)
    valid = np.zeros((3,) + tuple(n), bool)
    for axis in range(3):
        i, j = [k for k in range(3) if k != axis]
        jit = (rng.random(2) - 0.5) * 1e-4 * c
        col, w = _crossings(V, F, axis, lo, c, n, jit)
        ncol = n[i] * n[j]
        kk = np.clip(np.ceil((w - lo[axis]) / c - 0.5).astype(np.int64), 0, n[axis])
        acc = np.zeros((ncol, n[axis] + 1), np.int32)
        np.add.at(acc, (col, kk), 1)
        tot = acc.sum(1)
        par = (np.cumsum(acc, axis=1)[:, :n[axis]] % 2).astype(bool)
        ok = np.broadcast_to((tot % 2 == 0)[:, None], (ncol, n[axis]))
        order = np.argsort([i, j, axis])
        inside[axis] = np.transpose(par.reshape(n[i], n[j], n[axis]), order)
        valid[axis] = np.transpose(ok.reshape(n[i], n[j], n[axis]), order)
    return inside, valid


def _thickness_cells(idx):
    """How thick a lump of cells is: twice its deepest erosion (6-neighbours), in cells."""
    lo = idx.min(0)
    sub = np.zeros(tuple(idx.max(0) - lo + 3), bool)
    sub[tuple((idx - lo + 1).T)] = True
    depth = 0
    while sub.any():
        depth += 1
        e = sub & np.roll(sub, 1, 0) & np.roll(sub, -1, 0) & np.roll(sub, 1, 1) & np.roll(sub, -1, 1) & np.roll(sub, 1, 2) & np.roll(sub, -1, 2)
        sub = e
        if depth > 500:
            break
    return 2 * depth - 1


def volume_compare(d, mesh=None, bodies=None, tolerance=None, cell=None, regions=8, within=None, kinds=None, max_cells=6e6, _m=None, _bs=None):
    """The bodies and the scan as solids on a grid of cells: excess = material the bodies have and the scan has not, missing = the other
    way round, unsure = where the scan doesn't say (its columns cross it an odd number of times: an open scan). Cells within T of the
    scan surface are noise. Each region (largest first): kind, volume, maxDepth, thickness, shape lump | layer, centroid, deepest, box,
    evidence (axes that agree), confidence, nearest body face + made_by. Totals in mm3 and % of the bodies' volume, smallestSeen
    (2 cells), scan_closed. cell: max(T / 2, longest side / 250), coarser until the grid has at most max_cells."""
    m = _m or _Scan(d, mesh)
    T = float(tolerance or default_tolerance(d))
    bs = _bs or _body_set(d, m.id, bodies, T)
    lo = np.minimum(bs.V.min(0), m.V.min(0)) - 2 * T
    hi = np.maximum(bs.V.max(0), m.V.max(0)) + 2 * T
    if within is not None:
        wlo, whi = _box(within)
        lo, hi = np.maximum(lo, wlo), np.minimum(hi, whi)
    span = hi - lo
    c = float(cell or max(T / 2, float(np.ptp(bs.V, axis=0).max()) / 250))
    while np.prod(np.ceil(span / c)) > max_cells:
        c *= 1.25
    n = np.maximum(np.ceil(span / c).astype(int), 1)
    t0 = time.perf_counter()
    bin_, bval = _parity(bs.V, bs.F, lo, c, n)
    sin_, sval = _parity(m.V, m.F, lo, c, n)

    def vote(ins, val):
        nv = val.sum(0)
        ni = (ins & val).sum(0)
        return (ni * 2 > nv) & (nv > 0), (ni * 2 < nv) & (nv > 0), nv, ni
    by, _, _, _ = vote(bin_, bval)
    sy, sn, _, sni = vote(sin_, sval)
    sure = sy | sn
    excess = by & sn
    missing = sy & ~by
    unsure = ~sure & (by | (sni > 0))
    ii = np.argwhere(excess | missing | unsure)
    P = lo + (ii + 0.5) * c
    ds = np.abs(m.distance(P)[0]) if len(P) else np.zeros(0)
    noise = ds < T
    for arr in (excess, missing, unsure):
        sel = arr[tuple(ii.T)] & noise
        arr[tuple(ii[sel].T)] = False
    dist_scan = {tuple(k): v for k, v in zip(ii.tolist(), ds.tolist())} if len(ii) < 2_000_000 else {}
    cv = c ** 3
    bvol = sum(b["volume"] for b in d.bodies if b["id"] in bs.ids)
    out = {"mesh": m.name, "bodies": bs.names, "tolerance": T, "cell": _r(c, 4), "grid": n.tolist(), "smallestSeen": _r(2 * c, 4),
           "scan_closed": m.boundary_edges == 0, "scan_boundary_edges": m.boundary_edges, "excess": _r(excess.sum() * cv, 2),
           "missing": _r(missing.sum() * cv, 2), "unsure": _r(unsure.sum() * cv, 2), "bodies_volume": _r(bvol, 1)}
    out["excess_pct"] = _r(100 * excess.sum() * cv / max(bvol, 1e-9), 3)
    out["missing_pct"] = _r(100 * missing.sum() * cv / max(bvol, 1e-9), 3)
    if m.boundary_edges:
        out["note"] = "the scan is open (%d boundary edges): columns through its holes say nothing and count as unsure" % m.boundary_edges
    regs = []
    want = set(kinds or ("excess", "missing", "unsure"))
    for kind, arr in (("excess", excess), ("missing", missing), ("unsure", unsure)):
        if kind not in want or not arr.any():
            continue
        cells = np.argwhere(arr)
        lab = _label_keys(cells, _HALF6)
        sizes = np.bincount(lab)
        for r in np.argsort(-sizes)[:max(regions * 3, 24)]:
            idx = cells[lab == r]
            Pc = lo + (idx + 0.5) * c
            vol = float(len(idx) * cv)
            if kind == "missing":
                depth = np.abs(bs.query(Pc)[0])
            else:
                depth = np.array([dist_scan.get(tuple(k), 0.0) for k in idx.tolist()]) if dist_scan else np.abs(m.distance(Pc)[0])
            depth = np.nan_to_num(depth)
            j = int(np.argmax(depth))
            thick = float(_thickness_cells(idx) * c)
            ext = np.sort(np.ptp(Pc, axis=0) + c)[::-1]
            shape = "layer" if thick <= max(2.5 * c, 0.25 * ext[1]) else "lump"
            vv = sval.sum(0)[tuple(idx.T)]
            _, _, tri = bs.query(Pc[j:j + 1])
            fc = bs.face(int(tri[0]))
            regs.append({"kind": kind, "volume": _r(vol, 2), "maxDepth": _r(float(depth[j])), "thickness": _r(thick), "shape": shape,
                         "cells": int(len(idx)), "centroid": _r(Pc.mean(0)), "deepest": _r(Pc[j]),
                         "box": {"min": _r(Pc.min(0) - c / 2), "max": _r(Pc.max(0) + c / 2)},
                         "evidence": "%.1f of 3 axes read the scan" % float(vv.mean()), "confidence": _r(float(vv.mean()) / 3, 2),
                         "body": fc["body"], "face": fc["face"], "made_by": fc["made_by"]})
    regs.sort(key=lambda r: (r["kind"] == "unsure", -r["volume"]))
    out["regions_found"] = len(regs)
    out["regions"] = regs[:regions]
    out["ms"] = int((time.perf_counter() - t0) * 1000)
    _state(d)["volume"] = {"excess": out["excess"], "missing": out["missing"], "unsure": out["unsure"], "cell": out["cell"],
                           "tolerance": T, "version": _version(d)}
    return out


# ============================================================================ review

def _boxes_touch(a, b, pad=0.0):
    return bool(np.all(np.asarray(a["min"]) - pad <= np.asarray(b["max"])) and np.all(np.asarray(b["min"]) - pad <= np.asarray(a["max"])))


def _plan_region(plan, at, box=None):
    if not plan:
        return None
    plo, phi = (np.asarray(box["min"], float), np.asarray(box["max"], float)) if box is not None else (np.asarray(at, float),) * 2
    best, bd_ = None, None
    for r in plan.get("regions", []):
        a = r.get("at")
        if a is None:
            continue
        lo, hi = (np.asarray(a["min"], float), np.asarray(a["max"], float)) if isinstance(a, dict) else (np.asarray(a, float),) * 2
        dist = float(np.linalg.norm(np.maximum(0, np.maximum(lo - phi, plo - hi))))
        if bd_ is None or dist < bd_:
            best, bd_ = r.get("name"), dist
    return best if bd_ is not None and bd_ <= plan.get("_size", 50) * 0.15 else None


def _jet(x, T):
    """Blue inside, green on the surface, red outside, grey with no reading: (n, 3) uint8."""
    x = np.asarray(x, float)
    t = np.nan_to_num(np.clip((x / T + 1) / 2, 0, 1), nan=0.5)
    r = np.clip(1.5 - np.abs(4 * t - 3), 0, 1)
    g = np.clip(1.5 - np.abs(4 * t - 2), 0, 1)
    b = np.clip(1.5 - np.abs(4 * t - 1), 0, 1)
    c = (np.c_[r, g, b] * 255).astype(np.uint8)
    c[~np.isfinite(x)] = 150
    return c


def render_map(d, mesh, values, path, view="iso", range_mm=None, size=(900, 700), places=(), colors=None):
    """A picture of the scan coloured by a value per vertex (a deviation map: jet over +-range_mm; grey: no reading), drawn headless by
    cc.view.render's CPU renderer, with places [{"n", "at", "kind"}] called out by number and the design's annotations. colors: (n, 3)
    uint8 instead of the map. Returns the path."""
    from . import view as _view
    m = mesh if isinstance(mesh, _Scan) else _Scan(d, mesh)
    col = colors if colors is not None else _jet(values, range_mm or default_tolerance(d))
    yaw, pitch = _view._VIEWS[view] if isinstance(view, str) else view
    spec = {"width": int(size[0]), "height": int(size[1]), "yaw": yaw, "pitch": pitch, "zoom": 1.0, "edges": False, "bodies": [m.id],
            "point_colors": {m.id: bytes(np.ascontiguousarray(col, np.uint8)).hex()}, "background": [1, 1, 1]}
    marks = [{"point": list(a["point"]), "text": a["text"], "color": _view._rgb(a["color"])} for a in _view.annotations(d)
             if not str(a.get("text", "")).startswith("review ")]
    for p in places:
        marks.append({"point": [float(v) for v in p["at"]], "text": str(p["n"]), "color": _view._rgb(KIND_COLOR.get(p.get("kind"), "#d8342c"))})
    spec["marks"] = marks
    png = d._doc.render_png(json.dumps(spec))
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "wb") as fh:
        fh.write(png)
    return path


def _review_picture(d, m, dv, T, places, path, views=None):
    N = m.normals
    if views is None:
        sc = {}
        for k, v in VIEWS.items():
            v = _unit(v)
            s = 0.0
            for p in places:
                j = int(np.argmin(np.linalg.norm(m.V - np.asarray(p["at"]), axis=1)))
                s += math.log1p(p["mm3"] or 0) * max(0.0, float(N[j] @ v))
            sc[k] = s
        rest = sorted((k for k in VIEWS if k != "iso"), key=lambda k: -sc[k])
        views = ["iso"] + [k for k in rest if sc[k] > 0][:3]
        if len(views) < 2:
            views.append(rest[0])
    base = path or os.path.join(OUT_DIR, "%s-review-%d.png" % (d.name, int(time.time() * 1000)))
    stem, ext = os.path.splitext(base)
    paths = []
    for v in views:
        shown = []
        for pl in places:
            j = int(np.argmin(np.linalg.norm(m.V - np.asarray(pl["at"], float), axis=1)))
            if N[j] @ _unit(VIEWS[v]) >= -0.3:
                shown.append(pl)
        paths.append(render_map(d, m, dv, "%s-%s%s" % (stem, v, ext or ".png"), view=v, range_mm=T, places=shown))
    return {"path": paths[0], "paths": paths, "views": views,
            "legend": "scan deviation, jet +-%g mm (blue: scan inside the model, red: outside); pins: red missing, blue excess, amber off" % T}


def _within_both_ways(d, m, bs, T, samples=50000):
    """The share of area samples within T, from the scan to the bodies and back: the lower."""
    out = []
    for from_mesh in (True, False):
        _, raw = d._doc.mesh_distances(m.id, json.dumps(bs.ids), int(samples), from_mesh)
        e = np.frombuffer(raw, np.float32)
        if e.size:
            out.append(float(np.mean(np.abs(e) <= T)))
    return min(out) if out else 1.0


def body_review(d, mesh=None, tolerance=None, bodies=None, within=None, places=6, picture=True, cell=None, path=None, views=None, samples=None):
    """The design loop in one call: volume_compare + body_compare at T, merged into ranked places (kind missing | excess | off, mm3,
    maxDepth, area, at, box, face + made_by, by volume | map | both | far, plan region; and as before worst_mm, area_fraction),
    inferred (missing set aside in the plan's inferred regions), trend against the last and the first review (this session), target
    (the plan's verdict) and next (the place to work on). within: the share within T both ways (area samples of the scan and of the bodies, the lower). picture: the deviation map on
    the scan at +-T from the 2-4 views that best see the places, numbered (red missing, blue excess, amber off): PNGs from the CPU
    renderer; the places are also called out in the window (cc.view.annotate, "review <n>")."""
    t0 = time.perf_counter()
    T = float(tolerance or default_tolerance(d))
    m = _Scan(d, mesh)
    bs = _body_set(d, m.id, bodies, T)
    vc = volume_compare(d, m.id, bodies, T, cell, regions=40, within=within, _m=m, _bs=bs)
    cp = compare_core(d, m.id, bodies, T, None, 25.0, within, patches=40, spots=0, faces=0, features=3, _m=m, _bs=bs)
    raw = cp.pop("_")
    dmap = raw["d"]
    plan = _plan(d)
    inferred = {}
    pl = []
    for r in vc["regions"]:
        if r["kind"] == "unsure":
            continue
        if r["kind"] == "missing" and plan:
            hit = next((x.get("name") for x in plan.get("regions", []) if x.get("inferred") and isinstance(x.get("at"), dict)
                        and _in_box(np.asarray([r["centroid"]]), _box(x["at"]))[0]), None)
            if hit:
                inferred[hit] = _r(inferred.get(hit, 0) + r["volume"], 2)
                continue
        pl.append({"kind": "too much" if r["kind"] == "excess" else r["kind"], "mm3": r["volume"], "maxDepth": r["maxDepth"], "area": None, "at": r["deepest"], "box": r["box"],
                   "body": r["body"], "face": r["face"], "made_by": r["made_by"], "by": "volume", "shape": r["shape"]})
    for p in cp["patches"]:
        if p["kind"] != "feature" and p["volume"] < 1.0:
            continue
        kind = "missing" if p["side"] == "outside" else "too much"
        merged = False
        for q in pl:
            if q["by"] in ("volume", "both") and q["kind"] == kind and _boxes_touch(q["box"], p["box"], 2 * T):
                q["by"] = "both"
                q["area"] = _r((q["area"] or 0) + p["area"], 2)
                q["mean"] = p["mean"]
                merged = True
                break
        if not merged:
            pl.append({"kind": "off", "side": p["side"], "mm3": p["volume"], "maxDepth": abs(p["extreme"]), "area": p["area"], "mean": p["mean"],
                       "at": p["extreme_at"], "box": p["box"], "body": p["body"], "face": p["face"], "made_by": p["made_by"], "by": "map",
                       "patch": p["kind"]})
    for side in ("inside", "outside"):
        for f in cp["far"].get(side + "_places", []):
            pl.append({"kind": "too much" if side == "inside" else "missing", "mm3": _r(f["area"] * abs(f["extreme"]) / 2, 2),
                       "maxDepth": abs(f["extreme"]), "area": f["area"], "at": f["center"], "box": f["box"], "by": "far"})
    for p in pl:
        p["score"] = (p["mm3"] or 0) * (1 + (p["maxDepth"] or 0) / T)
        p["region"] = _plan_region(plan, p["at"], p.get("box"))
        out_side = p["kind"] == "missing" or p.get("side") == "outside"
        p["worst_mm"] = _r((p["maxDepth"] or 0) * (1 if out_side else -1), 4)
        p["area_fraction"] = _r((p["area"] or 0) / max(m.area, 1e-9), 5)
    pl.sort(key=lambda p: -p["score"])
    for i, p in enumerate(pl):
        p["n"] = i + 1
        p.pop("score")
    shown = pl[:places]
    score = {"withinT": cp["withinT"], "read": cp["read"], "far": cp["far"]["inside"] + cp["far"]["outside"], "rms": cp.get("rms"),
             "p95": cp.get("p95"), "feature_patches": cp["feature_patches"]}
    volume = {"excess": vc["excess"], "missing": vc["missing"], "unsure": vc["unsure"], "cell": vc["cell"]}
    hist = _state(d).setdefault("reviews", [])
    cur = {"loop": len(hist) + 1, "T": T, **score, **volume, "places": len(pl), "time": time.time()}

    def cmp(a):
        if a is None:
            return None
        dw = cur["withinT"] - a["withinT"]
        dv = (a["excess"] + a["missing"]) - (cur["excess"] + cur["missing"])
        tol_v = max(1.0, 0.02 * (a["excess"] + a["missing"]))
        sw = 0 if abs(dw) < 0.2 else (1 if dw > 0 else -1)
        sv = 0 if abs(dv) < tol_v else (1 if dv > 0 else -1)
        word = "same" if (sw, sv) == (0, 0) else ("better" if sw >= 0 and sv >= 0 else "worse" if sw <= 0 and sv <= 0 else "mixed")
        return {"trend": word, "withinT": _r(dw, 2), "volume_error": _r(-dv, 1), "loop": a["loop"]}
    trend = {"loop": cur["loop"], "vsLast": cmp(hist[-1] if hist else None), "vsFirst": cmp(hist[0] if hist else None)}
    hist.append(cur)
    read = raw["read"]
    out = {"tolerance": T, "within": _within_both_ways(d, m, bs, T), "score": score, "volume": volume,
           "by_feature": cp.get("by_feature", [])[:3], "places": shown, "placesFound": len(pl), "inferred": inferred, "trend": trend,
           "target": _plan_verdict(d, dict(score, T=T))}
    if shown:
        p = shown[0]
        step = {"missing": "material missing: model the feature there (a %s of %.1f mm3)" % (p.get("shape", "patch"), p["mm3"] or 0),
                "too much": "material the part has not: cut it or move the face back",
                "off": "a face off by %.2f mm: read the profile across it, then fix the feature that made it" % (p.get("mean") or 0)}[p["kind"]]
        out["next"] = {"place": p["n"], "at": p["at"], "made_by": p.get("made_by"), "step": step}
    else:
        out["next"] = None
    _state(d)["review_places"] = [{"n": p["n"], "kind": p["kind"], "at": p["at"]} for p in shown]
    try:
        from . import view as _view
        kept = [a for a in _view.annotations(d) if not str(a.get("text", "")).startswith("review ")]
        _view.clear(d)
        for a in kept:
            _view.annotate(d, a["point"], a["text"], a["color"])
        for p in shown:
            _view.annotate(d, p["at"], "review %d: %s" % (p["n"], p["kind"]), KIND_COLOR[p["kind"]])
    except Exception:
        pass
    if picture:
        try:
            dv = dmap.copy()
            dv[~(read | raw["far"])] = np.nan
            out["picture"] = _review_picture(d, m, dv, T, shown, path, views)
        except Exception as e:
            out["pictureWhy"] = "%s: %s" % (type(e).__name__, e)
    out["ms"] = int((time.perf_counter() - t0) * 1000)
    return out


# ============================================================================ check

def _export_import(d, bodies, path):
    """Writes bodies to `path` (by its extension) and reads it back into a fresh design: that design."""
    from .design import Design
    d.export(path, bodies=bodies)
    back = Design("read back", show=False)
    back.import_file(path)
    return back


def _vertices_of(d, body):
    t = d.topology(body)
    pts = [p for e in t["edges"] for p in e.get("ends", [])]
    if not pts:
        return np.zeros((0, 3))
    return np.unique(np.round(np.asarray(pts, float).reshape(-1, 3), 9), axis=0)


def round_trip(d, body=None, keep=None):
    """A body written as STEP and read back: faces, solids, bodies, free edges, volume, the largest gap between where its corners were and
    where they came back, ok. keep: a path to leave the STEP file at."""
    b = _body_id(d, body) if body is not None else next(x["id"] for x in d.bodies if x.get("kind") != "mesh")
    fd, p = tempfile.mkstemp(suffix=".step")
    os.close(fd)
    try:
        back = _export_import(d, [b], keep or p)
    finally:
        try:
            os.remove(p)
        except OSError:
            pass
    b0 = d.body(b)
    bb = [x for x in back.bodies]
    v0 = b0.get("volume") or 0.0
    v1 = sum(x.get("volume") or 0.0 for x in bb)
    free = sum(back.mesh_info(x["id"])["boundary_edges"] for x in bb)
    out = {"faces": [b0.get("faces"), sum(x.get("faces", 0) for x in bb)], "solids": [b0.get("solids"), sum(x.get("solids", 0) for x in bb)],
           "bodies": len(bb), "free_edges": free, "volume": [_r(v0, 3), _r(v1, 3)]}
    gap = None
    try:
        P0 = _vertices_of(d, b)
        P1 = np.concatenate([_vertices_of(back, x["id"]) for x in bb]) if bb else np.zeros((0, 3))
        if len(P0) and len(P1):
            gap = float(max(_nearest_points(P1, P0)[0].max(), _nearest_points(P0, P1)[0].max()))
    except Exception:
        gap = None
    out["gap"] = _r(gap, 5)
    out["ok"] = bool(out["faces"][0] == out["faces"][1] and out["solids"][0] == out["solids"][1] and len(bb) == 1 and free == 0
                     and (gap is None or gap < 1e-3) and abs(v0 - v1) <= 1e-4 * max(abs(v0), 1))
    return out


def _steps_between(fr, step_mm, T, limit):
    lim = max(0.1, T / 2)
    planes = [r for r in fr if r["kind"] == "plane" and r.get("normal")]
    out = []
    for a in range(len(planes)):
        for b in range(a + 1, len(planes)):
            p, q = planes[a], planes[b]
            na, nb = np.asarray(p["normal"]), np.asarray(q["normal"])
            if na @ nb < math.cos(math.radians(1.0)):
                continue
            off = abs((np.asarray(q["centroid"]) - np.asarray(p["centroid"])) @ na)
            if 1e-4 < off < step_mm:
                out.append({"kind": "plane", "faces": [p["index"], q["index"]], "made_by": [p["made_by"], q["made_by"]], "offset": _r(off, 4),
                            "ask": off < lim, "at": _r((np.asarray(p["centroid"]) + np.asarray(q["centroid"])) / 2)})
    cyl = [r for r in fr if r["kind"] == "cylinder" and r.get("axis") and r.get("radius")]
    for a in range(len(cyl)):
        for b in range(a + 1, len(cyl)):
            p, q = cyl[a], cyl[b]
            aa, ab = np.asarray(p["axis"]), np.asarray(q["axis"])
            if abs(aa @ ab) < math.cos(math.radians(1.0)):
                continue
            off = np.asarray(q["axis_at"]) - np.asarray(p["axis_at"])
            if np.linalg.norm(off - (off @ aa) * aa) > 0.05:
                continue
            dr = abs(p["radius"] - q["radius"])
            if 1e-4 < dr < step_mm:
                out.append({"kind": "cylinder", "faces": [p["index"], q["index"]], "made_by": [p["made_by"], q["made_by"]], "offset": _r(dr, 4),
                            "ask": dr < lim})
    out.sort(key=lambda r: (r["made_by"][0] == r["made_by"][1], r["offset"]))
    return out[:limit]


def body_check(d, body=None, before=None, tiny_area=0.5, short_edge=0.1, step_mm=0.3, tolerance=0.2, narrow=0.3, round_trip=False, limit=12):
    """A body looked over for the next feature and the export: closed (free and non-manifold edges as it meshes), solids, volume, area,
    tiny faces (< tiny_area), narrow faces (2 area / perimeter < narrow), short edges, steps (flat faces facing one way, or coaxial
    cylinders, a hair apart: < step_mm; 'ask' under max(0.1, T / 2); between different features first). round_trip=True: STEP written
    and read back (faces, solids, free edges, corner gap); round_trip='find' also bisects the timeline for the first feature whose body
    doesn't come back whole. ok, clean and problems sum it up. before=feature: the body as it stood before it."""
    dd = _at_feature(d, before)
    names = [_body_name(dd, body)] if body else [b["name"] for b in dd.bodies if b.get("kind") != "mesh"]
    bs = _Bodies(dd, [_body_id(dd, n) for n in names])
    res = {}
    for bi, n in enumerate(names):
        bid = _body_id(dd, n)
        b = dd.body(bid)
        fr = _face_rows(bs, bi)
        er = [e for e in _edge_rows(bs, bi, fr) if not e.get("seam")]
        mi = dd.mesh_info(bid)
        free, nonman = mi["boundary_edges"], mi["non_manifold_edges"]
        solids = b.get("solids", 0)
        r = {"closed": free == 0 and nonman == 0, "solids": solids, "kind": b.get("kind"), "volume": _r(b.get("volume"), 3),
             "area": _r(b.get("area"), 3), "faces": len(fr), "edges": {"count": len(er), "free": free, "nonManifold": nonman}}
        r["tiny"] = [{"face": f["index"], "area": f["area"], "made_by": f["made_by"]} for f in fr if (f["area"] or 0) < tiny_area][:limit]
        perim = {}
        for e in bs.topo[bi]["edges"]:
            for fi in set(e.get("faces", [])):
                perim[fi] = perim.get(fi, 0.0) + (e.get("size") or 0.0)
        nar = []
        for f in fr:
            per = perim.get(f["index"], 0.0)
            w = 2 * (f["area"] or 0) / per if per > 0 else 0
            if w < narrow and (f["area"] or 0) >= tiny_area:
                nar.append({"face": f["index"], "width": _r(w, 5), "made_by": f["made_by"]})
        r["narrow"] = nar[:limit]
        r["shortEdges"] = [{"edge": e["index"], "length": e["length"], "mid": e["mid"], "made_by": e["made_by"]} for e in er
                           if (e["length"] or 0) < short_edge][:limit]
        st = _steps_between(fr, step_mm, tolerance, limit)
        r["steps"] = st
        r["stepsBetweenFeatures"] = [s for s in st if s["made_by"][0] != s["made_by"][1]]
        probs = []
        if free:
            probs.append("%d free edges (not closed)" % free)
        if nonman:
            probs.append("%d non-manifold edges" % nonman)
        if solids != 1:
            probs.append("%d solids" % solids)
        if r["tiny"]:
            probs.append("%d tiny faces" % len(r["tiny"]))
        if r["narrow"]:
            probs.append("%d narrow faces" % len(r["narrow"]))
        if round_trip:
            r["readBack"] = _round_trip(dd, bid)
            if not r["readBack"]["ok"]:
                probs.append("STEP round trip not whole")
        r["problems"] = probs
        r["ok"] = not probs
        r["clean"] = not probs and not r["shortEdges"] and not r["steps"]
        res[n] = r
    if round_trip == "find":
        res["find"] = find_round_trip(dd, names[0] if len(names) == 1 else None)
    return res[names[0]] if len(names) == 1 and round_trip != "find" else res


_round_trip = round_trip


def find_round_trip(d, body=None):
    """Bisects the timeline for the first feature after which a body doesn't survive a STEP round trip: {"first_bad", "type", "checked",
    "readBack"} (first_bad None if all come back). On a fork, rolled back step by step: the design isn't touched."""
    from . import fork
    tl = d.info()["timeline"]
    idx = [i for i, f in enumerate(tl) if f["type"] not in ("sketch", "plane", "axis", "point") and f["status"] not in ("suppressed", "rolled back")]
    if not idx:
        return {"first_bad": None, "checked": 0}
    f = fork(d)
    checked = {}

    def bodies_at(k):
        f.rollback(tl[idx[k]]["name"])
        return [b for b in f.bodies if b.get("kind") != "mesh" and (body is None or b["name"] == body)]

    def bad(k):
        if k not in checked:
            checked[k] = any(not _round_trip(f, b["id"])["ok"] for b in bodies_at(k))
        return checked[k]
    if not bad(len(idx) - 1):
        return {"first_bad": None, "checked": len(checked)}
    lo, hi = 0, len(idx) - 1
    while lo < hi:
        mid = (lo + hi) // 2
        if bad(mid):
            hi = mid
        else:
            lo = mid + 1
    bb = bodies_at(lo)
    bad_body = next((b for b in bb if not _round_trip(f, b["id"])["ok"]), bb[0] if bb else None)
    return {"first_bad": tl[idx[lo]]["name"], "type": tl[idx[lo]]["type"], "checked": len(checked),
            "readBack": _round_trip(f, bad_body["id"]) if bad_body else None}


# ============================================================================ fillets

def _fit_line2(P):
    c = P.mean(0)
    _, _, vt = np.linalg.svd(P - c, full_matrices=False)
    dvec = vt[0]
    nrm = np.array([-dvec[1], dvec[0]])
    return c, dvec, nrm, float(np.sqrt((((P - c) @ nrm) ** 2).mean()))


def _seg_d(Q, a, b):
    ab = b - a
    t = np.clip(((Q - a) @ ab) / max(ab @ ab, 1e-300), 0, 1)
    return np.linalg.norm(Q - (a + t[:, None] * ab), axis=1)


def _poly_distance(P, p):
    """Least distance from point p to a polyline P."""
    if len(P) == 1:
        return float(np.linalg.norm(P[0] - p))
    A, B = P[:-1], P[1:]
    ab = B - A
    t = np.clip(np.einsum("ij,ij->i", p - A, ab) / np.maximum(np.einsum("ij,ij->i", ab, ab), 1e-300), 0, 1)
    return float(np.min(np.linalg.norm(A + t[:, None] * ab - p, axis=1)))


def _profile_dist(Q, c, u1, u2, R, chamfer=False):
    """Distance of 2D points to the corner profile: line c + s u1, a round (or chamfer) R, line c + s u2."""
    th = math.acos(float(np.clip(u1 @ u2, -1, 1)))
    if R <= 1e-9:
        return np.minimum(_seg_d(Q, c, c + 100 * u1), _seg_d(Q, c, c + 100 * u2))
    if chamfer:
        t1, t2 = c + R * u1, c + R * u2
        return np.min([_seg_d(Q, t1, t1 + 100 * u1), _seg_d(Q, t2, t2 + 100 * u2), _seg_d(Q, t1, t2)], axis=0)
    tdist = R / math.tan(th / 2)
    t1, t2 = c + tdist * u1, c + tdist * u2
    ctr = c + _unit(u1 + u2) * (R / math.sin(th / 2))
    dl = np.minimum(_seg_d(Q, t1, t1 + 100 * u1), _seg_d(Q, t2, t2 + 100 * u2))
    a1 = math.atan2(*(t1 - ctr)[::-1])
    a2 = math.atan2(*(t2 - ctr)[::-1])
    ang = np.arctan2(Q[:, 1] - ctr[1], Q[:, 0] - ctr[0])
    span = (a2 - a1 + math.pi) % (2 * math.pi) - math.pi
    rel = (ang - a1) % (2 * math.pi) if span >= 0 else (a1 - ang) % (2 * math.pi)
    da = np.abs(np.linalg.norm(Q - ctr, axis=1) - R)
    da[rel > abs(span)] = np.inf
    return np.minimum(dl, da)


def _golden(f, a, b, tol=1e-3):
    g = (math.sqrt(5) - 1) / 2
    c, e = b - g * (b - a), a + g * (b - a)
    fc, fe = f(c), f(e)
    while abs(b - a) > tol:
        if fc < fe:
            b, e, fe = e, c, fc
            c = b - g * (b - a)
            fc = f(c)
        else:
            a, c, fc = c, e, fe
            e = a + g * (b - a)
            fe = f(e)
    x = (a + b) / 2
    return x, f(x)


def _station(m, cen, p, t, side1, side2, reach, spacing, shape, others):
    """The round across an edge at one station: radius, residuals, a verdict."""
    t = _unit(t)
    (_, u1), (_, u2) = side1, side2
    lim = reach
    for P in others:
        if P is None or not len(P):
            continue
        dd = _poly_distance(P, p)
        if 1e-6 < dd < lim:
            lim = dd
    near_other = lim < reach * 0.999
    reach_s = lim
    cand = np.flatnonzero(np.linalg.norm(cen - p, axis=1) <= reach_s + 7 * spacing)
    if len(cand) < 6:
        return {"verdict": "no scan", "at": _r(p)}
    segs = _tri_section(m.V, m.F[cand], p, t)
    if len(segs) < 4:
        return {"verdict": "no scan", "at": _r(p)}
    k = np.linspace(0, 1, 5)
    S = (segs[:, None, 0] * (1 - k)[None, :, None] + segs[:, None, 1] * k[None, :, None]).reshape(-1, 3)
    ea = u1
    eb = _unit(np.cross(t, ea))
    Q = np.c_[(S - p) @ ea, (S - p) @ eb]
    U1 = np.array([1.0, 0.0])
    U2 = _unit(np.array([u2 @ ea, u2 @ eb]))
    dist0 = _profile_dist(Q, np.zeros(2), U1, U2, 0.0)
    Q = Q[(np.linalg.norm(Q, axis=1) <= reach_s) & (dist0 <= max(0.6 * reach_s, 6 * spacing))]
    if len(Q) < 8:
        return {"verdict": "no scan", "at": _r(p)}
    s1, s2 = Q @ U1, Q @ U2
    d1 = np.abs(Q @ np.array([-U1[1], U1[0]]))
    d2 = np.abs(Q @ np.array([-U2[1], U2[0]]))
    band = max(0.3 * reach_s, 4 * spacing)
    o1 = (s1 > 0.5 * reach_s) & (d1 < band) & (d1 <= d2)
    o2 = (s2 > 0.5 * reach_s) & (d2 < band) & (d2 < d1)
    if o1.sum() < 4 or o2.sum() < 4:
        return {"verdict": "no scan", "at": _r(p), "why": "a face's trace is not seen"}
    c1, dv1, _, rms1 = _fit_line2(Q[o1])
    c2, dv2, _, rms2 = _fit_line2(Q[o2])
    if dv1 @ U1 < 0:
        dv1 = -dv1
    if dv2 @ U2 < 0:
        dv2 = -dv2
    M = np.c_[dv1, -dv2]
    if abs(np.linalg.det(M)) < 1e-6:
        return {"verdict": "parallel faces", "at": _r(p)}
    st = np.linalg.solve(M, c2 - c1)
    corner = c1 + st[0] * dv1
    noise = max(rms1, rms2, 0.3 * spacing)
    step = "step on a face" if max(rms1, rms2) > max(4 * spacing, 0.15 * reach_s / 3) else None
    Qz = Q[np.linalg.norm(Q - corner, axis=1) <= reach_s]

    def rms(R, ch=False):
        dd = np.minimum(_profile_dist(Qz, corner, dv1, dv2, R, ch), 3 * max(noise, spacing))
        return float(np.sqrt((dd ** 2).mean()))
    th = math.acos(float(np.clip(dv1 @ dv2, -1, 1)))
    rmax = reach_s * math.tan(th / 2) * 0.95
    Rs = np.linspace(0, rmax, 40)
    vals = [rms(R) for R in Rs]
    i = int(np.argmin(vals))
    lo_, hi_ = Rs[max(i - 1, 0)], Rs[min(i + 1, len(Rs) - 1)]
    R, rr = _golden(rms, lo_, hi_) if hi_ > lo_ else (float(Rs[i]), vals[i])
    r0 = rms(0.0)
    out = {"at": _r(p), "radius": _r(R, 3), "residual": _r(rr, 4), "sharp_residual": _r(r0, 4), "angle_deg": _r(math.degrees(math.pi - th), 2)}
    tdist = R / math.tan(th / 2) if R > 0 else 0
    cs = np.linspace(0, reach_s * 0.95, 30)
    cvals = [rms(x, True) for x in cs]
    j = int(np.argmin(cvals))
    out["chamfer"] = _r(cs[j], 3)
    out["chamfer_residual"] = _r(cvals[j], 4)
    if (R >= 0.95 * rmax and rmax > 0) or (tdist > 0.45 * reach_s and not near_other):
        out["verdict"] = "at reach"
    elif R < max(2 * spacing, 0.1) or rr > 0.85 * r0 or tdist < 1.5 * spacing:
        out["verdict"] = "sharp"
    elif out["chamfer_residual"] < 0.7 * rr:
        out["verdict"] = "chamfer better"
    else:
        out["verdict"] = "R%.2f" % R
    if shape == "chamfer":
        out["verdict"] = "sharp" if out["chamfer"] < max(2 * spacing, 0.1) else "C%.2f" % out["chamfer"]
    if step and out["verdict"] != "sharp":
        out["note"] = step
    if near_other:
        out["note"] = (out.get("note", "") + "; " if out.get("note") else "") + "another face within reach (%.2f mm)" % lim
    return out


def _snap_round(v, steps=(0.5, 0.25, 0.1), tol=0.1):
    for s in steps:
        r = round(v / s) * s
        if abs(r - v) <= tol:
            return round(r, 4)
    return round(v, 3)


def _pick_edges(er, fr, edges):
    if edges is None:
        return [r for r in er if (r.get("angle_deg") or 0) >= 10]
    items = edges if isinstance(edges, (list, tuple)) else [edges]
    rows = []
    for it in items:
        if isinstance(it, (int, np.integer)):
            rows.append(er[int(it)])
        elif isinstance(it, dict) and it.get("kind") == "edge" and "topo" in it:
            rows.append(er[int(it["topo"])])
        elif isinstance(it, dict):
            rows += [r for r in er if _match(r, it, fr, True)]
        else:
            for e in it:      # a Selection
                if isinstance(e, dict) and e.get("kind") == "edge" and "topo" in e:
                    rows.append(er[int(e["topo"])])
    return rows


def fillet_read(d, mesh=None, edges=None, body=None, shape="round", stations=3, reach=None, before=None):
    """The round (or chamfer) the scan has across model edges, read in cuts of the scan square to each edge at several stations: per edge
    radius (median), sigma (spread between stations), nominal (rounded), off, residual, stations with verdicts (Rx, sharp, no scan,
    chamfer better, at reach; notes: step on a face, another face within reach). edges: topology indices (body_describe), a d.edges()
    Selection, where-dicts, or None (every edge turning 10 degrees or more). reach caps the radius (5 % of the part, at least 3 mm; a round
    at the top is read again at 2x and 4x). {"edges", "sharp", "median", "spread"}."""
    m = _Scan(d, mesh)
    dd = _at_feature(d, before)
    if body is None:
        sel = list(edges) if edges is not None and not isinstance(edges, (int, dict)) else []
        first = next((e for e in sel if isinstance(e, dict) and e.get("body")), None)
        bodies = [b for b in dd.bodies if b.get("kind") != "mesh"]
        if first is not None:
            body = first["body"]
        elif len(bodies) == 1:
            body = bodies[0]["id"]
        else:
            raise ValueError("say which body (have %s)" % ", ".join(b["name"] for b in bodies))
    bs = _Bodies(dd, [_body_id(dd, body)], deflection=0.01)
    fr = _face_rows(bs, 0)
    er = _edge_rows(bs, 0, fr)
    rows = _pick_edges(er, fr, edges)
    size = float(np.ptp(bs.V, axis=0).max())
    base_reach = reach or max(3.0 if shape == "round" else 5.0, 0.05 * size)
    cen = m.V[m.F].mean(1)
    tm_all = np.arange(len(bs.F))
    out, sharp = [], []
    key = "chamfer" if shape == "chamfer" else "radius"
    for r in rows:
        fs = r["faces"]
        P = r.get("_poly")
        if len(fs) != 2 or P is None:
            out.append({"edge": r["index"], "round": None, "why": "not between two faces"})
            continue
        others = [e.get("_poly") for e in er if e["index"] != r["index"] and set(e["faces"]) & set(fs)]
        rr = None
        for mult in ((1, 2, 4) if reach is None else (1,)):
            R_ = base_reach * mult
            sts = []
            for k in range(stations):
                p, tg = _poly_at(P, (k + 0.5) / stations)
                s1 = _face_side(bs, tm_all, fs[0], p, tg)
                s2 = _face_side(bs, tm_all, fs[1], p, tg)
                if s1 is None or s2 is None:
                    sts.append({"verdict": "no normal", "at": _r(p)})
                    continue
                try:
                    sts.append(_station(m, cen, p, tg, s1, s2, R_, m.spacing, shape, others))
                except Exception as ex:
                    sts.append({"verdict": "failed", "why": "%s: %s" % (type(ex).__name__, ex), "at": _r(p)})
            rr = (R_, sts)
            if not any(s.get("verdict") == "at reach" for s in sts):
                break
        R_, sts = rr
        good = [s for s in sts if s.get("verdict", "").startswith("R" if shape == "round" else "C")]
        row = {"edge": r["index"], "kind": r["kind"], "mid": r["mid"], "length": r["length"], "faces": fs, "made_by": r["made_by"],
               "reach": _r(R_, 2), "stations": sts}
        if good and len(good) * 2 >= len([s for s in sts if s.get("verdict") != "no scan"]):
            vals = np.array([s[key] for s in good])
            med = float(np.median(vals))
            sig = float(vals.std(ddof=1)) if len(vals) > 1 else float(np.median([s["residual"] for s in good]))
            nom = _snap_round(med, tol=max(0.1, 0.06 * med))
            row.update({"round": True, key: _r(med, 3), "sigma": _r(sig, 3), "nominal": nom, "off": _r(med - nom, 3),
                        "sigmas": _r(abs(med - nom) / sig, 2) if sig > 1e-9 else None,
                        "residual": _r(float(np.median([s["residual"] for s in good])), 4), "radii": [s[key] for s in good]})
            if shape == "round" and sum(s.get("verdict") == "chamfer better" for s in sts) > len(sts) / 2:
                row["why"] = "a chamfer fits better"
        elif good:
            row.update({"round": False, "why": "only %d of %d stations read a round" % (len(good), len(sts)),
                        key: _r(float(np.median([s[key] for s in good])), 3)})
        else:
            vv = {s.get("verdict") for s in sts}
            if vv <= {"no scan", "failed", "no normal"}:
                row.update({"round": None, "why": "no scan across it"})
            else:
                row.update({"round": False, "why": ", ".join(sorted(v for v in vv if v))})
                sharp.append(r["index"])
        out.append(row)
    vals = [o[key] for o in out if o.get("round")]
    return {"body": bs.names[0], "mesh": m.name, "shape": shape, "edges": out,
            "sharp": {"edges": sharp, "why": "no station reads a %s" % shape} if sharp else None,
            "median": _r(float(np.median(vals)), 3) if vals else None, "spread": _r(float(np.ptp(vals)), 3) if vals else None}


def fillet_try(d, feature, sizes):
    """A fillet or chamfer tried at up to 8 sizes on a fork of the design rolled back to it (nothing after it built, nothing kept): each
    size's builds, closed, faces, volume, ms, and the kernel's message where it refused; largest: the largest size that builds closed.
    Sizes in mm (numbers) or expressions."""
    from . import fork
    tl = d.info()["timeline"]
    row = next((f for f in tl if f["name"] == feature), None)
    if row is None:
        raise KeyError("no feature %r" % (feature,))
    if row["type"] not in ("fillet", "chamfer"):
        raise ValueError("%s is a %s, not a fillet or chamfer" % (feature, row["type"]))
    field = "radius" if row["type"] == "fillet" else "distance"
    f = fork(d)
    f.rollback(feature)
    res = []
    for s in list(sizes)[:8]:
        t0 = time.perf_counter()
        out = {"size": s}
        try:
            f.edit(feature, **{field: s if isinstance(s, str) else "%r mm" % float(s)})
            st = next(x for x in f.info()["timeline"] if x["name"] == feature)
            if st["status"] == "error":
                out.update(builds=False, error="; ".join(st["messages"]))
            else:
                made = [b for b in f.bodies if b.get("kind") != "mesh"]
                out.update(builds=bool(made))
                if made:
                    mi = [f.mesh_info(b["id"]) for b in made]
                    out.update(closed=all(x["boundary_edges"] == 0 and x["non_manifold_edges"] == 0 for x in mi),
                               faces=sum(b["faces"] for b in made), volume=_r(sum(b["volume"] for b in made), 3))
                if st["status"] == "warning":
                    out["warning"] = "; ".join(st["messages"])
        except OpError as ex:
            out.update(builds=False, error=str(ex))
        out["ms"] = int((time.perf_counter() - t0) * 1000)
        res.append(out)
    ok = [r for r in res if r.get("builds") and r.get("closed")]

    def num(r):
        try:
            return float(r["size"])
        except (TypeError, ValueError):
            return r.get("volume") or 0
    return {"feature": feature, "tries": res, "largest": max(ok, key=num)["size"] if ok else None}


# ============================================================================ clearance

def body_clearance(d, body, against=None):
    """How a body stands to the others (every other solid by default): gap (least distance, mm) or, where they touch or run into each other,
    gap 0 and the shared volume (overlap, mm3). Nearest first."""
    me = d.body(body)
    others = against or [b["name"] for b in d.bodies if b["id"] != me["id"] and b.get("kind") != "mesh"]
    hits = {}
    try:
        for h in d.interference():
            hits[(h["a"], h["b"])] = h["volume"]
    except Exception:
        pass
    rows = []
    for o in others:
        ob = d.body(o)
        try:
            g = float(d.measure(me["id"], ob["id"]).get("distance", float("nan")))
        except Exception:
            g = float("nan")
        row = {"body": ob["name"], "gap": _r(g, 4)}
        ov = None
        for (a, b), v in hits.items():
            if {a, b} & {me["id"], me["name"]} and {a, b} & {ob["id"], ob["name"]}:
                ov = v
        if ov is not None or (g == g and g < 1e-6):
            row["gap"] = 0.0
            row["overlap"] = _r(ov or 0.0, 3)
        rows.append(row)
    rows.sort(key=lambda r: (r["gap"] if r["gap"] is not None else 1e9, -(r.get("overlap") or 0)))
    return {"body": me["name"], "against": rows}


def clearance(d, mesh, body, gap=None, n=40000):
    """How far a body stays from a mesh: the least distance from the mesh's points to the body (negative: the mesh runs inside it), with
    gap also how many points are closer than that. {"min_mm", "worst_point", "interference_points", "closer_than_gap"?}; the worst point
    is called out in the window."""
    m = _Scan(d, mesh)
    bs = _Bodies(d, [_body_id(d, body)])
    P = np.concatenate([m.V, m.sample(n)])
    dd, _, _ = bs.query(P)
    i = int(np.argmin(dd))
    out = {"min_mm": float(dd[i]), "worst_point": P[i].tolist(), "interference_points": int((dd < 0).sum())}
    if gap is not None:
        out["closer_than_gap"] = int((dd < gap).sum())
    try:
        from . import view as _view
        _view.annotate(d, P[i], "clearance %.3g mm" % dd[i], "#f08c00")
    except Exception:
        pass
    return out


# ============================================================================ notes

def _notes(d):
    return _state(d).setdefault("notes", [])


def note_add(d, text, at=None, body=None, faces=None, edges=None, by="agent", ask=False):
    """A note pinned at a place (x, y, z) or on faces / edges (topology rows or Selections: their middle), shown in the window and on
    pictures (cc.view.annotate). ask=True also asks the user at the window (cc.app.ask); the answer is the note's reply."""
    from . import view as _view
    if at is None and (faces or edges):
        pts = []
        for it in list(faces or []) + list(edges or []):
            if isinstance(it, dict):
                c = it.get("c", it.get("center", it.get("centroid", it.get("mid"))))
                if c is not None:
                    pts.append(np.asarray(c, float))
        at = np.mean(pts, 0).tolist() if pts else None
    notes = _notes(d)
    note = {"id": len(notes) + 1, "text": str(text), "at": _r(at, 4) if at is not None else None, "body": body, "by": by, "done": False,
            "reply": None, "time": time.time()}
    notes.append(note)
    if at is not None:
        _view.annotate(d, at, "note %d: %s" % (note["id"], str(text)[:40]), "#7048e8")
    if ask:
        try:
            note["reply"] = _view.ask("Note %d: %s" % (note["id"], text))
        except Exception as e:
            note["ask_failed"] = str(e)
    return dict(note)


def note_list(d, note=None, all=False):
    """The open notes (all=True: the done ones too), or one by its id; notes picked in the window's Agent Activity panel (cc.app.picks)
    come in as notes by "user" when the app is there."""
    try:
        from . import app
        if _native.app_available():
            for p in app.picks(clear=True) or []:
                at = p.get("point") if isinstance(p, dict) else None
                note_add(d, p.get("text", "picked") if isinstance(p, dict) else str(p), at=at, by="user")
    except Exception:
        pass
    notes = _notes(d)
    if note is not None:
        return dict(next(n for n in notes if n["id"] == int(note)))
    return [dict(n) for n in notes if all or not n["done"]]


def note_resolve(d, note, reply=None, done=True):
    """A note marked done (or open again), with a reply."""
    n = next(x for x in _notes(d) if x["id"] == int(note))
    n["done"] = bool(done)
    if reply is not None:
        n["reply"] = str(reply)
    return dict(n)


# ============================================================================ the deviation workspace: both maps, alignment, hotspots, thickness

def _generic_patches(P, va, dv, idx_over, T, spacing, grain, face_fn=None):
    out = []
    for sgn in (1, -1):
        idx = idx_over[np.sign(dv[idx_over]) == sgn]
        for c in clusters(P[idx], grain):
            if len(c) < 3:
                continue
            ii = idx[c]
            a = va[ii]
            area = float(a.sum())
            ad = np.abs(dv[ii])
            j = int(np.argmax(ad))
            w = a / max(area, 1e-12)
            depth = float(np.median(ad))
            mean = float((dv[ii] * w).sum())
            feat = area >= 4.0 and area >= 25 * spacing ** 2 and depth >= 2 * T
            p = {"centroid": _r((P[ii] * w[:, None]).sum(0)), "box": {"min": _r(P[ii].min(0)), "max": _r(P[ii].max(0))}, "area": _r(area, 2),
                 "count": int(len(ii)), "mean": _r(mean), "extreme": _r(float(dv[ii][j])), "extreme_at": _r(P[ii][j]), "extreme_index": int(ii[j]),
                 "depth": _r(depth), "volume": _r(float((a * np.maximum(ad - T, 0)).sum()), 3), "kind": "feature" if feat else "texture",
                 "side": "outside" if mean > 0 else "inside", "few": ii[np.linspace(0, len(ii) - 1, min(5, len(ii))).astype(int)].tolist()}
            if face_fn is not None:
                p.update(face_fn(ii))
            out.append(p)
    out.sort(key=lambda p: -p["volume"])
    return out


def _map_stats(x, T, maxd):
    ok = np.isfinite(x) & (np.abs(np.nan_to_num(x, nan=np.inf)) <= maxd)
    y = x[ok]
    if len(y) == 0:
        return {"measured": 0}
    return {"measured": int(ok.sum()), "of": int(len(x)), "min": _r(y.min(), 4), "max": _r(y.max(), 4), "mean": _r(y.mean(), 4),
            "rms": _r(float(np.sqrt((y ** 2).mean())), 4), "sigma": _r(float(y.std()), 4),
            "withinTolerancePct": _r(100.0 * float((np.abs(y) <= T).mean()), 2), "p95": _r(float(np.percentile(np.abs(y), 95)), 4)}


def compare_in_deviation(d, mesh=None, bodies=None, tolerance=None, range=None, max_distance=None, ways="both", patches=8, picture=False,
                         path=None):
    """Both maps, no best fit (the scan's own frame): the scan against the bodies (stats, patches, far) and, ways='both', the bodies against
    the scan (onReference: backedPct, withinTolerancePct, farPct, noScanPct; patches with face + made_by, side outside = model proud of the
    scan; far.outside = model material the part has not; noScan = model surface with no scan behind it: inferred or wrong). The plan's
    verdict when there's a plan. max_distance (search distance) 10 T. Sets the design's deviation map (deviation_hotspots, _export).
    picture=True: the scan map at +-range (3 T) as a PNG."""
    T = float(tolerance or default_tolerance(d))
    maxd = float(max_distance or 10 * T)
    rng = float(range or 3 * T)
    m = _Scan(d, mesh)
    bs = _body_set(d, m.id, bodies, T)
    cp = compare_core(d, m.id, bodies, T, maxd, 25.0, patches=patches, spots=0, faces=0, features=8, _m=m, _bs=bs)
    raw = cp.pop("_")
    dd = raw["d"]
    out = {"reading": {"tolerance": T, "range": rng, "maxDistance": maxd}, "reference": "bodies %s" % ", ".join(bs.names),
           "stats": _map_stats(dd, T, maxd), "patches": cp["patches"], "far": cp["far"], "withinT": cp["withinT"],
           "feature_patches": cp["feature_patches"], "volume": cp["volume"]}
    dm = {"mesh": m.id, "source": "bodies", "bodies": bs.names, "d": dd, "T": T, "max_distance": maxd, "range": rng}
    if ways == "both":
        spacing = max(0.2, m.spacing)
        P, tri, _ = bs.samples(spacing=spacing)
        dr = m.distance(P)[0]
        va = np.full(len(P), bs.area() / len(P))
        ad = np.abs(dr)
        backed = ad <= maxd
        far_out = (dr > maxd) & (dr <= maxd + 25)
        noscan = ~backed & ~far_out
        over = np.flatnonzero(backed & (ad > T))
        sp = math.sqrt(bs.area() / len(P))

        def face_fn(ii):
            k = bs.face_key(tri[ii])
            vals, cnt = np.unique(k, return_counts=True)
            f = bs.face(int(tri[ii][np.flatnonzero(k == vals[cnt.argmax()])[0]]))
            return {"body": f["body"], "face": f["face"], "made_by": f["made_by"]}
        rp = _generic_patches(P, va, dr, over, T, sp, 3 * sp, face_fn)
        ns = _generic_patches(P, va, np.where(noscan, -1.0, 0.0), np.flatnonzero(noscan), 0.0, sp, 3 * sp, face_fn)
        for p in ns:
            for k in ("mean", "extreme", "depth", "volume", "kind", "side"):
                p.pop(k, None)
        fo = _generic_patches(P, va, dr, np.flatnonzero(far_out), maxd, sp, 3 * sp, face_fn)
        out["onReference"] = {"samples": len(P), "spacing": _r(sp, 3), "backedPct": _r(100.0 * backed.mean(), 2),
                              "withinTolerancePct": _r(100.0 * float((ad <= T).mean()), 2),
                              "withinOfBackedPct": _r(100.0 * float((ad[backed] <= T).mean()) if backed.any() else 0.0, 2),
                              "farPct": _r(100.0 * far_out.mean(), 2), "noScanPct": _r(100.0 * noscan.mean(), 2), "stats": _map_stats(dr, T, maxd),
                              "patches": rp[:patches], "far": {"outside": fo[:patches]}, "noScan": sorted(ns, key=lambda p: -p["area"])[:patches]}
        dm["ref"] = {"P": P, "d": np.where(backed | far_out, dr, np.nan), "raw": dr, "area": va, "spacing": sp, "tri": tri, "noscan": noscan}
    _state(d)["devmap"] = dm
    plan = _plan(d)
    if plan:
        out["plan"] = _plan_verdict(d, {"withinT": cp["withinT"], "T": T, "feature_patches": cp["feature_patches"],
                                        "model_withinT": out.get("onReference", {}).get("withinTolerancePct")})
    if picture:
        dv = dd.copy()
        dv[np.abs(np.nan_to_num(dv, nan=np.inf)) > maxd] = np.nan
        out["picture"] = render_map(d, m, dv, path or os.path.join(OUT_DIR, "%s-deviation-%d.png" % (d.name, int(time.time() * 1000))),
                                    range_mm=rng)
    return out


def _devmap(d):
    dm = _state(d).get("devmap")
    if not dm:
        raise ValueError("no deviation map yet: compare_in_deviation, deviation_align or deviation_element first")
    return dm


def _kabsch(A, B, w=None):
    w = np.ones(len(A)) if w is None else w
    ca = (A * w[:, None]).sum(0) / w.sum()
    cb = (B * w[:, None]).sum(0) / w.sum()
    H = ((A - ca) * w[:, None]).T @ (B - cb)
    U, _, Vt = np.linalg.svd(H)
    D = np.diag([1, 1, np.sign(np.linalg.det(Vt.T @ U.T))])
    R = Vt.T @ D @ U.T
    return R, cb - R @ ca


def _rotvec(w):
    th = np.linalg.norm(w)
    if th < 1e-12:
        return np.eye(3)
    k = w / th
    K = np.array([[0, -k[2], k[1]], [k[2], 0, -k[0]], [-k[1], k[0], 0]])
    return np.eye(3) + math.sin(th) * K + (1 - math.cos(th)) * K @ K


def _icp(S, RV, RF, rn, R, t, iters=30, search=None, trim=3.0):
    """Point-to-plane ICP of points S onto the surface (RV, RF) with triangle normals rn. (R, t, rms, matched)."""
    rms, n = None, 0
    for _ in range(iters):
        X = S @ R.T + t
        Q, tri, dd = _closest(RV, RF, X)
        ad = np.abs(dd)
        keep = ad <= max(trim * np.median(ad), 1e-3)
        if search is not None:
            keep &= ad <= search
        if keep.sum() < 6:
            break
        Xk, Qk, Nk = X[keep], Q[keep], rn[tri[keep]]
        c = Xk.mean(0)
        A = np.c_[np.cross(Xk - c, Nk), Nk]
        b = -np.einsum("ij,ij->i", Xk - Qk, Nk)
        sol, *_ = np.linalg.lstsq(A, b, rcond=None)
        dR = _rotvec(sol[:3])
        R = dR @ R
        t = dR @ (t - c) + c + sol[3:]
        rms = float(np.sqrt((b ** 2).mean()))
        n = int(keep.sum())
        if np.linalg.norm(sol) < 1e-7:
            break
    return R, t, rms, n


def _rotations24():
    import itertools
    out = []
    for perm in itertools.permutations(range(3)):
        for signs in itertools.product((1, -1), repeat=3):
            M = np.zeros((3, 3))
            for i, (p, s) in enumerate(zip(perm, signs)):
                M[i, p] = s
            if np.linalg.det(M) > 0:
                out.append(M)
    return out


def _reference_mesh(d, reference):
    """(V, F, label) of a reference part: body names / ids of the design, or a STEP / STL / OBJ / 3MF file (read into a scratch design)."""
    names = {b["name"] for b in d.bodies} | {b["id"] for b in d.bodies}
    if isinstance(reference, (list, tuple)) or (isinstance(reference, str) and reference in names):
        refs = [reference] if isinstance(reference, str) else list(reference)
        bs = _Bodies(d, [_body_id(d, r) for r in refs])
        return bs.V, bs.F, "bodies %s" % ", ".join(bs.names)
    from .design import Design
    tmp = Design("reference", show=False)
    tmp.import_file(str(reference))
    bs = _Bodies(tmp, [b["id"] for b in tmp.bodies])
    return bs.V, bs.F, os.path.basename(str(reference))


def deviation_align(d, reference, mesh=None, mode="auto", pairs=None, vertices=None, box=None, search_distance=None, tolerance=None,
                    max_distance=None, n=20000, apply=False, name=None):
    """Rigid best fit (no scale) between the scan and a reference part (body names, or a STEP / STL path), then the deviation map under it.
    mode 'auto' (the 24 principal-axis poses and as it is, kept by a capped mean distance, then point-to-plane ICP), 'points' (pairs
    [{"scan": xyz, "reference": xyz}, ...], at least 3, then ICP), 'local' (refine the fit in hand on scan vertices / a box within
    search_distance). The alignment: rms, matched, transform (scan -> reference), to_scan (reference -> scan), rotation_deg,
    translation; the map's stats. apply=True moves the scan onto the reference as a Move feature (named `name`)."""
    m = _Scan(d, mesh)
    RV, RF, rname = _reference_mesh(d, reference)
    rn = _face_normals(RV, RF)
    T = float(tolerance or default_tolerance(d))
    S = m.sample(n, seed=3)
    diag = float(np.linalg.norm(np.ptp(RV, axis=0)))
    t0 = time.perf_counter()
    if mode == "points":
        if not pairs or len(pairs) < 3:
            raise ValueError("points mode needs at least 3 pairs")
        R, t = _kabsch(np.array([p["scan"] for p in pairs], float), np.array([p["reference"] for p in pairs], float))
        R, t, rms, k = _icp(S, RV, RF, rn, R, t, 40)
    elif mode == "local":
        M = np.asarray(_state(d).get("devmap", {}).get("transform", np.eye(4)), float)
        R, t = M[:3, :3], M[:3, 3]
        sel = np.ones(len(m.V), bool)
        if vertices is not None:
            sel = np.zeros(len(m.V), bool)
            sel[np.asarray(vertices, int)] = True
        if box is not None:
            sel &= _in_box(m.V, _box(box))
        if sel.sum() < 6:
            raise ValueError("a local fit needs a surface: vertices or box")
        R, t, rms, k = _icp(m.V[sel], RV, RF, rn, R, t, 40, search=search_distance or 3 * T)
    else:
        cap = 0.05 * diag
        cs, cr = S.mean(0), RV.mean(0)
        vs = np.linalg.svd(S - cs, full_matrices=False)[2]
        vr = np.linalg.svd(RV - cr, full_matrices=False)[2]
        cands = [(np.eye(3), np.zeros(3))]
        for M in _rotations24():
            R0 = vr.T @ M @ vs
            cands.append((R0, cr - R0 @ cs))
        S1 = S[:: max(1, len(S) // 800)]
        S2 = S[:: max(1, len(S) // 3000)]

        def score(P, R1, t1):
            return float(np.minimum(np.abs(_closest(RV, RF, P @ R1.T + t1)[2]), cap).mean())
        stage = []
        for R0, t0_ in cands:
            R1, t1, _, _ = _icp(S1, RV, RF, rn, R0, t0_, 4)
            stage.append((score(S1, R1, t1), R1, t1))
        stage.sort(key=lambda x: x[0])
        best = None
        for _, R1, t1 in stage[:4]:
            R2, t2, _, _ = _icp(S2, RV, RF, rn, R1, t1, 12)
            sc = score(S2, R2, t2)
            if best is None or sc < best[0]:
                best = (sc, R2, t2)
        R, t, rms, k = _icp(S[::2], RV, RF, rn, best[1], best[2], 30)
        R, t, rms, k = _icp(S, RV, RF, rn, R, t, 15, trim=6.0)
    M = np.eye(4)
    M[:3, :3], M[:3, 3] = R, t
    Minv = np.linalg.inv(M)
    Vs = RV @ Minv[:3, :3].T + Minv[:3, 3]
    dd = _closest(Vs, RF, m.V)[2]
    maxd = float(max_distance or 10 * T)
    _state(d)["devmap"] = {"mesh": m.id, "source": "reference", "reference": rname, "d": dd, "T": T, "max_distance": maxd, "range": 3 * T,
                           "transform": M, "ref_mesh": (Vs, RF)}
    out = {"reference": rname, "mode": mode,
           "alignment": {"rms": _r(rms, 5), "matched": k, "transform": _r(M, 6), "to_scan": _r(Minv, 6),
                         "rotation_deg": _r(math.degrees(math.acos(np.clip((np.trace(R) - 1) / 2, -1, 1))), 4), "translation": _r(t, 4)},
           "stats": _map_stats(dd, T, maxd), "ms": int((time.perf_counter() - t0) * 1000)}
    if apply:
        out["moved"] = d.move_body(name, [m.id], matrix=[float(x) for x in M[:3].ravel()])
    return out


def deviation_hotspots(d, tolerance=None, patches=8, grain=None, on="scan", far=25.0):
    """The deviation map read as patches over tolerance, largest first: centroid, box, area, count, mean, extreme (its point and vertex),
    depth, volume, kind (feature: material missing / misplaced; texture: roughness), side, a few vertices; found, over, unmeasured;
    far.inside (scan deep inside the reference: a hole, pocket or slot the model lacks) and far.outside. on='reference' reads the
    reference side (compare_in_deviation), with noScan."""
    dm = _devmap(d)
    T = float(tolerance or dm["T"])
    maxd = dm["max_distance"]
    if on == "reference":
        ref = dm.get("ref")
        if ref is None:
            raise ValueError("the reference side isn't measured: compare_in_deviation(ways='both')")
        P, dv, va, sp = ref["P"], ref["raw"], ref["area"], ref["spacing"]
        g = grain or 3 * sp
        ok = np.isfinite(ref["d"]) & (np.abs(dv) <= maxd)
        over = np.flatnonzero(ok & (np.abs(dv) > T))
        ps = _generic_patches(P, va, dv, over, T, sp, g)
        ns = _generic_patches(P, va, -np.ones(len(P)), np.flatnonzero(ref["noscan"]), 0.0, sp, g)
        far_o = np.flatnonzero((dv > maxd) & (dv <= maxd + far))
        return {"on": "reference", "tolerance": T, "found": len(ps), "over": int(len(over)), "features": sum(p["kind"] == "feature" for p in ps),
                "patches": ps[:patches], "unmeasured": int((~ok).sum()), "far": {"outside": int(len(far_o))},
                "noScan": [{k: p[k] for k in ("centroid", "box", "area", "count")} for p in sorted(ns, key=lambda p: -p["area"])[:patches]],
                "noScanPct": _r(100.0 * ref["noscan"].mean(), 2)}
    m = _Scan(d, dm["mesh"])
    dv = dm["d"]
    g = grain or 3 * m.spacing
    ad = np.abs(np.nan_to_num(dv, nan=np.inf))
    ok = np.isfinite(dv) & (ad <= maxd)
    over = np.flatnonzero(ok & (ad > T))
    ps = _generic_patches(m.V, m.vertex_area, dv, over, T, m.spacing, g)
    fi = np.isfinite(dv) & (ad > maxd) & (ad <= maxd + far)
    return {"on": "scan", "tolerance": T, "found": len(ps), "over": int(len(over)), "features": sum(p["kind"] == "feature" for p in ps),
            "patches": ps[:patches], "unmeasured": int((~ok).sum()),
            "far": {"inside": int((fi & (dv < 0)).sum()), "outside": int((fi & (dv > 0)).sum()),
                    "inside_places": _far_clusters(m, dv, np.flatnonzero(fi & (dv < 0)), max(g, 1.0)),
                    "outside_places": _far_clusters(m, dv, np.flatnonzero(fi & (dv > 0)), max(g, 1.0))}}


def deviation_export(d, path=None, side="scan", format=None):
    """The deviation map as data: side 'scan' (a reading per scan vertex) or 'reference' (per sample on the reference); format ply (binary,
    the default), npy (N x 4 float32: x, y, z, d) or csv. d is NaN where there's no reading. {path, bytes, readings, measured,
    withinTolerance(Pct), tolerance, searchDistance}."""
    dm = _devmap(d)
    if side == "reference":
        if "ref" not in dm:
            raise ValueError("no reference-side readings: compare_in_deviation(ways='both')")
        P, dv = dm["ref"]["P"], dm["ref"]["raw"]
    else:
        P, dv = _Scan(d, dm["mesh"]).V, dm["d"]
    fmt = (format or (path.rsplit(".", 1)[-1] if path and "." in os.path.basename(path) else "ply")).lower()
    if path is None or path.endswith("/") or os.path.isdir(path):
        folder = path or OUT_DIR
        os.makedirs(folder, exist_ok=True)
        path = os.path.join(folder, "%s-deviation-%s.%s" % (d.name, side, fmt))
    X = np.c_[P, dv].astype(np.float32)
    if fmt == "npy":
        np.save(path, X)
    elif fmt == "csv":
        np.savetxt(path, X, delimiter=",", header="x,y,z,d", comments="", fmt="%.6g")
    elif fmt == "ply":
        with open(path, "wb") as fh:
            fh.write(("ply\nformat binary_little_endian 1.0\nelement vertex %d\nproperty float x\nproperty float y\nproperty float z\n"
                      "property float deviation\nend_header\n" % len(X)).encode())
            fh.write(X.astype("<f4").tobytes())
    else:
        raise ValueError("format: ply, npy or csv")
    T, maxd = dm["T"], dm["max_distance"]
    ok = np.isfinite(dv) & (np.abs(np.nan_to_num(dv, nan=np.inf)) <= maxd)
    w = int((ok & (np.abs(np.nan_to_num(dv)) <= T)).sum())
    return {"path": path, "bytes": os.path.getsize(path), "format": fmt, "side": side, "readings": int(len(dv)), "measured": int(ok.sum()),
            "withinTolerance": w, "withinTolerancePct": _r(100.0 * w / max(ok.sum(), 1), 2), "tolerance": T, "searchDistance": maxd}


def _element_distance(el, P):
    k = el["kind"]
    c = np.asarray(el.get("center", el.get("origin", [0, 0, 0])), float)
    if k == "plane":
        n = _unit(el["normal"])
        return (P - c) @ n
    if k == "sphere":
        return np.linalg.norm(P - c, axis=1) - el["radius"]
    a = _unit(el.get("axis", el.get("axis_dir", [0, 0, 1])))
    D = P - c
    h = D @ a
    rho = np.linalg.norm(D - h[:, None] * a, axis=1)
    if k == "cylinder":
        return rho - el["radius"]
    if k == "cone":
        ha = math.radians(el["half_angle_deg"])
        return (rho - (el["radius"] + h * math.tan(ha))) * math.cos(ha)
    if k == "torus":
        return np.hypot(rho - el["radius"], h) - el["minor_radius"]
    raise ValueError("can't measure against a %s" % k)


def deviation_element(d, element, mesh=None, side=None, facing_deg=None, tolerance=None, max_distance=None):
    """How far the scan strays from a fitted element instead of the model: element a dict {"kind": plane | cylinder | cone | sphere | torus,
    "center" / "origin", "normal" | "axis" (or fit_cylinder's "axis_dir"), "radius", "half_angle_deg", "minor_radius", "name"?} (what
    fit_plane / fit_cylinder / fit_sphere return, with "kind" added). side 'outward' (+ the scan outside it) or 'inward' (a bore: sign
    flipped), read off the scan's normals by default; facing_deg: only scan facing the element's surface. Sets the deviation map."""
    el = dict(element)
    if "kind" not in el:
        el["kind"] = "plane" if "normal" in el and "radius" not in el else ("cylinder" if "axis_dir" in el or "axis" in el else "sphere")
    m = _Scan(d, mesh)
    T = float(tolerance or default_tolerance(d))
    maxd = float(max_distance or 10 * T)
    dv = _element_distance(el, m.V)
    eps = 1e-3
    g = _unit_rows(np.stack([(_element_distance(el, m.V + eps * e) - dv) / eps for e in np.eye(3)], 1))
    near = np.abs(dv) <= maxd
    dots = np.einsum("ij,ij->i", g, m.normals)
    if side is None:
        side = "outward" if not near.any() or np.median(dots[near]) >= 0 else "inward"
    if side == "inward":
        dv, dots = -dv, -dots
    if facing_deg is not None:
        dv = np.where(dots >= math.cos(math.radians(facing_deg)), dv, np.nan)
    dv = np.where(near, dv, np.nan)
    _state(d)["devmap"] = {"mesh": m.id, "source": "element", "element": el.get("name", el["kind"]), "d": dv, "T": T, "max_distance": maxd,
                           "range": 3 * T, "side": side}
    return {"element": el.get("name", el["kind"]), "kind": el["kind"], "side": side, "facingDeg": facing_deg, "stats": _map_stats(dv, T, maxd)}


def _raycast(V, F, O, D, tmax, cos_dev, eps):
    """First hit along each ray (inf: none within tmax) on triangles facing the ray within the normal-deviation limit, by marching the
    rays through a grid of the triangles."""
    A0 = V[F[:, 0]]
    E1, E2 = V[F[:, 1]] - A0, V[F[:, 2]] - A0
    Nt = _unit_rows(np.cross(E1, E2))
    edge = float(np.median(np.linalg.norm(E1, axis=1)))
    h = float(np.clip(max(1.2 * edge, tmax / 400), 0.05, None))
    lo = np.minimum(np.minimum(A0, A0 + E1), A0 + E2) - h / 2
    hi = np.maximum(np.maximum(A0, A0 + E1), A0 + E2) + h / 2
    o = V.min(0) - h
    i0 = np.floor((lo - o) / h).astype(np.int64)
    i1 = np.floor((hi - o) / h).astype(np.int64)
    n = np.floor((V.max(0) + h - o) / h).astype(np.int64) + 2
    cnt = np.prod(i1 - i0 + 1, axis=1)
    tri = np.repeat(np.arange(len(F)), cnt)
    start = np.repeat(np.cumsum(cnt) - cnt, cnt)
    k = np.arange(len(tri)) - start
    ext = (i1 - i0 + 1)[tri]
    ix = i0[tri, 0] + k % ext[:, 0]
    iy = i0[tri, 1] + (k // ext[:, 0]) % ext[:, 1]
    iz = i0[tri, 2] + k // (ext[:, 0] * ext[:, 1])
    key = (ix * n[1] + iy) * n[2] + iz
    order = np.argsort(key, kind="stable")
    gkeys, gtris = key[order], tri[order]
    step = h / 2
    ts = np.arange(0.0, tmax + step, step)
    out = np.full(len(O), np.inf)
    for s in range(0, len(O), 20000):
        oo, dd = O[s:s + 20000], D[s:s + 20000]
        best = np.full(len(oo), np.inf)
        live = np.arange(len(oo))
        for b in range(0, len(ts), 6):
            if not len(live):
                break
            tb = ts[b:b + 6]
            X = oo[live, None, :] + dd[live, None, :] * tb[None, :, None]
            ijk = np.floor((X - o) / h).astype(np.int64)
            inside = np.all((ijk >= 0) & (ijk < n), axis=2)
            kk = (ijk[..., 0] * n[1] + ijk[..., 1]) * n[2] + ijk[..., 2]
            ray = np.repeat(live[:, None], len(tb), 1)
            kk, ray = kk[inside], ray[inside]
            ncell = int(n[0] * n[1] * n[2])
            pr = np.unique(ray * ncell + kk)
            if len(pr):
                pray, pkey = pr // ncell, pr % ncell
                a = np.searchsorted(gkeys, pkey, "left")
                z = np.searchsorted(gkeys, pkey, "right")
                c = z - a
                mm = c > 0
                pray, a, c = pray[mm], a[mm], c[mm]
                if len(pray):
                    rr = np.repeat(pray, c)
                    st = np.repeat(np.cumsum(c) - c, c)
                    tt_ = gtris[np.repeat(a, c) + np.arange(len(rr)) - st]
                    u = np.unique(rr * len(F) + tt_)
                    rr, tt_ = u // len(F), u % len(F)
                    Dd = dd[rr]
                    p = np.cross(Dd, E2[tt_])
                    det = np.einsum("ij,ij->i", E1[tt_], p)
                    okd = np.abs(det) > 1e-14
                    inv = 1.0 / np.where(okd, det, 1)
                    tv = oo[rr] - A0[tt_]
                    uu = np.einsum("ij,ij->i", tv, p) * inv
                    q = np.cross(tv, E1[tt_])
                    vv = np.einsum("ij,ij->i", Dd, q) * inv
                    tt = np.einsum("ij,ij->i", E2[tt_], q) * inv
                    hit = okd & (uu >= 0) & (vv >= 0) & (uu + vv <= 1) & (tt > eps) & (tt <= tmax)
                    hit &= np.abs(np.einsum("ij,ij->i", Nt[tt_], Dd)) >= cos_dev
                    if hit.any():
                        np.minimum.at(best, rr[hit], tt[hit])
            live = live[~(best[live] <= tb[-1] + step - h)]
        out[s:s + 20000] = best
    return out


def thickness_measure(d, mesh=None, method="ray", max_thickness=None, cone_rays=0, cone_angle_deg=15.0, normal_deviation_deg=60.0, limit=None,
                      low=None, high=None, bins=20, vertices=None, picture=False, path=None):
    """Wall thickness at every scan vertex (or `vertices`): 'ray' along the inward normal to the far wall (the shortest of a cone of
    cone_rays at cone_angle_deg), 'sphere' the largest sphere centred halfway along that ray. A far wall turned more than
    normal_deviation_deg from facing the ray is stepped over; no wall within max_thickness (a fifth of the bounding diagonal) =
    unmeasured (NaN). min, max, mean, sigma, p2 / p50 / p95, under limit (%), measured, histogram. picture=True: the scan coloured red
    thin .. blue thick (low..high) as a PNG."""
    m = _Scan(d, mesh)
    diag = float(np.linalg.norm(np.ptp(m.V, axis=0)))
    tmax = float(max_thickness or max(1.0, round(diag / 5)))
    idx = np.arange(len(m.V)) if vertices is None else np.asarray(vertices, int)
    O = m.V[idx]
    Din = -m.normals[idx]
    t0 = time.perf_counter()
    cos_dev = math.cos(math.radians(normal_deviation_deg)) if normal_deviation_deg is not None else 0.0
    eps = 0.05 * m.spacing
    t = _raycast(m.V, m.F, O, Din, tmax, cos_dev, eps)
    if cone_rays:
        a = math.radians(cone_angle_deg)
        U = _unit_rows(np.cross(Din, np.where(np.abs(Din[:, :1]) < 0.9, [[1, 0, 0]], [[0, 1, 0]])))
        W = np.cross(Din, U)
        for k in range(cone_rays):
            ph = 2 * math.pi * k / cone_rays
            Dk = math.cos(a) * Din + math.sin(a) * (math.cos(ph) * U + math.sin(ph) * W)
            t = np.minimum(t, _raycast(m.V, m.F, O, Dk, tmax, cos_dev, eps))
    th = np.where(np.isfinite(t), t, np.nan)
    if method == "sphere":
        ok = np.isfinite(th)
        c = O[ok] + Din[ok] * (th[ok] / 2)[:, None]
        r = np.abs(m.distance(c)[0])
        th2 = th.copy()
        th2[ok] = np.minimum(2 * r, th[ok])
        th = th2
    ok = np.isfinite(th)
    x = th[ok]
    full = np.full(len(m.V), np.nan)
    full[idx] = th
    out = {"method": method, "maxThickness": tmax, "coneRays": cone_rays, "coneAngleDeg": cone_angle_deg, "normalDeviationDeg": normal_deviation_deg,
           "measured": int(ok.sum()), "of": int(len(th)), "ms": int((time.perf_counter() - t0) * 1000)}
    if len(x):
        lo_ = float(low if low is not None else np.round(np.percentile(x, 2), 1))
        hi_ = max(float(high if high is not None else np.round(np.percentile(x, 95), 1)), lo_ + 0.1)
        cnt, edges = np.histogram(x, bins=bins, range=(0, max(hi_ * 1.5, x.max() * 1.0001)))
        out.update({"min": _r(x.min()), "max": _r(x.max()), "mean": _r(x.mean()), "sigma": _r(x.std()), "p2": _r(np.percentile(x, 2)),
                    "p50": _r(np.median(x)), "p95": _r(np.percentile(x, 95)), "low": lo_, "high": hi_,
                    "histogram": {"edges": _r(edges, 3), "counts": cnt.tolist()}})
        if limit is not None:
            out["limit"] = limit
            out["under_limit_pct"] = _r(100.0 * float((x < limit).mean()), 2)
        if picture:
            # Red thin .. blue thick: the jet map turned round, over low..high.
            s = (full - lo_) / (hi_ - lo_) * 2 - 1
            out["picture"] = render_map(d, m, -s, path or os.path.join(OUT_DIR, "%s-thickness-%d.png" % (d.name, int(time.time() * 1000))),
                                        range_mm=1.0)
    _state(d)["thickness"] = {"mesh": m.id, "t": full}
    return out


# ============================================================================ report

def _mpi(m, bs, T):
    """Per feature: the share of its faces' area with scan within 2T behind it: M (>= 80 %) / P (>= 30 %) / I."""
    P, tri, _ = bs.samples(spacing=max(0.5, m.spacing * 2))
    backed = np.abs(m.distance(P)[0]) <= max(2 * T, 3 * m.spacing)
    feat = np.array([bs.made[int(bs.bid[t])][int(bs.fid[t])] for t in tri], object)
    out = {}
    for f in set(feat.tolist()):
        share = float(backed[feat == f].mean())
        out[f] = {"backed_pct": _r(100 * share, 1), "grade": "M" if share >= 0.8 else ("P" if share >= 0.3 else "I")}
    return out


def _esc(s):
    return str(s).replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


def report(d, mesh=None, path=None, tolerance=None, title=None, pictures=True):
    """A reverse-engineering report, filled with the numbers: files, scan, class and T (the plan), datums, parameters, features with M/P/I
    (the share of each feature's faces backed by scan), validation (check with the STEP round trip, both maps, volume, the plan's verdict,
    reviews and trend), notes; the review's numbered pictures and a deviation map embedded. path: .html (self-contained) or .md (pictures
    beside it). {"markdown", "html"?, "path", "pictures"}."""
    T = float(tolerance or default_tolerance(d))
    L = []
    title = title or "%s: reverse-engineering report" % d.name
    L.append("# %s\n" % title)
    try:
        m = _Scan(d, mesh)
    except Exception:
        m = None
    info = d.info()
    tl = info["timeline"]
    L.append("## 1 Files\n")
    for f in tl:
        if f["type"] in ("base_feature", "import"):
            L.append("- imported `%s` (%s)" % (f["name"], f["type"]))
    L.append("- model: design `%s` (%d features), bodies %s" % (d.name, len(tl), ", ".join(b["name"] for b in d.bodies if b.get("kind") != "mesh")))
    L.append("- deviation colour map: jet, range +-%g mm\n" % T)
    L.append("## 2 Scan\n")
    if m is not None:
        lo, hi = m.V.min(0), m.V.max(0)
        L.append("- `%s`: size %s mm, %d vertices, %d triangles, point spacing %.3f mm" % (m.name, " x ".join("%.1f" % v for v in hi - lo), len(m.V),
                                                                                         len(m.F), m.spacing))
        L.append("- %s (%d boundary edges, %d non-manifold)%s" % ("closed" if m.boundary_edges == 0 else "open", m.boundary_edges, m.nonmanifold_edges,
                                                                    ", inside out" if m.inside_out else ""))
    L.append("- artefacts / not modelled / asymmetry: _to fill_\n")
    plan = _plan(d)
    L.append("## 3 Class and tolerance\n")
    if plan:
        L.append("- archetype **%s**, T = +-%g mm, target %s %% of the scan within T" % (plan.get("archetype"), (plan.get("target") or {}).get("tolerance", T),
                                                                                          (plan.get("target") or {}).get("withinT")))
    else:
        L.append("- no plan set; T = +-%g mm" % T)
    L.append("\n## 4 Datums\n")
    rows = [f for f in tl if f["type"] in ("plane", "axis", "point")]
    for f in rows:
        L.append("- %s `%s`" % (f["type"], f["name"]))
    if not rows:
        L.append("- none")
    L.append("\n## 5 Modelling approach\n\n_to fill: sketch planes, first feature, order_\n")
    L.append("## 6 Parameters\n")
    L.append("| name | value | expression | comment |")
    L.append("|---|---|---|---|")
    for p in info.get("parameters", []):
        L.append("| %s | %s | `%s` | %s |" % (p.get("name"), _r(p.get("value"), 4), p.get("expression", p.get("expr", "")), p.get("comment", "")))
    L.append("")
    cp, mpi, bs = None, {}, None
    solids = [b for b in d.bodies if b.get("kind") != "mesh"]
    if m is not None and solids:
        bs = _body_set(d, m.id, None, T)
        cp = compare_core(d, m.id, None, T, patches=12, spots=0, faces=0, features=200, _m=m, _bs=bs)
        try:
            mpi = _mpi(m, bs, T)
        except Exception:
            mpi = {}
    L.append("## 7 Features\n")
    L.append("| # | feature | type | status | scan within T | backed | M/P/I |")
    L.append("|---|---|---|---|---|---|---|")
    bf = {r["feature"]: r for r in (cp or {}).get("by_feature", [])}
    for i, f in enumerate(tl):
        b = bf.get(f["name"])
        g = mpi.get(f["name"])
        L.append("| %d | %s | %s | %s | %s | %s | %s |" % (i, f["name"], f["type"], f["status"], "%s %%" % b["within"] if b else "",
                                                          "%s %%" % g["backed_pct"] if g else "", g["grade"] if g else ""))
    L.append("\nM measured, P partly supported, I inferred (the share of the feature's faces with scan within 2T behind them: >= 80 %, >= 30 %, "
             "less).\n")
    L.append("## 8 Assumptions and limitations\n")
    if plan:
        for r in plan.get("regions", []):
            if r.get("skip"):
                L.append("- region %s skipped: %s" % (r.get("name"), r["skip"]))
            if r.get("inferred"):
                L.append("- region %s inferred (no scan)" % r.get("name"))
    for nt in _notes(d):
        L.append("- note %d (%s, %s): %s%s" % (nt["id"], nt["by"], "done" if nt["done"] else "open", nt["text"], (" -> " + nt["reply"]) if nt.get("reply") else ""))
    L.append("- _to fill_\n")
    L.append("## 9 Validation\n")
    for b in solids:
        try:
            ck = body_check(d, b["name"], round_trip=True)
            L.append("- body %s: closed %s, %d solid(s), volume %.1f mm3, STEP round trip %s%s" % (
                b["name"], ck["closed"], ck["solids"], ck["volume"] or 0, "ok" if ck["readBack"]["ok"] else "NOT ok",
                ("; problems: " + ", ".join(ck["problems"])) if ck["problems"] else ""))
        except Exception as ex:
            L.append("- body %s: check failed (%s)" % (b["name"], ex))
    pics = []
    if cp:
        L.append("- scan -> model at T=+-%g: %s %% within T (read + far), rms %s, mean %s, p95 %s, coverage %s %%; far inside %d, outside %d" % (
            T, cp["withinT"], cp.get("rms"), cp.get("mean"), cp.get("p95"), cp["share"], cp["far"]["inside"], cp["far"]["outside"]))
        try:
            cd = compare_in_deviation(d, m.id, tolerance=T)
            o = cd["onReference"]
            L.append("- model -> scan: %s %% backed by scan, %s %% within T, no scan %s %%" % (o["backedPct"], o["withinTolerancePct"], o["noScanPct"]))
        except Exception as ex:
            L.append("- model -> scan: not read (%s)" % ex)
        for p in cp["patches"]:
            L.append("  - patch %s %s mm2 depth %s at %s on face %s (%s): cause _a-d_" % (p["kind"], p["area"], p["depth"], p["center"], p["face"],
                                                                                        p["made_by"]))
    vc = _state(d).get("volume")
    if vc:
        L.append("- volume: excess %s mm3, missing %s mm3, unsure %s mm3 (cell %s)%s" % (vc["excess"], vc["missing"], vc["unsure"], vc["cell"],
                                                                                    "" if vc.get("version") == _version(d) else " - before the last change"))
    hist = _state(d).get("reviews", [])
    if hist:
        L.append("- reviews: %d; withinT %s -> %s %%, volume error %s -> %s mm3" % (len(hist), hist[0]["withinT"], hist[-1]["withinT"],
                                                                                  _r(hist[0]["excess"] + hist[0]["missing"], 1),
                                                                                  _r(hist[-1]["excess"] + hist[-1]["missing"], 1)))
    if plan and cp:
        v = _plan_verdict(d, {"withinT": cp["withinT"], "T": T, "feature_patches": cp["feature_patches"]})
        L.append("- plan: %s" % ("met" if v.get("met") else v.get("next", "not done")))
    if pictures and m is not None and solids:
        base = os.path.splitext(path)[0] if path else os.path.join(OUT_DIR, "%s-report" % d.name)
        try:
            rv = body_review(d, m.id, tolerance=T, path=base + "-review.png")
            pics = [(p, "review, %s" % v) for p, v in zip(rv["picture"]["paths"], rv["picture"]["views"])] if rv.get("picture") else []
            L.append("- this review: %s %% within T; places: %s" % (rv["score"]["withinT"], "; ".join(
                "%d %s %.3g mm3 at %s (%s)" % (p["n"], p["kind"], p["mm3"] or 0, p["at"], p.get("made_by")) for p in rv["places"]) or "none"))
        except Exception as ex:
            L.append("- pictures: not drawn (%s)" % ex)
    L.append("\n## 10 Revision log\n\n- _to fill_\n")
    md = "\n".join(L)
    out = {"markdown": md, "path": path, "pictures": [p for p, _ in pics]}
    if pics:
        md_pics = "\n## Pictures\n\n" + "\n".join("![%s](%s)" % (cap, os.path.basename(p)) for p, cap in pics) + "\n"
    else:
        md_pics = ""
    if path and path.lower().endswith((".html", ".htm")):
        html = ["<!doctype html><html><head><meta charset='utf-8'><title>%s</title><style>body{font-family:sans-serif;max-width:1000px;margin:2em auto;"
                "padding:0 16px;color:#222}table{border-collapse:collapse}td,th{border:1px solid #ccc;padding:3px 8px}img{max-width:100%%}"
                "code{background:#f3f3f3}</style></head><body>" % _esc(title)]
        in_table = False
        for line in L:
            if line.startswith("|"):
                cells = [c.strip() for c in line.strip("|").split("|")]
                if set("".join(cells)) <= set("-"):
                    continue
                if not in_table:
                    html.append("<table>")
                    in_table = True
                html.append("<tr>%s</tr>" % "".join("<td>%s</td>" % _esc(c).replace("`", "") for c in cells))
                continue
            if in_table:
                html.append("</table>")
                in_table = False
            if line.startswith("# "):
                html.append("<h1>%s</h1>" % _esc(line[2:]))
            elif line.startswith("## "):
                html.append("<h2>%s</h2>" % _esc(line[3:].strip()))
            elif line.strip().startswith("- "):
                html.append("<p style='margin:2px 0 2px %dpx'>&bull; %s</p>" % (24 if line.startswith("  ") else 8, _esc(line.strip()[2:]).replace("`", "")))
            elif line.strip():
                html.append("<p>%s</p>" % _esc(line).replace("`", ""))
        if in_table:
            html.append("</table>")
        if pics:
            html.append("<h2>Pictures</h2>")
            for p, cap in pics:
                with open(p, "rb") as fh:
                    html.append("<figure><img src='data:image/png;base64,%s'><figcaption>%s</figcaption></figure>" % (base64.b64encode(fh.read()).decode(),
                                                                                                                        _esc(cap)))
        html.append("</body></html>")
        out["html"] = "\n".join(html)
        with open(path, "w", encoding="utf-8") as fh:
            fh.write(out["html"])
    elif path:
        with open(path, "w", encoding="utf-8") as fh:
            fh.write(md + md_pics)
        for p, _ in pics:
            dest = os.path.join(os.path.dirname(os.path.abspath(path)), os.path.basename(p))
            if os.path.abspath(p) != dest:
                with open(p, "rb") as a, open(dest, "wb") as b:
                    b.write(a.read())
    return out


# ============================================================================ mesh cleanup: the edited copy

def _edge_table(F):
    H = np.c_[F[:, [0, 1]], F[:, [1, 2]], F[:, [2, 0]]].reshape(-1, 2)
    Hs = np.sort(H, axis=1)
    E, inv, cnt = np.unique(Hs, axis=0, return_inverse=True, return_counts=True)
    return E, cnt, inv.ravel()


def _components(F, nV):
    """A label per face of its connected piece (sharing vertices)."""
    if len(F) == 0:
        return 0, np.zeros(0, np.int64)
    lab = _union(nV, np.r_[F[:, 0], F[:, 1]], np.r_[F[:, 1], F[:, 2]])
    u, flab = np.unique(lab[F[:, 0]], return_inverse=True)
    return len(u), flab.ravel()


def _compact(V, F):
    used = np.zeros(len(V), bool)
    used[F.ravel()] = True
    remap = np.cumsum(used) - 1
    return V[used], (remap[F] if len(F) else F.reshape(0, 3)).astype(np.int64)


def _boundary_loops(F):
    """Open rims: vertex index arrays following the boundary half-edges (a pinched rim split at the pinch)."""
    H = np.c_[F[:, [0, 1]], F[:, [1, 2]], F[:, [2, 0]]].reshape(-1, 2)
    if not len(H):
        return []
    _, cnt, inv = _edge_table(F)
    nxt = {}
    for a, b in H[cnt[inv] == 1].tolist():
        nxt.setdefault(a, []).append(b)
    loops = []
    while nxt:
        start = next(iter(nxt))
        loop = [start]
        cur = start
        while True:
            outs = nxt.get(cur)
            if not outs:
                break
            b = outs.pop()
            if not outs:
                del nxt[cur]
            if b == start:
                break
            if b in loop:
                k = loop.index(b)
                if len(loop[k:]) >= 3:
                    loops.append(loop[k:])
                loop = loop[:k + 1]
                cur = b
                continue
            loop.append(b)
            cur = b
        if len(loop) >= 3:
            loops.append(loop)
    return [np.array(x, np.int64) for x in loops]


def _span(P, cap=600):
    P = np.asarray(P, float)
    if len(P) > cap:
        P = P[np.linspace(0, len(P) - 1, cap).astype(int)]
    if len(P) < 2:
        return 0.0
    return float(np.sqrt(((P[:, None, :] - P[None, :, :]) ** 2).sum(-1)).max())


def _summary(V, F):
    _, cnt, _ = _edge_table(F) if len(F) else (None, np.zeros(0), None)
    closed = bool(len(F) and (cnt == 2).all())
    out = {"vertices": int(len(V)), "triangles": int(len(F)), "bounds": [_r(V.min(0)), _r(V.max(0))] if len(V) else None, "closed": closed,
           "open_edges": int((cnt == 1).sum()), "nonmanifold_edges": int((cnt > 2).sum())}
    if closed:
        out["volume_mm3"] = round(_volume(V, F), 2)
    return out


def _islands(V, F):
    nc, lab = _components(F, len(V))
    out = []
    for c in range(nc):
        P = V[np.unique(F[lab == c])]
        lo, hi = P.min(0), P.max(0)
        out.append({"piece": c, "triangles": int((lab == c).sum()), "size": round(float(np.linalg.norm(hi - lo)), 3), "middle": _r((lo + hi) / 2)})
    return out, lab


def _rims(V, F):
    rims = []
    for loop in _boundary_loops(F):
        P = V[loop]
        rims.append({"loop": loop, "edges": int(len(loop)), "size": round(_span(P), 3),
                     "length": round(float(np.linalg.norm(np.roll(P, -1, 0) - P, axis=1).sum()), 3), "middle": _r(P.mean(0))})
    return rims


def _part_size(V):
    return float(np.linalg.norm(V.max(0) - V.min(0))) if len(V) else 0.0


def _scan_body(d, mesh):
    """The scan's body (the one the edits copy), whichever of it or its edited copy was named."""
    sid = _scan_id(d, mesh)
    name = _body_name(d, sid)
    if name.endswith("_edited"):
        try:
            return _body_id(d, name[:-len("_edited")])
        except KeyError:
            pass
    return sid


def _edited_id(d, scan_id):
    try:
        return _body_id(d, _body_name(d, scan_id) + "_edited")
    except KeyError:
        return None


def _working(d, mesh):
    """(scan id, edited copy id or None, V, F) the tools work on: the edited copy if there's one, else the scan."""
    from .scan import arrays
    sid = _scan_body(d, mesh)
    eid = _edited_id(d, sid)
    V, F = arrays(d, eid or sid)
    return sid, eid, np.asarray(V, float), np.asarray(F, np.int64)


def _edit_name(d, sid, what):
    base = _body_name(d, sid)
    n = sum(1 for f in d.info()["timeline"] if f["name"].startswith(base + " edit ")) + 1
    return "%s edit %d: %s" % (base, n, what)


def _ensure_copy(d, sid):
    """The edited copy's id, made as a Move/Copy of the scan if there's none yet."""
    eid = _edited_id(d, sid)
    if eid is not None:
        return eid
    before = {b["id"] for b in d.bodies}
    d.move_body(_edit_name(d, sid, "copy"), [sid], copy=True)
    new = [b for b in d.bodies if b["id"] not in before]
    if not new:
        raise OpError("couldn't copy the scan for editing")
    d.rename_body(new[0]["id"], _body_name(d, sid) + "_edited")
    return new[0]["id"]


def _write_stl(path, V, F):
    T = np.asarray(V, np.float64)[F].astype(np.float32)
    rec = np.zeros(len(F), dtype=[("n", "<f4", 3), ("v", "<f4", (3, 3)), ("a", "<u2")])
    rec["n"], rec["v"] = _face_normals(V, F).astype(np.float32), T
    with open(path, "wb") as fh:
        fh.write(b"cleancad mesh edit".ljust(80, b" "))
        fh.write(np.uint32(len(F)).tobytes())
        fh.write(rec.tobytes())


def _commit(d, mesh, V, F, what, edit):
    """(V, F) as the edited copy: a mesh base feature in its place, the old copy Removed; one undo step."""
    sid, eid, _, _ = _working(d, mesh)
    fd, path = tempfile.mkstemp(suffix=".stl")
    os.close(fd)
    try:
        _write_stl(path, np.asarray(V, float), np.asarray(F, np.int64))
        with d.transaction("Mesh edit: " + what):
            name = _edit_name(d, sid, what)
            before = {b["id"] for b in d.bodies}
            d.import_file(path, name=name)
            new = [b for b in d.bodies if b["id"] not in before]
            if eid is not None:
                d.remove(name + " (old copy)", bodies=[eid])
            d.rename_body(new[0]["id"], _body_name(d, sid) + "_edited")
    finally:
        try:
            os.remove(path)
        except OSError:
            pass
    return _answer(d, sid, dict(edit, what=what, feature=name))


def _native_edit(d, mesh, what, fn, edit=None):
    """A CleanCAD mesh feature on the edited copy (made first if need be); one undo step."""
    sid = _scan_body(d, mesh)
    with d.transaction("Mesh edit: " + what):
        eid = _ensure_copy(d, sid)
        name = _edit_name(d, sid, what)
        fn(name, eid)
    st = next((f for f in d.info()["timeline"] if f["name"] == name), None)
    out = _answer(d, sid, dict(edit or {}, what=what, feature=name))
    if st and st["status"] in ("error", "warning"):
        out["messages"] = st["messages"]
    return out


def _deviation_of_copy(d, sid):
    """The edited copy against the scan: how far its points are from it (max, rms, p99, mean signed) and the share of its area with no scan
    under it (what an edit added)."""
    eid = _edited_id(d, sid)
    if eid is None:
        return None
    s = _Scan(d, sid)
    from .scan import arrays
    V, F = arrays(d, eid)
    V, F = np.asarray(V, float), np.asarray(F, np.int64)
    dv = s.distance(V)[0]
    a = np.abs(dv)
    added = a > max(3 * s.spacing, 1e-3)
    A = _areas(V, F)
    new = added[F].all(1)
    return {"max": _r(a.max(), 4), "rms": _r(float(np.sqrt((dv ** 2).mean())), 4), "p99": _r(float(np.percentile(a, 99)), 4),
            "mean_signed": _r(float(dv.mean()), 4), "added_area_share": _r(float(A[new].sum() / max(A.sum(), 1e-300)), 4)}


def _answer(d, sid, edit, deviation=True):
    from .scan import arrays
    eid = _edited_id(d, sid)
    V, F = arrays(d, eid or sid)
    out = {"edit": edit, "mesh": _summary(np.asarray(V, float), np.asarray(F, np.int64)), "edited": _body_name(d, eid) if eid else None}
    if deviation and eid:
        out["deviation"] = _deviation_of_copy(d, sid)
    return out


def _edits_pending(d, sid):
    base = _body_name(d, sid) + " edit "
    return [f["name"][len(base):] for f in d.info()["timeline"] if f["name"].startswith(base) and f["status"] != "rolled back"]


def _plane_of(d, plane, offset=0.0):
    axes = {"XY": (0, 0, 1), "YZ": (1, 0, 0), "XZ": (0, 1, 0), "ZX": (0, 1, 0)}
    if isinstance(plane, str) and plane.upper() in axes:
        n = np.array(axes[plane.upper()], float)
        return n * float(offset), n
    if isinstance(plane, dict) and ("normal" in plane or "axis" in plane):
        n = _unit(plane.get("normal") or plane.get("axis"))
        return np.asarray(plane.get("center", plane.get("origin", (0, 0, 0))), float) + n * float(offset), n
    if isinstance(plane, (tuple, list)) and len(plane) == 2:
        n = _unit(plane[1])
        return np.asarray(plane[0], float) + n * float(offset), n
    raise ValueError("plane: XY, YZ, XZ, (origin, normal) or {'origin', 'normal'}")


def _marks(d):
    return _state(d).setdefault("marks", {})


def _select(d, mesh, V, F, region):
    """A vertex mask of the working mesh: "marked", or a dict with one of box / sphere / near (+radius) / vertices / plane (+offset, keep
    plus | minus), narrowed by facing=[nx, ny, nz] (+angle_deg=30). None: all of it."""
    if region is None:
        return None
    if isinstance(region, str):
        if region != "marked":
            raise ValueError("region: 'marked' or a dict (box / sphere / near / vertices / plane)")
        mk = _marks(d).get(_scan_body(d, mesh))
        m = np.zeros(len(V), bool)
        if mk and mk["count"] == len(V):
            m[mk["idx"]] = True
        return m
    r = dict(region)
    facing = r.pop("facing", None)
    ang = float(r.pop("angle_deg", 30.0))
    radius = r.pop("radius", None)
    if "box" in r:
        lo, hi = _box(r.pop("box"))
        lo, hi = np.minimum(lo, hi), np.maximum(lo, hi)
        m = ((V >= lo) & (V <= hi)).all(1)
    elif "sphere" in r:
        s = r.pop("sphere")
        m = np.linalg.norm(V - np.asarray(s["center"], float), axis=1) <= float(s["radius"])
    elif "near" in r:
        p = np.asarray(r.pop("near"), float)
        m = np.linalg.norm(V - p, axis=1) <= float(radius if radius is not None else 0.03 * _part_size(V))
    elif "vertices" in r:
        idx = np.asarray(r.pop("vertices"), np.int64)
        m = np.zeros(len(V), bool)
        m[idx[(idx >= 0) & (idx < len(V))]] = True
    elif "plane" in r:
        o, n = _plane_of(d, r.pop("plane"), r.pop("offset", 0.0))
        s = (V - o) @ n
        m = s >= 0 if r.pop("keep", "plus") == "plus" else s <= 0
    else:
        raise ValueError("region needs one of box, sphere, near, vertices, plane")
    if r:
        raise ValueError("unknown region keys: %s" % ", ".join(r))
    if facing is not None:
        m &= _vertex_normals(V, F) @ _unit(facing) >= math.cos(math.radians(ang))
    return m


def mesh_inspect(d, mesh, piece_size=None, hole_size=None, deviation=False, list_max=12):
    """The mesh the tools work on (the edited copy, else the scan) in figures: vertices, triangles, bounds, closed (open / non-manifold
    edges), winding, volume; its pieces and the islands among them smaller across than piece_size (a hundredth of the part); its open
    rims and the holes among them smaller across than hole_size (a twentieth), each with its middle (mesh_fill_holes(at=)) and size;
    the edits waiting on the copy. deviation=True also measures the copy against the scan."""
    sid, eid, V, F = _working(d, mesh)
    diag = _part_size(V)
    piece_size = diag / 100 if piece_size is None else float(piece_size)
    hole_size = diag / 20 if hole_size is None else float(hole_size)
    out = {"working_on": "edited copy" if eid else "scan", **_summary(V, F)}
    H = np.c_[F[:, [0, 1]], F[:, [1, 2]], F[:, [2, 0]]].reshape(-1, 2)
    out["winding_consistent"] = bool((np.unique(H, axis=0, return_counts=True)[1] == 1).all()) if len(H) else True
    if out.get("volume_mm3", 0) < 0:
        out["inside_out"] = True
    pcs, _ = _islands(V, F)
    isl = [p for p in pcs if p["size"] < piece_size]
    kept = [p for p in pcs if p["size"] >= piece_size]
    out.update(pieces=len(pcs), piece_size=round(piece_size, 3), islands=len(isl), island_list=sorted(isl, key=lambda p: -p["size"])[:list_max])
    if kept:
        out["smallest_piece_kept"] = min(p["size"] for p in kept)
    rims = _rims(V, F)
    out.update(rims=len(rims), hole_size=round(hole_size, 3), holes=sum(r["size"] < hole_size for r in rims),
               rim_list=[dict({k: v for k, v in r.items() if k != "loop"}, hole=r["size"] < hole_size) for r in sorted(rims, key=lambda r: r["size"])][:list_max])
    if deviation:
        out["deviation"] = _deviation_of_copy(d, sid)
    out["edits_pending"] = _edits_pending(d, sid)
    return out


def mesh_mark(d, mesh, region, add=False, show=True):
    """Marks a region of the mesh the tools work on (replacing what's marked, or add=True) for a tool's region="marked": delete, flip,
    smooth, offset. The marked points are called out in the window. {"marked", "bounds"}."""
    sid, eid, V, F = _working(d, mesh)
    idx = np.flatnonzero(_select(d, mesh, V, F, region))
    old = _marks(d).get(sid)
    if add and old and old["count"] == len(V):
        idx = np.union1d(old["idx"], idx)
    _marks(d)[sid] = {"idx": idx, "count": len(V)}
    out = {"marked": int(len(idx)), "on": _body_name(d, eid or sid)}
    if len(idx):
        out["bounds"] = [_r(V[idx].min(0)), _r(V[idx].max(0))]
        if show:
            try:
                from . import view as _view
                _view.annotate(d, V[idx].mean(0), "marked: %d" % len(idx), "#f08c00")
            except Exception:
                pass
    return out


def mesh_delete_marked(d, mesh, region="marked"):
    """Deletes the surface a region holds (a clamp, a fixture, a patch of table): a triangle goes when all three corners are in it. The hole
    stays open (mesh_fill_holes). Edits the copy."""
    sid, eid, V, F = _working(d, mesh)
    m = _select(d, mesh, V, F, region)
    if m is None:
        raise ValueError("give a region")
    gone = m[F].all(1)
    if not gone.any():
        return {"edit": None, "message": "no triangle has all three corners in the region", "region_vertices": int(m.sum())}
    V2, F2 = _compact(V, F[~gone])
    out = _commit(d, mesh, V2, F2, "delete marked", {"triangles_removed": int(gone.sum()), "vertices_removed": int(len(V) - len(V2))})
    if region == "marked":
        _marks(d).pop(sid, None)
    return out


def mesh_remove_islands(d, mesh, size=None):
    """Deletes every connected piece smaller across (its bounding box diagonal) than size (a hundredth of the part): specks, a patch of
    turntable; every larger piece stays. Edits the copy."""
    sid, eid, V, F = _working(d, mesh)
    size = _part_size(V) / 100 if size is None else float(size)
    pcs, lab = _islands(V, F)
    isl = [p["piece"] for p in pcs if p["size"] < size]
    kept = [p for p in pcs if p["size"] >= size]
    if not isl:
        return {"edit": None, "message": "no island smaller than %.3g mm" % size, "pieces": len(pcs)}
    gone = np.isin(lab, isl)
    V2, F2 = _compact(V, F[~gone])
    return _commit(d, mesh, V2, F2, "remove islands < %.3g mm" % size, {"islands": len(isl), "triangles_removed": int(gone.sum()),
                                                                       "largest_island": max(p["size"] for p in pcs if p["size"] < size),
                                                                       "smallest_kept": min(p["size"] for p in kept) if kept else None})


def mesh_flip_normals(d, mesh, region=None, orient=False):
    """Turns triangles over: every one, or with region those with all three corners in it. orient=True instead winds every piece
    consistently and turns closed pieces outward (Mesh > Repair's orient, a feature). Nothing moves. Edits the copy."""
    if orient:
        return _native_edit(d, mesh, "orient normals", lambda name, eid: d.mesh_repair(name, bodies=[eid], fill_holes=False, orient=True))
    sid, eid, V, F = _working(d, mesh)
    m = _select(d, mesh, V, F, region)
    sel = np.ones(len(F), bool) if m is None else m[F].all(1)
    F2 = F.copy()
    F2[sel] = F2[sel][:, ::-1]
    return _commit(d, mesh, V, F2, "flip normals" + (" (region)" if m is not None else ""), {"triangles_flipped": int(sel.sum())})


def mesh_cut_preview(d, mesh, plane="XY", offset=0.0, keep="plus"):
    """What mesh_cut would do, without cutting: the triangles on each side, the length of the cut and its loops' sizes."""
    sid, eid, V, F = _working(d, mesh)
    o, n = _plane_of(d, plane, offset)
    s = (V - o) @ n
    S = s[F]
    plus, minus = (S >= 0).all(1), (S <= 0).all(1)
    segs = _tri_section(V, F, o, n)
    out = {"plane": {"origin": _r(o), "normal": _r(n)}, "triangles_plus": int(plus.sum()), "triangles_minus": int(minus.sum()),
           "crossing": int((~plus & ~minus).sum()), "cut_length": _r(float(np.linalg.norm(segs[:, 1] - segs[:, 0], axis=1).sum()) if len(segs) else 0, 3),
           "keep": keep}
    try:
        sec = json.loads(d._doc.mesh_section(eid or sid, json.dumps({"plane": plane if isinstance(plane, str) else "XY", "offset": float(offset)})))
        out["loops"] = [{"points": len(lp), "closed": bool(c)} for lp, c in zip(sec["loops"], sec["closed"])] if isinstance(plane, str) else None
    except Exception:
        pass
    return out


def mesh_cut(d, mesh, plane="XY", offset=0.0, keep="plus", cap=True):
    """Cuts the mesh with a plane and takes one side off (the table it stood on, a flat bottom), capped flat: Mesh > Plane Cut, a feature
    on the edited copy. keep: 'plus' (the side the plane's normal points to) or 'minus'."""
    return _native_edit(d, mesh, "cut %s %+g" % (plane if isinstance(plane, str) else "plane", float(offset)),
                        lambda name, eid: d.mesh_plane_cut(name, plane, bodies=[eid], offset=offset, mode="trim", flip=keep != "plus", cap=cap))


def _halfedge_face(F):
    H = np.c_[F[:, [0, 1]], F[:, [1, 2]], F[:, [2, 0]]].reshape(-1, 2)
    return {(int(a), int(b)): i // 3 for i, (a, b) in enumerate(H.tolist())}


def _min_triangulation(P, rim_normals, max_dp=300):
    """Closes a polygon with the triangles that bend least (smallest largest dihedral, then area: Liepa 2003). None past max_dp points."""
    n = len(P)
    if n == 3:
        return np.array([[0, 1, 2]])
    if n > max_dp:
        return None
    ANG = np.full((n, n), np.inf)
    AR = np.full((n, n), np.inf)
    O = -np.ones((n, n), np.int64)
    NRM = np.zeros((n, n, 3))
    for i in range(n - 1):
        ANG[i, i + 1] = AR[i, i + 1] = 0.0
        NRM[i, i + 1] = rim_normals[i]
    last_n = rim_normals[n - 1]
    for gap in range(2, n):
        for i in range(0, n - gap):
            j = i + gap
            m = np.arange(i + 1, j)
            A, B, C = P[i], P[m], P[j]
            cr = np.cross(B - A, C - A)
            ar = 0.5 * np.linalg.norm(cr, axis=1)
            nn = cr / np.maximum(2 * ar, 1e-300)[:, None]
            ang = np.maximum(np.arccos(np.clip((nn * NRM[i, m]).sum(1), -1, 1)), np.arccos(np.clip((nn * NRM[m, j]).sum(1), -1, 1)))
            if i == 0 and j == n - 1:
                ang = np.maximum(ang, np.arccos(np.clip(nn @ last_n, -1, 1)))
            ang = np.maximum(ang, np.maximum(ANG[i, m], ANG[m, j]))
            area = ar + AR[i, m] + AR[m, j]
            k = int(np.argmin(np.round(ang, 3) * 1e9 + area))
            ANG[i, j], AR[i, j], O[i, j] = ang[k], area[k], m[k]
            NRM[i, j] = nn[k]
    T, stack = [], [(0, n - 1)]
    while stack:
        i, j = stack.pop()
        if j - i < 2:
            continue
        m = O[i, j]
        T.append((i, m, j))
        stack += [(i, m), (m, j)]
    return np.array(T, np.int64)


def _refine_patch(V, T, sigma, alpha=math.sqrt(2), max_iter=8):
    """Liepa's refinement: a patch triangle much larger than the scan's round the rim split at its middle, until it's as dense."""
    T = [tuple(t) for t in T]
    for _ in range(max_iter):
        split = False
        newT = []
        for (a, b, c) in T:
            pa, pb, pc = (np.asarray(V[k]) for k in (a, b, c))
            ctr = (pa + pb + pc) / 3
            sc = (sigma[a] + sigma[b] + sigma[c]) / 3
            if all(alpha * np.linalg.norm(ctr - p) > max(sc, sigma[k]) for k, p in ((a, pa), (b, pb), (c, pc))):
                V.append(ctr)
                sigma.append(sc)
                k = len(V) - 1
                newT += [(a, b, k), (b, c, k), (c, a, k)]
                split = True
            else:
                newT.append((a, b, c))
        T = newT
        if not split:
            break
    return T


def _fair(V, F, unknown, order=2, rounds=400):
    """The unknown points moved to make the patch fair: order 1 a membrane (each the mean of its neighbours), 2 thin plate (umbrella of the
    umbrella), by relaxation on the patch and three rings round it."""
    U = np.asarray(unknown, np.int64)
    if not len(U):
        return V
    V = V.copy()
    E = np.r_[F[:, [0, 1]], F[:, [1, 2]], F[:, [2, 0]]]
    E = np.unique(np.sort(E, axis=1), axis=0)
    a, b = np.r_[E[:, 0], E[:, 1]], np.r_[E[:, 1], E[:, 0]]
    deg = np.bincount(a, minlength=len(V)).astype(float)
    free = np.zeros(len(V), bool)
    free[U] = True

    def lap(X):
        S = np.zeros_like(X)
        np.add.at(S, a, X[b])
        return S / np.maximum(deg, 1)[:, None] - X
    for _ in range(rounds):
        L = lap(V)
        if order == 2:
            L = -lap(L)
        step = 0.5 * L if order == 1 else 0.12 * L
        V[free] += step[free]
    return V


def mesh_fill_holes(d, mesh, size=None, at=None, patch="curved"):
    """Closes the holes smaller across (their longest span) than size (a twentieth of the part), or with at=(x, y, z) the rim nearest that
    point. patch='curved': least-bending triangulation of the rim (Liepa), refined to the density round it, faired to continue the surface's
    bending; 'flat': the tightest patch. patch='all': every hole, flat, by Mesh > Repair (a feature). The scan's own points don't move.
    Edits the copy; says whether it's now closed."""
    if patch == "all":
        out = _native_edit(d, mesh, "fill all holes", lambda name, eid: d.mesh_repair(name, bodies=[eid], fill_holes=True, orient=False))
        out["closed"] = out["mesh"]["closed"]
        return out
    if patch not in ("curved", "flat"):
        raise ValueError("patch: 'curved', 'flat' or 'all'")
    sid, eid, V, F = _working(d, mesh)
    rims = _rims(V, F)
    if size is not None or at is None:
        size = _part_size(V) / 20 if size is None else float(size)
        cand = [r for r in rims if r["size"] < size]
    else:
        cand = rims
    if at is not None and cand:
        cand = [min(cand, key=lambda r: np.linalg.norm(np.asarray(r["middle"]) - np.asarray(at, float)))]
    if not cand:
        return {"edit": None, "message": "no hole to fill", "rims": len(rims)}
    hef = _halfedge_face(F)
    fnorm = _face_normals(V, F)
    Vn, Fn, U = [V], [F], []
    nV = len(V)
    filled = []
    for r in cand:
        L = r["loop"][::-1]
        P = V[L]
        n = len(L)
        rimN = np.zeros((n, 3))
        for i in range(n):
            f = hef.get((int(L[(i + 1) % n]), int(L[i])))
            rimN[i] = fnorm[f] if f is not None else 0
        T = _min_triangulation(P, rimN)
        Vl = [p for p in P]
        if T is None:
            Vl.append(P.mean(0))
            T = np.array([(i, (i + 1) % n, n) for i in range(n)], np.int64)
        sig = []
        for k in L:
            nb = np.unique(F[(F == k).any(1)])
            nb = nb[nb != k]
            sig.append(float(np.linalg.norm(V[nb] - V[k], axis=1).mean()) if len(nb) else 1.0)
        sig += [float(np.mean(sig))] * (len(Vl) - n)
        T = _refine_patch(Vl, T.tolist(), sig)
        newP = np.array(Vl[n:]).reshape(-1, 3)
        gid = np.r_[L, nV + np.arange(len(newP))]
        Fn.append(gid[np.asarray(T, np.int64)])
        U.extend(range(nV, nV + len(newP)))
        nV += len(newP)
        Vn.append(newP)
        filled.append({"middle": r["middle"], "size": r["size"], "patch_triangles": len(T)})
    V2, F2 = np.concatenate(Vn), np.concatenate(Fn)
    if U:
        V2 = _fair(V2, F2, U, order=2 if patch == "curved" else 1)
    out = _commit(d, mesh, V2, F2, "fill %d hole%s (%s)" % (len(filled), "s" * (len(filled) != 1), patch), {"holes": filled})
    out["closed"] = out["mesh"]["closed"]
    return out


def _neighbors(S, P, r, k):
    """For each of P, up to k points of S within r, nearest first: (dist (n, k) inf-padded, index (n, k))."""
    cell = np.floor(S / r).astype(np.int64)
    lo = cell.min(0) - 1
    dims = cell.max(0) - lo + 2
    code = ((cell[:, 0] - lo[0]) * dims[1] + (cell[:, 1] - lo[1])) * dims[2] + (cell[:, 2] - lo[2])
    order = np.argsort(code, kind="stable")
    sc = code[order]
    offs = np.array([(x, y, z) for x in (-1, 0, 1) for y in (-1, 0, 1) for z in (-1, 0, 1)])
    D = np.full((len(P), k), np.inf)
    I = np.zeros((len(P), k), np.int64)
    for s0 in range(0, len(P), 2000):
        Pq = P[s0:s0 + 2000]
        qc = np.floor(Pq / r).astype(np.int64)
        cand_rows, cand_idx = [], []
        for o in offs:
            c = qc + o - lo
            ok = np.all((c >= 0) & (c < dims), axis=1)
            cc = (c[:, 0] * dims[1] + c[:, 1]) * dims[2] + c[:, 2]
            a = np.searchsorted(sc, cc, "left")
            z = np.searchsorted(sc, cc, "right")
            cnt = np.where(ok, z - a, 0)
            rows = np.repeat(np.arange(len(Pq)), cnt)
            st = np.repeat(np.cumsum(cnt) - cnt, cnt)
            idx = order[np.repeat(a, cnt) + np.arange(len(rows)) - st]
            cand_rows.append(rows)
            cand_idx.append(idx)
        rows = np.concatenate(cand_rows)
        idx = np.concatenate(cand_idx)
        dist = np.linalg.norm(S[idx] - Pq[rows], axis=1)
        keep = dist <= r
        rows, idx, dist = rows[keep], idx[keep], dist[keep]
        o2 = np.lexsort((dist, rows))
        rows, idx, dist = rows[o2], idx[o2], dist[o2]
        first = np.searchsorted(rows, np.arange(len(Pq)))
        rank = np.arange(len(rows)) - first[rows]
        sel = rank < k
        D[s0 + rows[sel], rank[sel]] = dist[sel]
        I[s0 + rows[sel], rank[sel]] = idx[sel]
    return D, I


def _mls_heights(V, N, S, SN, size, keep_edges, idx, k=96, min_pts=10):
    r = size / 2
    cos_lim = math.cos(math.radians(30)) if keep_edges else 0.0
    out = np.full(len(idx), np.nan)
    for s0 in range(0, len(idx), 4000):
        ii = idx[s0:s0 + 4000]
        P, n = V[ii], N[ii]
        dist, nb = _neighbors(S, P, r, k)
        valid = np.isfinite(dist)
        valid &= np.einsum("nkj,nj->nk", SN[nb], n) > cos_lim
        a = np.eye(3)[np.argmin(np.abs(n), axis=1)]
        t1 = _unit_rows(a - (a * n).sum(1, keepdims=True) * n)
        t2 = np.cross(n, t1)
        Dd = S[nb] - P[:, None, :]
        x = np.einsum("nkj,nj->nk", Dd, t1) / r
        y = np.einsum("nkj,nj->nk", Dd, t2) / r
        h = np.einsum("nkj,nj->nk", Dd, n)
        w = np.exp(-(np.where(valid, dist, r) / (0.5 * r)) ** 2) * valid
        A = np.stack([np.ones_like(x), x, y, x * x, x * y, y * y], -1)
        Aw = A * w[..., None]
        M = np.einsum("nki,nkj->nij", Aw, A) + 1e-9 * np.eye(6)
        b = np.einsum("nki,nk->ni", Aw, h)
        ok = valid.sum(1) >= min_pts
        if keep_edges:
            cx = (w * x).sum(1) / np.maximum(w.sum(1), 1e-300)
            cy = (w * y).sum(1) / np.maximum(w.sum(1), 1e-300)
            ok &= np.hypot(cx, cy) < 0.35
        if ok.any():
            o = np.full(len(ii), np.nan)
            o[ok] = np.linalg.solve(M[ok], b[ok][..., None])[..., 0][:, 0]
            out[s0:s0 + 4000] = o
    return out


def mesh_smooth(d, mesh, size=None, limit=None, keep_edges=True, region=None, passes=2):
    """Smooths a scan's scatter: each point moved along its normal onto a quadric fitted (moving least squares) to the scan round it over a
    patch `size` across: bumps smaller than that go, faces, bores and fillets larger stay. No point moves further than limit. keep_edges:
    each side of an edge sharper than 30 degrees fitted on its own, the edge strip left as scanned. region: only that surface, fading out
    to its edge. Defaults: size a 125th of the diagonal (at least 2.5 edges), limit a thousandth. Edits the copy."""
    sid, eid, V, F = _working(d, mesh)
    diag = _part_size(V)
    edge = float(np.median(np.linalg.norm(V[F[:, 0]] - V[F[:, 1]], axis=1)))
    size = max(diag / 125, 2.5 * edge) if size is None else float(size)
    limit = diag / 1000 if limit is None else float(limit)
    m = _select(d, mesh, V, F, region)
    move_idx = np.arange(len(V)) if m is None else np.flatnonzero(m)
    if not len(move_idx):
        raise ValueError("the region holds no point")
    fade = np.ones(len(move_idx))
    if m is not None and (~m).any():
        t = np.clip(_nearest_points(V[~m], V[move_idx])[0] / size, 0, 1)
        fade = t * t * (3 - 2 * t)
    N0 = _vertex_normals(V, F)
    S, SN = V, N0
    Vc = V.copy()
    good = np.ones(len(move_idx), bool)
    for _ in range(passes):
        N = _vertex_normals(Vc, F)
        h = _mls_heights(Vc, N, S, SN, size, keep_edges, move_idx)
        good = np.isfinite(h)
        Vn = Vc.copy()
        Vn[move_idx] += (np.where(good, h, 0.0) * fade)[:, None] * N[move_idx]
        Dm = Vn[move_idx] - V[move_idx]
        ln = np.linalg.norm(Dm, axis=1)
        over = ln > limit
        Dm[over] *= (limit / ln[over])[:, None]
        Vn[move_idx] = V[move_idx] + Dm
        Vc = Vn
    moved = np.linalg.norm(Vc - V, axis=1)
    return _commit(d, mesh, Vc, F, "smooth %.3g mm%s" % (size, " (region)" if m is not None else ""),
                   {"size": round(size, 4), "limit": round(limit, 4), "moved_max": _r(moved.max(), 4),
                    "moved_rms": _r(float(np.sqrt((moved[move_idx] ** 2).mean())), 4), "at_limit": int((moved >= limit * 0.999).sum()),
                    "left_as_scanned": int((~good).sum())})


def _smooth_face_normals(V, F, rounds, edge_deg=30.0):
    """Face normals averaged with their neighbours `rounds` times, never across an edge sharper than edge_deg (a scan's scatter out, its
    edges kept); a face turned from all its neighbours (a spike) takes their mean."""
    N = _face_normals(V, F)
    _, cnt, inv = _edge_table(F)
    order = np.argsort(inv, kind="stable")
    si = inv[order]
    st = np.flatnonzero(np.r_[True, si[1:] != si[:-1]])
    two = st[cnt[si[st]] == 2]
    adj = np.c_[order[two] // 3, order[two + 1] // 3]
    if not len(adj):
        return N
    c = math.cos(math.radians(edge_deg))
    ok = (N[adj[:, 0]] * N[adj[:, 1]]).sum(1) > c
    spike = np.bincount(adj[ok].ravel(), minlength=len(F)) == 0
    if spike.any():
        Mx = np.zeros_like(N)
        np.add.at(Mx, adj[:, 0], N[adj[:, 1]])
        np.add.at(Mx, adj[:, 1], N[adj[:, 0]])
        N[spike] = _unit_rows(Mx[spike])
        ok = (N[adj[:, 0]] * N[adj[:, 1]]).sum(1) > c
    a = adj[ok]
    for _ in range(int(rounds)):
        Mx = N.copy()
        np.add.at(Mx, a[:, 0], N[a[:, 1]])
        np.add.at(Mx, a[:, 1], N[a[:, 0]])
        N = _unit_rows(Mx)
    return N


def mesh_offset(d, mesh, distance=0.1, direction="expand", region=None):
    """Moves the surface along its normal: expand (the part grows) or shrink; not a scale (a 20 mm ball expanded 0.5 mm is 21 mm). Each face
    ends the distance from where it was and sharp edges stay sharp (least squares over the faces round each point, only in the directions
    they spread over). region: only that surface moves, its rim sliding along the faces beside it. Edits the copy."""
    if direction not in ("expand", "shrink"):
        raise ValueError("direction: 'expand' or 'shrink'")
    sid, eid, V, F = _working(d, mesh)
    dist = abs(float(distance)) * (1 if direction == "expand" else -1)
    if _volume(V, F) < 0:
        dist = -dist
    m = _select(d, mesh, V, F, region)
    Fm = F if m is None else F[m[F].all(1)]
    if not len(Fm):
        raise ValueError("no triangle has all three corners in the region")
    edge = float(np.median(np.linalg.norm(V[F[:, 0]] - V[F[:, 1]], axis=1)))
    N = _smooth_face_normals(V, Fm, int(np.clip((abs(dist) / max(edge, 1e-9)) ** 2, 1, 64)))
    A, B, C = V[Fm[:, 0]], V[Fm[:, 1]], V[Fm[:, 2]]
    ang = np.zeros((len(Fm), 3))
    for k, (p, q, r_) in enumerate(((A, B, C), (B, C, A), (C, A, B))):
        u, v = q - p, r_ - p
        ang[:, k] = np.arccos(np.clip((u * v).sum(1) / np.maximum(np.linalg.norm(u, axis=1) * np.linalg.norm(v, axis=1), 1e-300), -1, 1))
    M = np.zeros((len(V), 3, 3))
    b = np.zeros((len(V), 3))
    nn = np.einsum("fi,fj->fij", N, N)
    for k in range(3):
        np.add.at(M, Fm[:, k], ang[:, k, None, None] * nn)
        np.add.at(b, Fm[:, k], ang[:, k, None] * N * dist)
    lam, Q = np.linalg.eigh(M)
    c = math.cos(math.radians(30))
    keep = lam >= (1 - c) / (1 + c) * 0.5 * lam[:, -1:]
    proj = np.einsum("nji,nj->ni", Q, b)
    coef = np.where(keep & (lam > 1e-300), proj / np.where(lam > 1e-300, lam, 1), 0)
    Dm = np.einsum("nji,ni->nj", Q, coef)
    ln = np.linalg.norm(Dm, axis=1)
    over = ln > 3 * abs(dist)
    Dm[over] *= (3 * abs(dist) / ln[over])[:, None]
    Dm[~np.isfinite(Dm).all(1)] = 0
    if m is not None:
        moving = np.zeros(len(V), bool)
        moving[np.unique(Fm)] = True
        rim = moving & np.isin(np.arange(len(V)), F[~m[F].all(1)])
        if rim.any():
            on = _vertex_normals(V, F[~m[F].all(1)])
            Dm[rim] -= (Dm[rim] * on[rim]).sum(1, keepdims=True) * on[rim]
    return _commit(d, mesh, V + Dm, F, "%s %.4g mm%s" % (direction, abs(dist), " (region)" if m is not None else ""),
                   {"moved_vertices": int((np.linalg.norm(Dm, axis=1) > 0).sum())})


def _two_way_error(Va, Fa, Vb, Fb):
    da = np.abs(_closest(Vb, Fb, Va)[2])
    db = np.abs(_closest(Va, Fa, Vb)[2])
    return float(max(np.percentile(da, 99.9), np.percentile(db, 99.9)))


def mesh_reduce(d, mesh, tolerance=None, max_triangles=50000, triangles=None):
    """A light mesh for CAD: Mesh > Reduce (a feature on the edited copy) to the fewest triangles that stay within tolerance of the mesh both
    ways (99.9th percentile; found by halving on a fork), at most max_triangles. triangles: that many, no search. tolerance: a fifth of
    the scan's noise-free spacing, else 0.05 mm."""
    from . import fork
    sid, eid, V, F = _working(d, mesh)
    tol = float(tolerance) if tolerance is not None else max(0.05, 0.2 * float(np.median(np.linalg.norm(V[F[:, 0]] - V[F[:, 1]], axis=1))))
    if triangles is None:
        lo, hi = 50, min(len(F), int(max_triangles))
        target, err = hi, 0.0
        work = eid or sid
        for _ in range(9):
            if hi - lo < max(50, hi // 20):
                break
            mid = (lo + hi) // 2
            f = fork(d)
            f.mesh_reduce("probe", bodies=[work], triangles=mid)
            from .scan import arrays
            V2, F2 = arrays(f, work)
            e = _two_way_error(V, F, np.asarray(V2, float), np.asarray(F2, np.int64))
            if e <= tol:
                hi, target, err = mid, mid, e
            else:
                lo = mid
        triangles = target
    out = _native_edit(d, mesh, "reduce to %d" % int(triangles), lambda name, e: d.mesh_reduce(name, bodies=[e], triangles=int(triangles)),
                       {"tolerance": tol, "triangles_before": int(len(F))})
    return out


def mesh_boolean(d, mesh, solids, op="subtract"):
    """The mesh and solids made one: subtract them, add them or intersect. solids: body names. CleanCAD's way: the copy made a faceted solid
    (Mesh > Convert, up to 100 000 triangles), combined with the solids (kept), and meshed again; all features on the timeline, one undo
    step. Edits the copy."""
    ops = {"subtract": "cut", "add": "join", "union": "join", "intersect": "intersect", "cut": "cut", "join": "join"}
    if op not in ops:
        raise ValueError("op: subtract, add or intersect")
    tools = [_body_id(d, s) for s in ([solids] if isinstance(solids, str) else solids)]
    sid = _scan_body(d, mesh)

    def run(name, eid):
        d.mesh_convert(name + " (solid)", bodies=[eid], mode="faceted")
        d.combine(name, eid, tools, op=ops[op], keep_tools=True)
        d.tessellate(name + " (mesh)", bodies=[eid])
    return _native_edit(d, mesh, "%s %s" % (op, ", ".join(_body_name(d, t) for t in tools)), run)


def mesh_shell(d, mesh, thickness=None, side="in"):
    """Hollows a closed part, its outside as scanned and a wall `thickness` (a fiftieth of the part) in: the copy made a faceted solid
    (Mesh > Convert), shelled by Shell, and meshed again; features on the timeline. Edits the copy."""
    sid, eid, V, F = _working(d, mesh)
    t = float(thickness) if thickness is not None else max(0.5, round(_part_size(V) / 50, 1))

    def run(name, e):
        d.mesh_convert(name + " (solid)", bodies=[e], mode="prismatic")
        d.shell(name, bodies=[e], thickness=t if side == "in" else -t)
        d.tessellate(name + " (mesh)", bodies=[e])
    return _native_edit(d, mesh, "shell %g mm %s" % (t, side), run)


def mesh_undo(d, mesh=None):
    """Takes back the last step (a mesh edit is one): the design's undo."""
    d.undo()
    sid = _scan_body(d, mesh) if mesh is not None else None
    return {"undone": True, "edits_pending": _edits_pending(d, sid) if sid else None}


def mesh_redo(d, mesh=None):
    d.redo()
    sid = _scan_body(d, mesh) if mesh is not None else None
    return {"redone": True, "edits_pending": _edits_pending(d, sid) if sid else None}


def mesh_use_edited(d, mesh):
    """Takes the edited copy into use: the scan Removed from here on and the copy renamed to the scan's name, so every tool measures it;
    the next edit makes a new copy. One undo step."""
    sid = _scan_body(d, mesh)
    eid = _edited_id(d, sid)
    if eid is None:
        return {"used": False, "message": "no edited copy"}
    name = _body_name(d, sid)
    edits = _edits_pending(d, sid)
    with d.transaction("Use the edited scan"):
        d.remove(name + " edited in use", bodies=[sid])
        d.rename_body(eid, name)
    from .scan import arrays
    V, F = arrays(d, eid)
    return {"used": True, "scan": name, "edits_in_use": edits, "mesh": _summary(np.asarray(V, float), np.asarray(F, np.int64))}


def mesh_discard_edited(d, mesh):
    """Throws the edited copy and its edits away (their features deleted); the tools work on the scan again. One undo step."""
    sid = _scan_body(d, mesh)
    if _edited_id(d, sid) is None:
        return {"discarded": False, "message": "no edited copy"}
    base = _body_name(d, sid) + " edit "
    names = [f["name"] for f in d.info()["timeline"] if f["name"].startswith(base)]
    with d.transaction("Discard the edited scan"):
        for n in reversed(names):
            d.delete(n)
    return {"discarded": True, "edits_dropped": len(names)}


def mesh_parts(d, mesh):
    """What the workspace of a scan holds: the scan, the edited copy and the edits waiting on it, and the solids on offer to mesh_boolean."""
    sid = _scan_body(d, mesh)
    eid = _edited_id(d, sid)
    from .scan import arrays
    V, F = arrays(d, sid)
    out = {"scan": {"body": _body_name(d, sid), **_summary(np.asarray(V, float), np.asarray(F, np.int64))}}
    if eid:
        V, F = arrays(d, eid)
        out["edited"] = {"body": _body_name(d, eid), **_summary(np.asarray(V, float), np.asarray(F, np.int64)), "edits": _edits_pending(d, sid)}
    out["solids"] = [b["name"] for b in d.bodies if b.get("kind") != "mesh"]
    return out


def mesh_export(d, mesh, part="edited", path=None, format="stl"):
    """Writes the edited copy (or part='scan') in mm, as placed: STL (binary), 3MF or OBJ (by format, or path's extension). path: a file or a
    folder (named <scan>-<part>). {"path", "bytes", "triangles"}."""
    sid = _scan_body(d, mesh)
    eid = _edited_id(d, sid)
    if part == "edited" and eid is None:
        raise ValueError("no edited copy (part='scan' writes the scan)")
    body = eid if part == "edited" else sid
    if path and os.path.splitext(path)[1]:
        format = os.path.splitext(path)[1][1:].lower()
    if format not in ("stl", "3mf", "obj"):
        raise ValueError("format: stl, 3mf or obj")
    if path is None or path.endswith(("/", os.sep)) or os.path.isdir(path):
        folder = path or OUT_DIR
        os.makedirs(folder, exist_ok=True)
        path = os.path.join(folder, "%s-%s.%s" % (_body_name(d, sid), part, format))
    d.export(path, bodies=[body])
    return {"path": os.path.abspath(path), "bytes": os.path.getsize(path), "format": format, "part": part,
            "triangles": d.mesh_info(body)["triangles"], "units": "mm"}


# ============================================================================ what's here (cc.scan.help reads REVIEW_HELP)

REVIEW_HELP = {
    "body_review": "the design loop in one call: volume + map compare at T, ranked numbered places, pictures, trend, the plan's verdict, next",
    "body_compare": "the scan against the bodies per vertex: stats, patches over T, worst spots, faces, by_feature, far; feature= one feature, picture=",
    "volume_compare": "bodies and scan as solids on a grid: excess / missing / unsure regions (lump | layer, depth, thickness, made_by)",
    "compare_core": "the engine behind body_compare (numpy arrays under '_')",
    "body_describe": "a body's faces and edges by topology index with made_by, convexity, radii; where= / exclude= queries; before=",
    "made_by_map": "the feature that made each face and edge of each body",
    "body_check": "closed, solids, tiny / narrow faces, short edges, steps between features; round_trip=True | 'find'",
    "round_trip": "a body through STEP and back: faces, solids, free edges, volume, corner gap, ok",
    "find_round_trip": "bisects the timeline (on a fork) for the first feature whose body doesn't survive STEP",
    "fillet_read": "the scan's round / chamfer across model edges, per station: radius, sigma, nominal, verdict",
    "fillet_try": "a fillet / chamfer at up to 8 sizes on a fork: which build, the largest that does",
    "body_clearance": "gap or overlap from a body to the others",
    "clearance": "how far a body stays from a mesh (negative: interference)",
    "compare_in_deviation": "both maps (scan -> model, model -> scan: backed, within, no scan) without a best fit; sets the deviation map",
    "deviation_align": "ICP best fit of a reference part (bodies or a file) onto the scan, then its deviation map; apply= moves the scan",
    "deviation_hotspots": "the deviation map as patches over T, far places; on='reference' the model side, with noScan",
    "deviation_export": "the deviation map as PLY / NPY / CSV",
    "deviation_element": "the scan's deviation from a fitted plane / cylinder / cone / sphere / torus",
    "thickness_measure": "wall thickness at every scan vertex by rays (or spheres): stats, histogram, picture=",
    "render_map": "a PNG of the scan coloured by a value per vertex (jet), places numbered",
    "report": "the reverse-engineering report (HTML with pictures embedded, or Markdown)",
    "note_add": "a note pinned at a place (window and pictures); ask=True asks the user",
    "note_list": "the open notes (all=True: with the done)",
    "note_resolve": "a note done, with a reply",
    "mesh_inspect": "the working mesh in figures: closed, winding, pieces / islands, rims / holes, edits pending",
    "mesh_mark": "marks a region (box, sphere, near, vertices, plane side; facing=) for region='marked'",
    "mesh_delete_marked": "deletes the triangles a region holds (edited copy)",
    "mesh_remove_islands": "deletes pieces smaller across than size (edited copy)",
    "mesh_flip_normals": "turns triangles over (all or a region); orient=True winds consistently, closed pieces outward (Repair)",
    "mesh_cut_preview": "what mesh_cut would do",
    "mesh_cut": "cuts with a plane and caps flat (Mesh > Plane Cut on the copy)",
    "mesh_fill_holes": "closes holes under size or at a place: curved / flat patches; patch='all' (Repair)",
    "mesh_smooth": "moving-least-squares smoothing of scatter, edges kept, within a limit (edited copy)",
    "mesh_offset": "moves the surface along its normal, edges kept sharp; region= (edited copy)",
    "mesh_reduce": "fewest triangles within tolerance both ways (Mesh > Reduce on the copy)",
    "mesh_boolean": "the copy with solids: subtract / add / intersect (Convert, Combine, Tessellate)",
    "mesh_shell": "hollows the copy (Convert, Shell, Tessellate)",
    "mesh_undo": "the design's undo: the last mesh edit back",
    "mesh_redo": "the design's redo",
    "mesh_use_edited": "the edited copy becomes the scan (the old one Removed)",
    "mesh_discard_edited": "deletes the edited copy's features",
    "mesh_parts": "the scan, the edited copy and its edits, the solids on offer",
    "mesh_export": "writes the edited copy or the scan as STL / 3MF / OBJ",
    "clusters": "connected groups of points, cells `grain` across",
}

__all__ = sorted(REVIEW_HELP) + ["REVIEW_HELP"]

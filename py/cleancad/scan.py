'CleanCAD regression coverage.'
import json
import math
import time

import numpy as np

from .design import OpError, _Batch


def _doc(d):
    return d._doc


def _body_id(d, body):
    return d.body(body if isinstance(body, str) else body["id"])["id"]


def arrays(d, body):
    """(points, triangles) of a mesh body, or a body as meshed: numpy arrays, welded."""
    pts, tris = _doc(d).mesh_arrays(_body_id(d, body))
    return np.frombuffer(pts, dtype=np.float64).reshape(-1, 3), np.frombuffer(tris, dtype=np.int32).reshape(-1, 3)


def _stats(values):
    a = np.abs(np.asarray(values, dtype=float))
    if a.size == 0:
        return {"median_mm": 0.0, "p90_mm": 0.0, "p99_mm": 0.0, "max_mm": 0.0, "rms_mm": 0.0}
    return {"median_mm": float(np.median(a)), "p90_mm": float(np.percentile(a, 90)), "p99_mm": float(np.percentile(a, 99)),
            "max_mm": float(a.max()), "rms_mm": float(np.sqrt(np.mean(a * a)))}


# ---- Looking at it

def noise(d, body):
    """The scan's scatter about its own surface, as a standard deviation: {"median", "p90", "max"} over its points. Curvature isn't
    counted (a quadric through neighbours, not a plane), so it reads lower than tools that fit small planes on a curved part."""
    return json.loads(_doc(d).mesh_noise(_body_id(d, body)))


def planes(d, body, angle=3.0, min_area=None):
    """Flat regions, largest first: [{"origin", "normal", "area", "rms"}]. Neighbouring triangles within `angle` degrees belong
    together; min_area: default a hundredth of the largest."""
    found = json.loads(_doc(d).mesh_planes(_body_id(d, body), math.radians(angle)))
    if not found:
        return []
    limit = found[0]["area"] / 100 if min_area is None else min_area
    return [p for p in found if p["area"] >= limit]


def inspect(d, body):
    """{"triangles", "size", "closed", "holes", "components", "noise", "planes", "tolerance"}. tolerance: what a fit to this
    scan can honestly hope for, three times its typical noise, and no less than 0.1."""
    info = d.mesh_info(body)
    v, _ = arrays(d, body)
    n = noise(d, body)
    return {"triangles": info["triangles"], "size": (v.max(0) - v.min(0)).tolist(), "closed": info["closed"], "holes": info["holes"],
            "components": info["components"], "noise": n, "planes": planes(d, body)[:12], "tolerance": max(0.1, 3 * n["median"])}


def _rotation_to(frame_x, frame_z):
    z = np.asarray(frame_z, float)
    z = z / np.linalg.norm(z)
    x = np.asarray(frame_x, float)
    x = x - z * x.dot(z)
    x = x / np.linalg.norm(x)
    return np.vstack([x, np.cross(z, x), z])


def align(d, body, base="largest_plane", apply=True, name=None):
    """Lays the scan square: its largest flat region's normal down on Z with the region at Z = 0, its long way along X (in-plane
    principal axis), its middle over the origin. Returns {"rotation", "translation", "matrix", "base"}; apply=False only says."""
    v, f = arrays(d, body)
    found = planes(d, body)
    if base == "largest_plane" and found:
        p = found[0]
        normal = np.array(p["normal"], float)
        origin = np.array(p["origin"], float)
        # The solid sits above it: its normal (out of the solid) goes to -Z.
        z = -normal
    else:
        c = v.mean(0)
        _, _, vt = np.linalg.svd(v - c, full_matrices=False)
        z = vt[2]
        origin = c
        p = None
    # The long way in the plane.
    q = v - v.mean(0)
    q = q - np.outer(q.dot(z), z)
    _, _, vt = np.linalg.svd(q[:: max(1, len(q) // 20000)], full_matrices=False)
    r = _rotation_to(vt[0], z)
    moved = (v - origin).dot(r.T)
    mid = (moved.max(0) + moved.min(0)) / 2
    t = -r.dot(origin) - np.array([mid[0], mid[1], 0.0])
    matrix = [float(x) for row in np.hstack([r, t.reshape(3, 1)]) for x in row]
    out = {"rotation": r.tolist(), "translation": t.tolist(), "matrix": matrix, "base": p}
    if apply:
        d.move_body(name, [_body_id(d, body)], matrix=matrix)
    return out


def symmetry(d, body):
    """The best mirror plane through the middle among X = 0 and Y = 0 (after aligning): {"plane", "rms"}: how far mirrored points
    land from the scan."""
    v, _ = arrays(d, body)
    best = None
    for axis, name in ((0, "YZ"), (1, "XZ")):
        mid = (v[:, axis].max() + v[:, axis].min()) / 2
        rms = json.loads(_doc(d).mesh_mirror_error(_body_id(d, body), axis, float(mid)))
        if best is None or rms < best["rms"]:
            best = {"plane": name, "at": float(mid), "rms": rms}
    return best


# ---- Sections

class Section:
    """A slice of a mesh: .loops, each an array of (u, v) in the plane's coordinates, closed unless .closed says not."""

    def __init__(self, loops, closed, frame):
        self.loops = [np.asarray(p, float) for p in loops]
        self.closed = closed
        self.frame = frame

    def __len__(self):
        return len(self.loops)

    def __repr__(self):
        return "<Section: %d loops, %d points>" % (len(self.loops), sum(len(p) for p in self.loops))


def section(d, body, plane="XY", offset=0.0):
    """Where a plane cuts the mesh."""
    r = json.loads(_doc(d).mesh_section(_body_id(d, body), json.dumps({"plane": d._target(plane), "offset": float(offset)})))
    return Section(r["loops"], r["closed"], r["frame"])


# ---- Fitting: a closed loop as what it most simply is

def _fit_circle(p):
    a = np.column_stack([2 * p, np.ones(len(p))])
    b = (p * p).sum(1)
    sol, *_ = np.linalg.lstsq(a, b, rcond=None)
    c = sol[:2]
    r = math.sqrt(max(sol[2] + c.dot(c), 0.0))
    return c, r


def _p90(e):
    return float(np.percentile(np.abs(e), 90)) if len(e) else 0.0


def _try_circle(p, tol):
    c, r = _fit_circle(p)
    e = np.linalg.norm(p - c, axis=1) - r
    if r > 0 and _p90(e) <= tol and np.abs(e).max() <= 3 * tol:
        return {"type": "circle", "center": c.tolist(), "radius": float(r), "error": _p90(e)}
    return None


def _principal(p):
    c = p.mean(0)
    _, _, vt = np.linalg.svd(p - c, full_matrices=False)
    x = vt[0]
    if x[0] < 0 or (abs(x[0]) < 1e-9 and x[1] < 0):
        x = -x
    return c, x, np.array([-x[1], x[0]])


def _try_slot(p, tol):
    c, x, y = _principal(p)
    u, v = (p - c).dot(x), (p - c).dot(y)
    half = (u.max() - u.min()) / 2
    mid = (u.max() + u.min()) / 2
    r = float(np.median(np.abs(v[np.abs(u - mid) < half * 0.3]))) if np.any(np.abs(u - mid) < half * 0.3) else 0
    if r <= 0 or half <= r * 1.02:
        return None
    s = half - r
    du = np.maximum(np.abs(u - mid) - s, 0)
    e = np.hypot(du, v) - r
    if _p90(e) > tol or np.abs(e).max() > 3 * tol:
        return None
    centre = c + x * mid
    return {"type": "slot", "c0": (centre - x * s).tolist(), "c1": (centre + x * s).tolist(), "radius": r, "error": _p90(e)}


def _fit_line_piece(p):
    c = p.mean(0)
    _, _, vt = np.linalg.svd(p - c, full_matrices=False)
    n = np.array([-vt[0][1], vt[0][0]])
    e = (p - c).dot(n)
    return c, vt[0], e


def _fit_arc_piece(p):
    if len(p) < 4:
        return None
    c, r = _fit_circle(p)
    if not np.isfinite(r) or r <= 0 or r > 1e5:
        return None
    return c, r, np.linalg.norm(p - c, axis=1) - r


def _split(p, tol, out, depth=0):
    """A stretch of an outline as lines and arcs: a line if it's within tolerance, else an arc, else split at the worst point."""
    if len(p) < 3:
        out.append({"type": "line", "a": p[0], "b": p[-1], "n": len(p)})
        return
    _, _, e = _fit_line_piece(p)
    if np.abs(e).max() <= tol:
        out.append({"type": "line", "a": p[0], "b": p[-1], "n": len(p)})
        return
    arc = _fit_arc_piece(p)
    if arc is not None and np.abs(arc[2]).max() <= tol:
        chord = np.linalg.norm(p[-1] - p[0])
        # (An "arc" nearly a whole circle or far bigger than its chord is a poor description.)
        if chord > 1e-6 and arc[1] < 50 * chord:
            out.append({"type": "arc", "a": p[0], "m": p[len(p) // 2], "b": p[-1], "c": arc[0], "r": arc[1], "n": len(p)})
            return
    if depth > 40 or len(p) < 5:
        out.append({"type": "line", "a": p[0], "b": p[-1], "n": len(p)})
        return
    # The point furthest from the chord.
    a, b = p[0], p[-1]
    ab = b - a
    n = np.array([-ab[1], ab[0]])
    length = np.linalg.norm(n)
    dist = np.abs((p - a).dot(n / length)) if length > 1e-9 else np.linalg.norm(p - a, axis=1)
    k = int(np.argmax(dist[1:-1])) + 1
    _split(p[: k + 1], tol, out, depth + 1)
    _split(p[k:], tol, out, depth + 1)


def _merge(pieces, tol, pts_of):
    """Neighbours that fit as one, joined. pts_of(i, j): the points from piece i through piece j."""
    changed = True
    while changed and len(pieces) > 1:
        changed = False
        for i in range(len(pieces) - 1):
            p = pts_of(pieces[i], pieces[i + 1])
            _, _, e = _fit_line_piece(p)
            if np.abs(e).max() <= tol:
                pieces[i:i + 2] = [{"type": "line", "a": p[0], "b": p[-1], "n": len(p), "_first": pieces[i].get("_first"), "_last": pieces[i + 1].get("_last")}]
                changed = True
                break
            arc = _fit_arc_piece(p)
            if arc is not None and np.abs(arc[2]).max() <= tol and arc[1] < 50 * max(np.linalg.norm(p[-1] - p[0]), 1e-6):
                # (Not two straight lines into an arc round a sharp corner: only arc with arc, or arc with a short line.)
                if pieces[i]["type"] == "arc" or pieces[i + 1]["type"] == "arc":
                    pieces[i:i + 2] = [{"type": "arc", "a": p[0], "m": p[len(p) // 2], "b": p[-1], "c": arc[0], "r": arc[1], "n": len(p),
                                        "_first": pieces[i].get("_first"), "_last": pieces[i + 1].get("_last")}]
                    changed = True
                    break
    return pieces


def _clean(p, spacing):
    """Points no closer than `spacing`, in order, closed end dropped."""
    if np.linalg.norm(p[0] - p[-1]) < 1e-9:
        p = p[:-1]
    keep = [0]
    for i in range(1, len(p)):
        if np.linalg.norm(p[i] - p[keep[-1]]) >= spacing:
            keep.append(i)
    return p[keep]


def _pieces_of(q, tol):
    """A closed outline, starting at q[0], as lines and arcs: split there and opposite, then neighbours merged.
    (pieces with "_first" / "_last" indices into closed, closed)"""
    far = int(np.argmax(np.linalg.norm(q - q[0], axis=1)))
    closed = np.vstack([q, q[:1]])
    pieces = []
    _split(closed[: far + 1], tol, pieces)
    _split(closed[far:], tol, pieces)
    # Indices along the loop, for merging.
    at = 0
    for piece in pieces:
        piece["_first"] = at
        at += piece["n"] - 1
        piece["_last"] = at

    def between(a, b):
        return closed[a["_first"]: b["_last"] + 1]

    return _merge(pieces, tol, between), closed


def fit_loop(points, tol=0.2):
    """A closed outline as what it most simply is: {"type": "circle"} or {"type": "slot"} if that's within tolerance, else
    {"type": "chain", "pieces": [{"type": "line" | "arc", "a", "b", "m"?, ...}]}, joined end to end, each end where neighbours meet."""
    p = np.asarray(points, float)
    if len(p) < 3:
        raise ValueError("too few points to fit")
    for attempt in (_try_circle, _try_slot):
        got = attempt(p, tol)
        if got:
            return got
    size = np.linalg.norm(p.max(0) - p.min(0))
    q = _clean(p, size * 1e-4)
    # Start at a corner: the point furthest from the middle, then cut opposite it.
    k = int(np.argmax(np.linalg.norm(q - q.mean(0), axis=1)))
    q = np.roll(q, -k, axis=0)
    pieces, closed = _pieces_of(q, tol)
    if len(pieces) > 2:
        # A loop with no sharp corner (a rounded rectangle) starts in the middle of a round: the round then ends cut at the
        # seam, a sliver closing the loop. If the last and first pieces fit as one, start again at the end of the first.
        first, last = pieces[0], pieces[-1]
        across = np.vstack([closed[last["_first"]:-1], closed[: first["_last"] + 1]])
        _, _, e = _fit_line_piece(across)
        arc = _fit_arc_piece(across) if len(across) >= 3 else None
        if np.abs(e).max() <= tol or ("arc" in (first["type"], last["type"]) and arc is not None and np.abs(arc[2]).max() <= tol
                                      and arc[1] < 50 * max(np.linalg.norm(across[-1] - across[0]), 1e-6)):
            pieces, closed = _pieces_of(np.roll(q, -first["_last"], axis=0), tol)
    # What's too short to be meant (scatter at a corner) goes to its neighbour.
    short = max(4 * tol, size * 0.004)
    i = 0
    while len(pieces) > 3 and i < len(pieces):
        if np.linalg.norm(pieces[i]["b"] - pieces[i]["a"]) < short:
            j = (i + 1) % len(pieces)
            pieces[j]["a"] = pieces[i]["a"]
            del pieces[i]
        else:
            i += 1
    # Where neighbouring pieces meet: each line is its best fit, so a corner is the crossing of two, not a scattered point.
    return {"type": "chain", "pieces": _settle_corners(pieces, closed), "error": _chain_error(pieces, closed)}


def _line_through(piece, closed):
    a, b = piece.get("_first"), piece.get("_last")
    if a is None or b is None or b - a < 3:
        return None
    # Away from its ends, where a corner's rounding pulls it.
    span = closed[a + (b - a) // 8: b - (b - a) // 8 + 1]
    if len(span) < 2:
        return None
    c = span.mean(0)
    _, _, vt = np.linalg.svd(span - c, full_matrices=False)
    return c, vt[0]


def _settle_corners(pieces, closed):
    n = len(pieces)
    lines = [_line_through(p, closed) if p["type"] == "line" else None for p in pieces]
    for i in range(n):
        j = (i + 1) % n
        joint = None
        if lines[i] is not None and lines[j] is not None:
            (c0, d0), (c1, d1) = lines[i], lines[j]
            det = d0[0] * -d1[1] - d0[1] * -d1[0]
            if abs(det) > 0.05:
                t = ((c1 - c0)[0] * -d1[1] - (c1 - c0)[1] * -d1[0]) / det
                x = c0 + d0 * t
                if np.linalg.norm(x - pieces[i]["b"]) < 0.1 * max(np.linalg.norm(pieces[i]["b"] - pieces[i]["a"]), 1e-6) + 1:
                    joint = x
        if joint is None:
            joint = (pieces[i]["b"] + pieces[j]["a"]) / 2
        pieces[i]["b"] = joint
        pieces[j]["a"] = joint
    return pieces


def _chain_error(pieces, closed):
    errors = []
    for p in pieces:
        a, b = p.get("_first"), p.get("_last")
        if a is None or b is None:
            continue
        span = closed[a: b + 1]
        if p["type"] == "line":
            errors.append(_fit_line_piece(span)[2])
        else:
            arc = _fit_arc_piece(span)
            if arc is not None:
                errors.append(arc[2])
    return _p90(np.concatenate(errors)) if errors else 0.0


# ---- As a sketch

def _draw(s, fit):
    """A fit as curves in a sketch. Returns their ids."""
    if fit["type"] == "circle":
        # Undimensioned: the dimensions come after, and rounded.
        b = _Batch(s)
        c, _ = b.point(tuple(fit["center"]))
        cid = b.curve("circle", False, center=c, radius=fit["radius"])
        return [b.send("Circle")["ids"][cid]]
    if fit["type"] == "slot":
        made = s._make("Slot", {"type": "slot", "center0": [float(v) for v in fit["c0"]], "center1": [float(v) for v in fit["c1"]], "radius_guess": fit["radius"]})
        return list(made["curves"])
    ids = []
    pieces = fit["pieces"]
    first = None
    previous = None
    for k, p in enumerate(pieces):
        start = previous if previous is not None else tuple(float(v) for v in p["a"])
        last = k == len(pieces) - 1
        end = first if last else tuple(float(v) for v in p["b"])
        if p["type"] == "line":
            c = s.line(start, end)
            first = first if first is not None else c.p0
            previous = c.p1
        else:
            c = s.arc3(start, tuple(float(v) for v in p["m"]), end)
            first = first if first is not None else c.start
            previous = c.end
        ids.append(c)
    return ids


def fit_section(d, body, plane="XY", sketch_name=None, offset=0.0, loop="all", tol=0.2, intent=True, dimension=True):
    """A slice of the scan as a constrained, dimensioned sketch: {"sketch", "dof", "fit": {"p90_mm"}, "loops": [kinds], "intent", "dimensions"}.
    loop: "all", or the index of one outline (largest first)."""
    sec = section(d, body, plane, offset)
    if not len(sec):
        raise ValueError("the plane doesn't cut the scan")
    order = sorted(range(len(sec.loops)), key=lambda i: -abs(_area(sec.loops[i])))
    if loop != "all":
        order = [order[int(loop)]]
    s = d.sketch(sketch_name, _section_plane(d, plane, offset, sketch_name))
    fits = []
    errors = []
    with d.transaction("Fit section"):
        for i in order:
            pts = sec.loops[i]
            if not sec.closed[i] or len(pts) < 6:
                continue
            f = fit_loop(pts[:-1] if np.linalg.norm(pts[0] - pts[-1]) < 1e-9 else pts, tol)
            fits.append(f)
            errors.append(f.get("error", 0.0))
            _draw(s, f)
    if not fits:
        raise ValueError("no closed outline in that slice: the mesh isn't closed there")
    kept = apply_intent(s, tol=tol) if intent else []
    dims = auto_dimension(s) if dimension else []
    st = s.status()
    return {"sketch": s, "dof": st["dof"], "fit": {"p90_mm": float(max(errors))}, "loops": [f["type"] for f in fits], "intent": kept, "dimensions": dims}


def _section_plane(d, plane, offset, sketch_name):
    if not offset:
        return d._target(plane)
    r = d.plane((sketch_name + " plane") if sketch_name else None, base=d._target(plane), offset=offset)
    return r["id"] if isinstance(r, dict) else str(r)


def _area(p):
    x, y = p[:, 0], p[:, 1]
    return 0.5 * float(np.dot(x, np.roll(y, -1)) - np.dot(y, np.roll(x, -1)))


# ---- Intent: what the curves are near to being

def _try(s, fn, *args):
    """A constraint, kept only if the sketch still solves and it took a degree of freedom. True if kept."""
    d = s.design
    before = s.status()
    if before["dof"] == 0:
        return False
    try:
        with d.transaction("try"):
            fn(*args)
            now = s.status()
            if not now["solved"] or now["dof"] >= before["dof"] or len(now.get("redundant") or []) > len(before.get("redundant") or []):
                raise _Undo()
    except (_Undo, OpError, ValueError):
        return False
    return True


class _Undo(Exception):
    pass


def _angle(v):
    return math.degrees(math.atan2(v[1], v[0]))


def _diff(a, b):
    """Between two line directions, 0..90."""
    x = abs(a - b) % 180
    return min(x, 180 - x)


def _pt(points, ref):
    return np.array(points[str(ref)], float) if str(ref) in points else None


def apply_intent(s, tol=0.2, angle_tol=1.5, symmetric=True):
    """Constraints the curves are already nearly at, strongest first: on the origin, horizontal and vertical, tangent, equal
    radii, concentric, parallel, perpendicular, equal lengths, mirror pairs. Each stays only if the sketch still solves and a
    degree of freedom went. Returns what was kept, as [(kind, ...)]."""
    kept = []
    points = s.points
    curves = s.curves
    lines = [c for c in curves if c["type"] == "line" and not c.get("construction")]
    round_ = [c for c in curves if c["type"] in ("circle", "arc") and not c.get("construction")]

    def direction(c):
        return points[c["p1"]][0] - points[c["p0"]][0], points[c["p1"]][1] - points[c["p0"]][1]

    def length(c):
        return math.hypot(*direction(c))

    # Centres on the origin.
    for c in round_:
        if "center" in c and math.hypot(*points[c["center"]]) <= tol and _try(s, s.coincident, c["center"], "O"):
            kept.append(("origin", c["id"]))
    # A line centred on the origin; pairs mirrored in an axis. Before horizontal and vertical, which they'd otherwise find redundant.
    for c in lines:
        a, b = points[c["p0"]], points[c["p1"]]
        if math.hypot(a[0] + b[0], a[1] + b[1]) / 2 <= tol and length(c) > 2 * tol and _try(s, s.midpoint, "O", c["id"]):
            kept.append(("midpoint", c["id"]))
    if symmetric:
        _mirror_pairs(s, tol, kept)
    for c in lines:
        a = _angle(direction(c))
        if _diff(a, 0) <= angle_tol:
            if _try(s, s.horizontal, c["id"]):
                kept.append(("horizontal", c["id"]))
        elif _diff(a, 90) <= angle_tol:
            if _try(s, s.vertical, c["id"]):
                kept.append(("vertical", c["id"]))
    # Tangents: a line and an arc, or two arcs, meeting smoothly.
    for c in round_:
        if c["type"] != "arc":
            continue
        for end in ("start", "end"):
            if end not in c:
                continue
            for o in lines:
                if c[end] in (o["p0"], o["p1"]):
                    centre = np.array(points[c["center"]], float)
                    radial = np.array(points[c[end]], float) - centre
                    if _diff(_angle(radial) + 90, _angle(direction(o))) <= angle_tol * 3 and _try(s, s.tangent, c["id"], o["id"]):
                        kept.append(("tangent", c["id"], o["id"]))
    # Equal radii and shared centres.
    for i, a in enumerate(round_):
        for b in round_[i + 1:]:
            ca, cb = np.array(points[a["center"]], float), np.array(points[b["center"]], float)
            if np.linalg.norm(ca - cb) <= tol and _try(s, s.concentric, a["id"], b["id"]):
                kept.append(("concentric", a["id"], b["id"]))
            if abs(a.get("radius", 0) - b.get("radius", 0)) <= tol and a.get("radius") and _try(s, s.equal, a["id"], b["id"]):
                kept.append(("equal", a["id"], b["id"]))
    # Lines to each other.
    for i, a in enumerate(lines):
        da = _angle(direction(a))
        for b in lines[i + 1:]:
            db = _angle(direction(b))
            if _diff(da, db) <= angle_tol and _try(s, s.parallel, a["id"], b["id"]):
                kept.append(("parallel", a["id"], b["id"]))
            elif _diff(da, db + 90) <= angle_tol and _try(s, s.perpendicular, a["id"], b["id"]):
                kept.append(("perpendicular", a["id"], b["id"]))
            if abs(length(a) - length(b)) <= tol and _try(s, s.equal, a["id"], b["id"]):
                kept.append(("equal", a["id"], b["id"]))
    return kept


def _mirror_pairs(s, tol, kept):
    from . import X_AXIS, Y_AXIS
    pts = [(k, v) for k, v in s.points.items() if k != "O"]
    for axis, sign in ((Y_AXIS, np.array([-1, 1])), (X_AXIS, np.array([1, -1]))):
        for i, (ka, va) in enumerate(pts):
            for kb, vb in pts[i + 1:]:
                if s.status()["dof"] == 0:
                    return
                if np.linalg.norm(np.array(va) * sign - np.array(vb)) <= tol and np.linalg.norm(np.array(va) - np.array(vb)) > 2 * tol and _try(s, s.symmetric, ka, kb, axis):
                    kept.append(("symmetric", ka, kb))
                    break


# ---- Dimensions

def snap(value, steps=(5, 1, 0.5, 0.1), rel=0.02, max_shift=0.3):
    """The roundest number near enough to mean: within rel of the value and max_shift, coarsest step first."""
    v = abs(value)
    for step in steps:
        r = round(v / step) * step
        if r > 0 and abs(r - v) <= min(rel * v, max_shift):
            return math.copysign(r, value)
    return round(value, 3)


def auto_dimension(s, steps=(5, 1, 0.5, 0.1), rel=0.02, max_shift=0.3):
    """Dimensions till nothing's free, each a round number if one's near enough: radii, then lengths, then where things stand
    from the origin. Each must take a degree of freedom. Returns [(kind, id, value)]."""
    made = []
    d = s.design

    def add(kind, target, value, fn):
        rounded = snap(value, steps, rel, max_shift)
        if _try(s, fn, rounded):
            made.append((kind, str(target), rounded))
            return True
        return False

    if s.status()["dof"] == 0:
        return made
    curves = s.curves
    for c in curves:
        if c["type"] in ("circle", "arc") and not c.get("construction") and c.get("radius"):
            if c["type"] == "circle":
                add("diameter", c["id"], 2 * c["radius"], lambda v, cid=c["id"]: s.diameter(cid, "%g mm" % v))
            else:
                add("radius", c["id"], c["radius"], lambda v, cid=c["id"]: s.radius(cid, "%g mm" % v))
    pts = s.points

    def length_of(c):
        a, b = pts[c["p0"]], pts[c["p1"]]
        return math.hypot(b[0] - a[0], b[1] - a[1])

    for c in curves:
        if c["type"] == "line":
            add("length", c["id"], length_of(c), lambda v, cid=c["id"]: s.length(cid, "%g mm" % v))
    # What still floats: from the origin, horizontally and vertically.
    for _ in range(64):
        st = s.status()
        if st["dof"] == 0:
            break
        pts = s.points
        progress = False
        names = list(st.get("free_points") or [k for k in pts if k != "O"])
        for k in names:
            if k == "O" or k not in pts:
                continue
            x, y = pts[k]
            for orient, value in (("horizontal", x), ("vertical", y)):
                if abs(value) <= max_shift / 3:
                    if _try(s, (s.vertical if orient == "horizontal" else s.horizontal), k, "O"):
                        made.append(("on axis", k, 0.0))
                        progress = True
                    continue
                rounded = snap(abs(value), steps, rel, max_shift)
                if _try(s, lambda v, a=k, o=orient: s.distance("O", a, "%g mm" % v, orient=o), rounded):
                    made.append((orient, k, rounded))
                    progress = True
        if not progress:
            break
    return made


# ---- How close

def deviation(d, mesh, bodies=None, samples=50000):
    """Signed distance from the scan to the bodies, and back: {"mesh_to_body": {"median_mm", "p90_mm", "p99_mm", "max_mm", "rms_mm",
    "signed_mean_mm"}, "body_to_mesh": {...}}. Positive: outside the body."""
    ids = _other_bodies(d, mesh, bodies)
    out = {}
    a = np.frombuffer(_doc(d).mesh_distances(_body_id(d, mesh), json.dumps(ids), int(samples), True)[1], dtype=np.float32)
    b = np.frombuffer(_doc(d).mesh_distances(_body_id(d, mesh), json.dumps(ids), int(samples), False)[1], dtype=np.float32)
    out["mesh_to_body"] = dict(_stats(a), signed_mean_mm=float(a.mean()) if a.size else 0.0)
    out["body_to_mesh"] = dict(_stats(b), signed_mean_mm=float(b.mean()) if b.size else 0.0)
    return out


def _other_bodies(d, mesh, bodies):
    mid = _body_id(d, mesh)
    if bodies is None:
        return [b["id"] for b in d.bodies if b["id"] != mid and b.get("kind") != "mesh"]
    return [_body_id(d, b) for b in bodies]


def body_review(d, mesh, bodies=None, tolerance=0.3, places=6, samples=50000):
    """Where the bodies and the scan disagree, worst first: {"within": fraction, "places": [{"at", "worst_mm", "area_fraction", "kind":
    "too much" | "missing"}], "deviation": ...}. "missing": the scan is outside the body; "too much": the body is outside the scan."""
    ids = _other_bodies(d, mesh, bodies)
    mid = _body_id(d, mesh)
    found = []
    within = []
    for from_mesh, kind in ((True, "missing"), (False, "too much")):
        raw_points, raw = _doc(d).mesh_distances(mid, json.dumps(ids), int(samples), from_mesh)
        p = np.frombuffer(raw_points, dtype=np.float32).reshape(-1, 3)
        e = np.frombuffer(raw, dtype=np.float32)
        if not p.size:
            continue
        within.append(float(np.mean(np.abs(e) <= tolerance)))
        bad = np.abs(e) > tolerance
        if not bad.any():
            continue
        # Clusters of what's out, on a grid a few tolerances across (touching cells join).
        size = float(np.linalg.norm(p.max(0) - p.min(0)))
        cell = max(tolerance * 5, size / 60)
        keys = {}
        for q, v in zip(p[bad], e[bad]):
            keys.setdefault(tuple(np.floor(q / cell).astype(int)), []).append((q, v))
        seen = set()
        for start in keys:
            if start in seen:
                continue
            stack = [start]
            seen.add(start)
            members = []
            while stack:
                k = stack.pop()
                members += keys[k]
                for dx in (-1, 0, 1):
                    for dy in (-1, 0, 1):
                        for dz in (-1, 0, 1):
                            n = (k[0] + dx, k[1] + dy, k[2] + dz)
                            if n in keys and n not in seen:
                                seen.add(n)
                                stack.append(n)
            qs = np.array([m[0] for m in members])
            vs = np.array([m[1] for m in members])
            i = int(np.argmax(np.abs(vs)))
            found.append({"at": qs.mean(0).tolist(), "worst_at": qs[i].tolist(), "worst_mm": float(vs[i]), "area_fraction": len(members) / len(e), "kind": kind})
    found.sort(key=lambda f: -abs(f["worst_mm"]) * f["area_fraction"] ** 0.5)
    return {"within": min(within) if within else 1.0, "tolerance": tolerance, "places": found[:places]}


# ---- Shapes in the scan

def fit_plane(d, mesh, point=None, radius=None):
    """A plane through the scan's points (near a point, if given): {"origin", "normal", "rms"}."""
    p = _near(d, mesh, point, radius)
    c = p.mean(0)
    _, s, vt = np.linalg.svd(p - c, full_matrices=False)
    return {"origin": c.tolist(), "normal": vt[2].tolist(), "rms": float(s[2] / math.sqrt(len(p)))}


def _near(d, mesh, point, radius):
    v, _ = arrays(d, mesh)
    if point is None:
        return v
    q = np.asarray(point, float)
    if radius is None:
        radius = np.linalg.norm(v.max(0) - v.min(0)) / 10
    return v[np.linalg.norm(v - q, axis=1) <= radius]


def fit_cylinder(d, mesh, point, radius):
    """A cylinder in the scan near a point (searching within `radius` of it): {"center", "axis_dir", "radius", "rms"}."""
    p = _near(d, mesh, point, radius)
    if len(p) < 12:
        raise ValueError("too few points there")
    # Its axis: the direction the points' normals don't turn in. From the triangles' normals near it.
    normals = _normals_near(d, mesh, point, radius)
    _, _, vt = np.linalg.svd(normals, full_matrices=False)
    axis = vt[2]
    best = None
    for _ in range(8):
        x = np.cross(axis, [1, 0, 0] if abs(axis[0]) < 0.9 else [0, 1, 0])
        x /= np.linalg.norm(x)
        y = np.cross(axis, x)
        q = np.column_stack([p.dot(x), p.dot(y)])
        c, r = _fit_circle(q)
        e = np.linalg.norm(q - c, axis=1) - r
        # Trimmed: what doesn't belong to the wall (a floor it stands on) drops out.
        keep = np.abs(e) <= max(3 * np.median(np.abs(e)), 1e-6)
        if keep.sum() >= 12 and keep.sum() < len(p):
            p = p[keep]
        best = (c, r, e[keep], x, y)
    c, r, e, x, y = best
    centre = x * c[0] + y * c[1] + axis * p.dot(axis).mean()
    if axis[np.argmax(np.abs(axis))] < 0:
        axis = -axis
    return {"center": centre.tolist(), "axis_dir": axis.tolist(), "radius": float(r), "rms": float(np.sqrt(np.mean(e * e)))}


def _normals_near(d, mesh, point, radius):
    v, f = arrays(d, mesh)
    n = np.cross(v[f[:, 1]] - v[f[:, 0]], v[f[:, 2]] - v[f[:, 0]])
    c = v[f].mean(1)
    near = np.linalg.norm(c - np.asarray(point, float), axis=1) <= radius
    n = n[near]
    length = np.linalg.norm(n, axis=1, keepdims=True)
    return (n / np.maximum(length, 1e-30))[length[:, 0] > 1e-12]


def fit_sphere(d, mesh, point=None, radius=None):
    """{"center", "radius", "rms"}."""
    p = _near(d, mesh, point, radius)
    a = np.column_stack([2 * p, np.ones(len(p))])
    sol, *_ = np.linalg.lstsq(a, (p * p).sum(1), rcond=None)
    c = sol[:3]
    r = math.sqrt(sol[3] + c.dot(c))
    e = np.linalg.norm(p - c, axis=1) - r
    return {"center": c.tolist(), "radius": float(r), "rms": float(np.sqrt(np.mean(e * e)))}


# ---- Ideal shapes: named parameters, fitted through the sketch's own solver

def _curve_distance(s, points):
    """From each target point to the nearest curve of the sketch."""
    pts = s.points
    curves = [c for c in s.curves if not c.get("construction")]
    out = np.full(len(points), np.inf)
    for c in curves:
        if c["type"] == "line":
            a, b = np.array(pts[c["p0"]], float), np.array(pts[c["p1"]], float)
            ab = b - a
            t = np.clip((points - a).dot(ab) / max(ab.dot(ab), 1e-12), 0, 1)
            e = np.linalg.norm(points - (a + np.outer(t, ab)), axis=1)
        elif c["type"] in ("circle", "arc"):
            centre = np.array(pts[c["center"]], float)
            r = c.get("radius") or np.linalg.norm(np.array(pts[c.get("start", c["center"])], float) - centre)
            e = np.abs(np.linalg.norm(points - centre, axis=1) - r)
        else:
            continue
        out = np.minimum(out, e)
    return out


def fit_params(d, s, params, points, round_to=None, tol=0.3, bounds=None, iterations=25):
    """Named parameters set so the sketch runs through target points (u, v), by its own solver each time: robust least squares
    (points further than tol count less, so a stray doesn't drag it). round_to: then to a round number, if that's no more than tol / 2 worse.
    {"values", "p90_mm", "rms_mm", "iterations"}. The design is left at the result."""
    points = np.asarray(points, float)
    names = list(params)
    x = np.array([d.params[n] for n in names], float)
    lo = np.array([(bounds or {}).get(n, (None, None))[0] if (bounds or {}).get(n, (None, None))[0] is not None else -1e9 for n in names])
    hi = np.array([(bounds or {}).get(n, (None, None))[1] if (bounds or {}).get(n, (None, None))[1] is not None else 1e9 for n in names])

    def residual(values):
        d.set(**{n: "%.9g mm" % v for n, v in zip(names, values)})
        return _curve_distance(s, points)

    def weights(e):
        return np.where(np.abs(e) <= tol, 1.0, np.sqrt(tol / np.maximum(np.abs(e), 1e-12)))

    def huber(e):
        a = np.abs(e)
        return float(np.sum(np.where(a <= tol, 0.5 * a * a, tol * (a - 0.5 * tol))))

    with d.transaction("Fit parameters"):
        e = residual(x)
        cost = huber(e)
        damping = 1e-4
        done = 0
        for done in range(1, iterations + 1):
            w = weights(e)
            jac = np.zeros((len(points), len(x)))
            for j in range(len(x)):
                h = max(abs(x[j]) * 1e-3, 1e-2)
                probe = x.copy()
                probe[j] += h
                jac[:, j] = (residual(probe) - e) / h
            jw = jac * w[:, None]
            jtj = jac.T.dot(jw)
            g = jw.T.dot(e)
            improved = False
            for _ in range(8):
                step = np.linalg.solve(jtj + damping * np.diag(np.maximum(np.diag(jtj), 1e-9)), -g)
                trial = np.clip(x + step, lo, hi)
                try:
                    et = residual(trial)
                except OpError:
                    damping *= 10
                    continue
                c = huber(et)
                if c < cost:
                    improved = cost - c > 1e-9 * max(cost, 1e-12)
                    x, e, cost = trial, et, c
                    damping = max(damping * 0.3, 1e-8)
                    break
                damping *= 10
            if not improved:
                break
        final = residual(x)
        p90 = _p90(final)
        if round_to:
            rounded = np.round(x / round_to) * round_to
            er = residual(rounded)
            if _p90(er) <= p90 + tol / 2:
                x, final = rounded, er
                p90 = _p90(er)
            else:
                final = residual(x)
    return {"values": dict(zip(names, x.tolist())), "p90_mm": p90, "rms_mm": float(np.sqrt(np.mean(final * final))), "iterations": done}


# ---- Surfaces from regions of the scan

def surface(d, name, mesh, box=None, face=None, grid=None, smooth=0.01, extend=0.0):
    """A smooth surface through part of the scan, as a surface body: a box [[lo], [hi]] around it, or one of its faces (a topo
    index, after d.mesh_face_groups). It must be a height field over its own best plane, or the feature says so in d.errors.
    extend: past the region, as a fraction of its size, for trimming back to. A feature like any other; how close it came:
    deviation(d, mesh, bodies=[...])."""
    data = {"kind": "from_mesh", "mesh": _body_id(d, mesh), "smooth": float(smooth), "extend": float(extend)}
    if box is not None:
        data["box"] = [[float(v) for v in box[0]], [float(v) for v in box[1]]]
    if face is not None:
        data["face"] = int(face)
    if grid is not None:
        data["grid"] = int(grid)
    made = d._feature_result(d._add_feature("surface", name, data), False)
    return made


# ---- All of it, timed

def workflow(d, mesh, plane="XY", offset=0.0, height=None, symmetric=False, tolerance=None, name="scan"):
    """The whole road from a scan to a solid, for a prismatic part: inspect, fit the slice, extrude to the scan's height, review.
    {"inspect", "section", "review", "deviation", "seconds"}."""
    t0 = time.perf_counter()
    info = inspect(d, mesh)
    tol = tolerance if tolerance is not None else info["tolerance"]
    fit = fit_section(d, mesh, plane, name + " outline", offset=offset, tol=tol)
    s = fit["sketch"]
    if height is None:
        v, _ = arrays(d, mesh)
        height = float(np.round(v[:, 2].max() - v[:, 2].min(), 1))
    if symmetric:
        d.extrude(name + " body", s, height / 2, direction="symmetric")
    else:
        d.extrude(name + " body", s, height)
    dev = deviation(d, mesh)
    review = body_review(d, mesh, tolerance=max(tol, 0.1))
    return {"inspect": info, "section": {k: fit[k] for k in ("dof", "fit", "loops")}, "deviation": dev, "review": review, "seconds": time.perf_counter() - t0}

class _Text(str):
    """Text that shows as itself at the prompt (not as a quoted string with escapes)."""

    def __repr__(self):
        return str(self)


def help(name=None):
    """What cc.scan has, by group (one line each), or one tool in full (its docstring). The analysis tools' entries
    join here as their module adds its own dict."""
    import importlib
    import inspect as _inspect
    groups = []
    for mod, attr, title in (("cleancad.scan_sections", "HELP", "The profile road (sections, fitted sketches, members, fit numbers)"),
                             ("cleancad.scan_analysis", "ANALYSIS_HELP", "Reading the scan (analysis, elements, alignment, plan)"),
                             ("cleancad.scan_review", "REVIEW_HELP", "Checking the model against the scan, model checks, mesh cleanup")):
        try:
            entries = getattr(importlib.import_module(mod), attr, None)
        except ImportError:
            entries = None
        if entries:
            groups.append((title, entries))
    if name is not None:
        fn = globals().get(name)
        if fn is None:
            raise KeyError(f"cc.scan has no {name!r}")
        doc = _inspect.getdoc(fn) or ""
        try:
            sig = str(_inspect.signature(fn))
        except (TypeError, ValueError):
            sig = "(...)"
        return _Text(f"cc.scan.{name}{sig}\n\n{doc}")
    own = sorted(k for k, v in globals().items() if callable(v) and not k.startswith("_") and getattr(v, "__module__", "") == __name__
                 and k != "help")
    lines = ["Core: " + ", ".join(own)]
    for title, entries in groups:
        lines.append("")
        lines.append(title + ":")
        for k in sorted(entries):
            lines.append(f"  {k}: {entries[k]}")
    return _Text("\n".join(lines))


from .scan_review import *  # noqa: E402,F401,F403  checking the model against the scan, model checks, mesh cleanup
from .scan_sections import *  # noqa: E402,F401,F403  (the profile road: sections, fitted sketches, members, "fit" numbers)
from .scan_analysis import *  

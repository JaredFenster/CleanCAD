'CleanCAD regression coverage.'
import contextlib
import copy
import json
import math
import os
import struct
import zlib

import numpy as np

from . import _scanfit as F
from . import scan as _scan
from .design import OpError, Sketch, _Batch, _ex

_orig_auto_dimension = _scan.auto_dimension     # (cc.scan.auto_dimension becomes this module's, which calls it)

__all__ = ["plane_describe", "section_cut", "section_get", "section_fit", "section_render", "section_stack",
           "section_outline", "sections_kept", "sketch_fit", "sketch_candidates", "sketch_constrain", "sketch_rounds",
           "sketch_refit", "sketch_fit_report", "promote", "dims", "fit_loft_stations", "fit_section", "fit_closed_spline",
           "fit_outline", "fit_outline_symmetric", "outline_segments", "outline", "clearance_sketch", "fit_loft",
           "apply_fillets", "datum_plane", "datum_point", "auto_dimension", "nominal", "chain_scatter", "read_periodic",
           "d_section", "u_channel", "slab", "trace_spine", "fit_path", "fit_sweep", "tube_trace", "surface_fit", "surface_read",
           "trim", "network_suggest_creases", "fit_edge_round", "fit_draft_angle", "fit_cap_distance", "fit_value",
           "fit_record", "fitted_feature", "refit", "frame_of", "sketch_frame", "Frame"]

Frame = F.Frame
nominal = F.nominal
chain_scatter = F.chain_scatter
read_periodic = F.read_periodic
fit_closed_spline = F.fit_closed_spline
fit_outline = F.fit_outline
fit_outline_symmetric = F.fit_outline_symmetric
outline_segments = F.outline_segments
_r = F._r
_unit = F._unit

# One line each, for cc.scan.help(): {name: "category: what it does"}.
HELP = {
    "plane_describe": "sections: the sheet a plane takes (origin, normal, basisU / V, in words); a point's [u, v] on it",
    "section_cut": "sections: cut the scan with a plane, kept on the design by name; kind='shadow': its silhouette",
    "section_get": "sections: a section's chains as polylines (sheet or world), chosen / trimmed (within, skin, facing)",
    "section_fit": "sections: chains as lines / arcs / circles with residual, sigma, nominal, and candidate relations",
    "section_render": "sections: a PNG of a cut: scan points, bodies' cut, sketches on that plane, points off in red",
    "section_stack": "sections: cuts at several offsets, chains followed across them: tilt, draft, taper, round",
    "section_outline": "sections: one chain thinned to a polyline's corners (RDP), snapped level / plumb",
    "sections_kept": "sections: the sections kept on the design",
    "sketch_fit": "sketches: a sketch fitted to a cut (pieces keep their slice points), tangents held, candidates accepted",
    "sketch_candidates": "sketches: a fitted sketch's pieces with evidence, and the relations they nearly hold",
    "sketch_constrain": "sketches: add / remove relations on a fitted sketch, refitted to its slice points",
    "sketch_rounds": "sketches: corners the scan rounds, as tangent arcs fitted to the slice points (or a radius given)",
    "sketch_refit": "sketches: the sketch's pieces moved to their slice points, the relations held",
    "sketch_fit_report": "sketches: distances from points to the sketch's curves (median, p90, max)",
    "promote": "sketches: a sketch dimension made a named parameter",
    "dims": "sketches: the sketch's dimensions as a table",
    "fit_loft_stations": "features: a loft through stations, each a sketch fitted like the first; inner= a hollow member",
    "fit_section": "sketches: a slice as a constrained sketch; kind auto | outline | symmetric | spline | chain | circle | slot",
    "fit_closed_spline": "fitting: a closed loop as the fewest fit points of a closed spline within tol",
    "fit_outline": "fitting: an outline as lines and arcs (split and fit); fillets_max: small arcs as corners + fillets",
    "fit_outline_symmetric": "fitting: an outline symmetric about u = 0, half fitted and mirrored",
    "outline_segments": "fitting: the split-and-fit segmentation fit_outline uses",
    "outline": "sections: the scan's silhouette on a plane grown by a gap, as loops",
    "clearance_sketch": "sketches: a sketch whose outline clears the scan's silhouette by a gap",
    "fit_loft": "features: sections at levels along an axis, fitted (closed splines), lofted",
    "apply_fillets": "features: fillets a fit drew sharp (fillets_max) put back as fillet features",
    "datum_plane": "features: a construction plane tangent to the scan at a point",
    "datum_point": "features: a construction point on the scan nearest a point",
    "auto_dimension": "sketches: dimensions till nothing is free, round where the fit (points=) allows",
    "nominal": "numbers: the round value a designer would draw beside a measured one",
    "chain_scatter": "numbers: a chain's noise (the scatter about a local quadratic)",
    "read_periodic": "fitting: regular teeth along a chain: pitch, depth, riser, facet, envelopes",
    "d_section": "ideal: a symmetric D-section (flat top, equal corners, one bottom arc) with named parameters",
    "u_channel": "ideal: a U channel (round or flat end) with named parameters",
    "slab": "ideal: a uniform slab (square or round ends) with named parameters",
    "trace_spine": "members: a member's centreline, section centre to section centre, till the area jumps",
    "fit_path": "members: a tangent line / arc path sketch through 3D points (a spine)",
    "fit_sweep": "members: one profile fitted to sections along a path and swept",
    "tube_trace": "members: follow a tube through the scan; its route as straights and bends; path= draws it",
    "surface_fit": "surfaces: a fitted surface: a smooth sheet on a box of the scan (cc.scan.surface), with its rms / max",
    "surface_read": "surfaces: how close a surface feature sits to the scan",
    "trim": "surfaces: sheets / bodies / planes closed into a solid against the scan (boundary fill, cells inside the scan)",
    "network_suggest_creases": "surfaces: the scan's sharp ridges and folds traced as candidate curves",
    "fit_edge_round": "numbers: a fillet's radius / a chamfer's distance read off the scan across model edges",
    "fit_draft_angle": "numbers: a draft angle read off the scan on planar faces",
    "fit_cap_distance": "numbers: where the scan caps a sketch's profile along its normal (extrude to the scan)",
    "fit_value": "numbers: a feature field given as 'fit' measured, with value / sigma / nominal / used",
    "refit": "numbers: a feature's 'fit' numbers read off the scan again (d.refit)",
    "fit_record": "numbers: a measurement with its nominal, sigmas and the number to use",
    "fitted_feature": "numbers: fillet / chamfer / draft / extrude built with a number read off the scan (radius='fit', ...)",
    "frame_of": "sections: a plane reference as a Frame (origin, u, v, normal; to_uv / to_world)",
    "sketch_frame": "sections: the Frame a sketch lies on",
}


# =========================================================================== meshes

def _mesh_id(d, mesh=None):
    if mesh is None:
        ms = [b for b in d.bodies if b.get("kind") == "mesh"]
        if not ms:
            raise ValueError("the design has no mesh body (d.import_file a scan first) or give mesh=")
        return ms[0]["id"]
    return _scan._body_id(d, mesh)


def _arrays(d, body):
    return _scan.arrays(d, body)


def _cut(V, Fc, fr, max_step=0.5):
    """Chains where a sheet cuts a mesh: [{"uv" (n, 2), "closed", "raw", "normals"}], longest first (closed chains without
    the repeated end point). Each chain runs with the outside of the material on its right (an outer loop counter-clockwise),
    from the triangles' winding; "normals" are those outward directions in [u, v]. Points come every max_step mm at
    least; raw marks the mesh's own crossings (the independent data that sigmas count)."""
    if not len(Fc):
        return []
    n = fr.n
    h = (V - fr.o) @ n
    h = np.where(np.abs(h) < 1e-10, 1e-10, h)
    s = h[Fc] > 0
    cnt = s.sum(1)
    tri = np.flatnonzero((cnt == 1) | (cnt == 2))
    if not len(tri):
        return []
    T = Fc[tri]
    S = s[tri]
    ea, eb = np.array([0, 1, 2]), np.array([1, 2, 0])
    cross = S[:, ea] != S[:, eb]
    idx = np.argsort(~cross, axis=1, kind="stable")[:, :2]
    rows = np.arange(len(T))[:, None]
    i0, j0 = T[rows, ea[idx]], T[rows, eb[idx]]
    hi, hj = h[i0], h[j0]
    t = hi / (hi - hj)
    P = V[i0] + t[..., None] * (V[j0] - V[i0])
    nv = len(V)
    keys = np.minimum(i0, j0).astype(np.int64) * nv + np.maximum(i0, j0)
    Nt = np.cross(V[T[:, 1]] - V[T[:, 0]], V[T[:, 2]] - V[T[:, 0]])
    m = Nt - np.outer(Nt @ n, n)
    dv = P[:, 1] - P[:, 0]
    flip = (np.cross(dv, n) * m).sum(1) < 0
    P[flip] = P[flip][:, ::-1]
    keys[flip] = keys[flip][:, ::-1]
    start = {}
    for k, key in enumerate(keys[:, 0].tolist()):
        start.setdefault(key, k)
    ends = set(keys[:, 1].tolist())
    used = np.zeros(len(keys), bool)
    loops = []
    order = [k for k in range(len(keys)) if keys[k, 0] not in ends] + list(range(len(keys)))
    for k0 in order:
        if used[k0]:
            continue
        chain = [P[k0, 0]]
        k = k0
        closed = False
        while True:
            used[k] = True
            chain.append(P[k, 1])
            nxt = start.get(int(keys[k, 1]))
            if nxt is None:
                break
            if nxt == k0:
                closed = True
                break
            if used[nxt]:
                break
            k = nxt
        W = np.asarray(chain)
        uv = fr.to_uv(W)
        if closed:
            uv = uv[:-1]
        keep = np.r_[True, np.linalg.norm(np.diff(uv, axis=0), axis=1) > 1e-9]
        uv = uv[keep]
        if len(uv) < 2:
            continue
        loops.append((uv, closed and len(uv) >= 3))
    out = []
    for uv, closed in loops:
        Q = np.vstack([uv, uv[:1]]) if closed else uv
        D, raw = _densify_mask(Q, max_step)
        if closed:
            D, raw = D[:-1], raw[:-1]
        out.append({"uv": D, "closed": closed, "raw": raw, "normals": _normals_of(D, closed)})
    out.sort(key=lambda c: -F._length(c["uv"], c["closed"]))
    return out


def _densify_mask(P, max_step):
    seg = np.linalg.norm(np.diff(P, axis=0), axis=1)
    k = np.maximum(1, np.ceil(seg / max_step).astype(int))
    pts, raw = [P[:1]], [np.array([True])]
    for i in range(len(seg)):
        t = np.arange(1, k[i] + 1)[:, None] / k[i]
        pts.append(P[i] + t * (P[i + 1] - P[i]))
        r = np.zeros(k[i], bool)
        r[-1] = True
        raw.append(r)
    return np.vstack(pts), np.concatenate(raw)


def _normals_of(uv, closed):
    """Outward in-plane normals of an oriented chain (outside on its right)."""
    if len(uv) < 2:
        return np.zeros((len(uv), 2))
    tg = (np.roll(uv, -1, 0) - np.roll(uv, 1, 0)) if closed else np.gradient(uv, axis=0)
    tg /= np.maximum(np.linalg.norm(tg, axis=1), 1e-12)[:, None]
    return np.c_[tg[:, 1], -tg[:, 0]]


def _pip(q, poly):
    """Even-odd: is point q inside the polygon?"""
    x, y = q
    P = np.asarray(poly, float)
    x1, y1 = P[:, 0], P[:, 1]
    x2, y2 = np.roll(x1, -1), np.roll(y1, -1)
    cond = (y1 > y) != (y2 > y)
    with np.errstate(divide="ignore", invalid="ignore"):
        xi = x1 + (y - y1) * (x2 - x1) / (y2 - y1)
    return bool(np.sum(cond & (x < xi)) % 2)


def _pip_many(Q, poly):
    poly = np.asarray(poly, float)
    x, y = Q[:, 0], Q[:, 1]
    inside = np.zeros(len(Q), bool)
    x1, y1 = poly[:, 0], poly[:, 1]
    x2, y2 = np.roll(x1, -1), np.roll(y1, -1)
    for a, b, c, e in zip(x1, y1, x2, y2):
        cond = (b > y) != (e > y)
        with np.errstate(divide="ignore", invalid="ignore"):
            xi = a + (y - b) * (c - a) / (e - b)
        inside ^= cond & (x < xi)
    return inside


# =========================================================================== frames

STD = {"XY": ((1, 0, 0), (0, 1, 0)), "XZ": ((1, 0, 0), (0, 0, 1)), "YZ": ((0, 1, 0), (0, 0, 1))}
_STD_AXIS = {"XY": 2, "XZ": 1, "YZ": 0}
_NEXT_AXIS = {0: 1, 1: 2, 2: 0}


def _nearest_std_u(n):
    best = max(STD, key=lambda k: abs(n[_STD_AXIS[k]]))
    u = np.asarray(STD[best][0], float)
    u = u - (u @ n) * n
    if np.linalg.norm(u) < 1e-6:
        u = np.asarray(STD[best][1], float)
        u = u - (u @ n) * n
    return _unit(u)


def _from_normal(origin, n, desc, foot=True):
    n = _unit(n)
    u = _nearest_std_u(n)
    v = np.cross(n, u)
    o = n * (np.asarray(origin, float) @ n) if foot else np.asarray(origin, float)
    return Frame(o, u, v, "plane", None, desc)


def _probe_frame(d, target):
    """A plane reference's sketch frame, read off a sketch made on it in a fork: four small triangles' profiles, their
    sheet and world places."""
    cache = d.__dict__.setdefault("_scan_frames", {})
    key = json.dumps(target, sort_keys=True, default=str)
    if key in cache:
        return cache[key]
    from .variants import fork
    f = fork(d)
    r = f._add_feature("sketch", None, {"plane": target, "points": {}, "curves": [], "constraints": [], "dimensions": []})
    s = Sketch(f, r["id"])
    for cx, cy in ((3, 3), (40, 3), (3, 40), (40, 40)):
        s.polyline((cx, cy), (cx + 2, cy), (cx, cy + 2), closed=True)
    pr = s.profiles()
    if len(pr) < 3:
        raise ValueError("can't read the frame of plane %r" % (target,))
    A = np.array([[p["at"][0], p["at"][1], 1.0] for p in pr])
    W = np.array([p["world"] for p in pr], float)
    sol, *_ = np.linalg.lstsq(A, W, rcond=None)
    fr = Frame(sol[2], sol[0], sol[1], "plane", None, "plane %s" % (target,))
    cache[key] = fr
    return fr


def _axis_of(d, axis):
    """(point, unit direction) of an axis: 'X' | 'Y' | 'Z', (point, direction), a construction axis, a sketch line ref."""
    if isinstance(axis, str) and axis.upper() in ("X", "Y", "Z"):
        return np.zeros(3), np.eye(3)["XYZ".index(axis.upper())]
    if isinstance(axis, (tuple, list)) and len(axis) == 2 and np.size(axis[0]) == 3:
        return np.asarray(axis[0], float), _unit(axis[1])
    if isinstance(axis, str):
        for a in d.info().get("axes", []):
            if axis in (a.get("id"), a.get("name")):
                return np.asarray(a["origin"], float), _unit(a.get("direction") or a.get("dir"))
    if isinstance(axis, dict) and "sketch" in axis and "curve" in axis:
        s = d.sketch_of(axis["sketch"])
        fr = sketch_frame(d, s)
        c = next(c for c in s.curves if c["id"] == axis["curve"])
        a, b = s.points[c["p0"]], s.points[c["p1"]]
        W = fr.to_world([a, b])
        return W[0], _unit(W[1] - W[0])
    if isinstance(axis, dict) and axis.get("type") == "line" and "ends" in axis:
        e = np.asarray(axis["ends"], float)
        return e[0], _unit(e[1] - e[0])
    raise KeyError("no axis %r (X / Y / Z, (point, direction), a construction axis, a sketch line)" % (axis,))


def frame_of(d, plane, offset=None, up=None):
    """The sheet of a plane reference (see plane_describe)."""
    fr = _frame0(d, plane, offset)
    if up is not None:
        a = np.eye(3)["xyz".index(str(up).lower()[-1])]
        u = np.cross(a, fr.n)
        if np.linalg.norm(u) < 1e-6:
            raise ValueError("up %r runs along the plane's normal" % up)
        u = _unit(u)
        fr = Frame(fr.o, u, np.cross(fr.n, u), fr.kind, None, fr.desc + ", up %s" % up)
    return fr


def _frame0(d, plane, offset):
    off = float(offset or 0.0)
    if isinstance(plane, Frame):
        return plane.shifted(off) if off else plane
    if isinstance(plane, Sketch):
        fr = sketch_frame(d, plane)
        return fr.shifted(off) if off else fr
    if isinstance(plane, dict) and "section" in plane:
        return _frame0(d, _section(d, plane["section"])["frame"], offset)
    if isinstance(plane, dict) and "sketch" in plane and len(plane) == 1:
        return _frame0(d, d.sketch_of(plane["sketch"]), offset)
    if isinstance(plane, str) and plane.upper().lstrip("-") in STD and plane.upper().lstrip("-") == plane.lstrip("-"):
        name = plane.lstrip("-")
        u, v = STD[name]
        k = _STD_AXIS[name]
        if plane.startswith("-"):
            u = tuple(-np.asarray(u, float))
        o = np.zeros(3)
        o[k] = off          # the coordinate itself (XZ's normal is -Y, but Y = offset)
        return Frame(o, u, v, "world", plane if not off and not plane.startswith("-") else None,
                     "%s at %s = %g" % (name, "XYZ"[k], off))
    if isinstance(plane, dict) and "axis" in plane and ("angleDeg" in plane or "angle" in plane):
        p, a = _axis_of(d, plane["axis"])
        ang = math.radians(float(plane.get("angleDeg", plane.get("angle", 0.0))))
        k = int(np.argmax(np.abs(a)))
        if a[k] < 0:
            a = -a
        e0 = np.eye(3)[_NEXT_AXIS[k]]
        e0 = _unit(e0 - (e0 @ a) * a)
        e1 = np.cross(a, e0)
        u = math.cos(ang) * e0 + math.sin(ang) * e1
        fr = Frame(p, u, a, "radial", None, "radial about %s at %s deg" % (plane["axis"], _r(math.degrees(ang), 3)))
        return fr.shifted(off) if off else fr
    if isinstance(plane, dict) and "frame" in plane:
        f = plane["frame"]
        n = _unit(f["normal"])
        x = _unit(f["x"])
        fr = Frame(f["origin"], x, np.cross(n, x), "plane", None, "frame")
        return fr.shifted(off) if off else fr
    if isinstance(plane, dict) and "origin" in plane and "normal" in plane:
        fr = _from_normal(plane["origin"], plane["normal"], "plane through %s" % (_r(plane["origin"], 3),), foot=False)
        if plane.get("x_dir") is not None:
            u = np.asarray(plane["x_dir"], float)
            u = _unit(u - (u @ fr.n) * fr.n)
            fr = Frame(fr.o, u, np.cross(fr.n, u), "plane", None, fr.desc)
        return fr.shifted(off) if off else fr
    if isinstance(plane, (tuple, list)) and len(plane) == 2 and np.size(plane[0]) == 3:
        fr = _from_normal(plane[0], plane[1], "plane through %s" % (_r(plane[0], 3),), foot=False)
        return fr.shifted(off) if off else fr
    if isinstance(plane, str):
        secs = _sections(d)
        if plane in secs:
            fr = secs[plane]["frame"]
            return fr.shifted(off) if off else fr
        for f in d._definition()["features"]:
            if plane in (f["id"], f["name"]) and f["type"] == "sketch":
                return _frame0(d, Sketch(d, f["id"]), offset)
    if isinstance(plane, dict) and plane.get("type") == "plane" and "dir" in plane and "c" in plane:
        fr = _probe_frame(d, d._target(plane))
        return fr.shifted(off) if off else fr
    fr = _probe_frame(d, d._target(plane))
    return fr.shifted(off) if off else fr


def sketch_frame(d, sketch):
    """The frame a sketch of the design lies on (its coordinates in the world)."""
    s = sketch if isinstance(sketch, Sketch) else d.sketch_of(sketch)
    pl = s._data()["plane"]
    if isinstance(pl, str) and pl in STD:
        u, v = STD[pl]
        return Frame(np.zeros(3), u, v, "sketch", pl, "sketch %s" % s.name)
    if isinstance(pl, dict) and "frame" in pl:
        f = pl["frame"]
        n, x = _unit(f["normal"]), _unit(f["x"])
        return Frame(f["origin"], x, np.cross(n, x), "sketch", None, "sketch %s" % s.name)
    fr = _probe_frame(d, pl)
    return Frame(fr.o, fr.u, fr.v, "sketch", None, "sketch %s" % s.name)


def plane_describe(d, plane, point=None, offset=None, up=None):
    """The sheet a sketch or section on a plane takes, before anything is made on it: origin ([0, 0]), normal (the way an
    extrude goes, positive offsets), basisU, basisV (world = origin + u * basisU + v * basisV), and the same in words. plane:
    'XY' | 'XZ' | 'YZ' (offset = the coordinate), a construction plane, a planar face, a section, a sketch, {"origin",
    "normal"[, "x_dir"]}, {"axis", "angleDeg"} (a radial half-section: u out along the radius, v up the axis). up 'x' | 'y'
    | 'z' turns the sheet so v runs up that axis. point (world) comes back as {"at": [u, v], "above": mm off the plane}."""
    fr = frame_of(d, plane, offset, up)
    out = fr.info()
    out["what"] = fr.desc
    if point is not None:
        out["point"] = {"at": _r(fr.to_uv(point)[0]), "above": _r(fr.height(point)[0])}
    return out


# =========================================================================== kept sections

def _sections(d):
    return d.__dict__.setdefault("_scan_sections", {})


def sections_kept(d):
    """The sections kept on the design (this session): {name: {"plane", "chains", "mesh", "kind"}}."""
    return {k: {"plane": v["frame"].info(), "chains": len(v["chains"]), "mesh": v["mesh"], "kind": v["kind"]}
            for k, v in _sections(d).items()}


def _section(d, name):
    if isinstance(name, dict):
        return name
    secs = _sections(d)
    if name not in secs:
        raise KeyError("no section %r (have %s)" % (name, ", ".join(secs) or "none"))
    return secs[name]


def section_cut(d, mesh=None, across="XY", offset=None, name=None, kind="cut", up=None, play=1.0):
    """Cut the scan with a plane and keep the cut on the design as a named section. across: 'XY' | 'XZ' | 'YZ' (offset = the
    coordinate), a construction plane, a face, {"axis": 'Z' | (point, dir), "angleDeg"} (a half-section through an axis),
    {"origin", "normal"}, a sketch; offset slides it along its normal. up turns the sheet. kind 'shadow': the whole scan
    projected onto the plane (its silhouette, grown by play mm) instead of a cut. Returns {"section", "plane", "chains",
    "closed", "lengths", "bounds"}."""
    mid = _mesh_id(d, mesh)
    fr = frame_of(d, across, offset if kind == "cut" else None, up)
    V, Fc = _arrays(d, mid)
    if kind == "shadow":
        loops = _outline_loops(V, fr, gap=play, Fc=Fc)
        chains = [{"uv": L, "closed": True, "raw": None, "normals": _normals_of(L, True)} for L in loops]
    else:
        chains = _cut(V, Fc, fr)
    secs = _sections(d)
    if name is None:
        i = len(secs) + 1
        while "Section %d" % i in secs:
            i += 1
        name = "Section %d" % i
    secs[name] = {"name": name, "frame": fr, "chains": chains, "mesh": mid, "kind": kind, "across": across, "offset": offset}
    allp = np.concatenate([c["uv"] for c in chains]) if chains else np.zeros((0, 2))
    out = {"section": name, "plane": fr.info(), "chains": len(chains), "closed": sum(c["closed"] for c in chains),
           "lengths": [round(F._length(c["uv"], c["closed"]), 2) for c in chains[:12]],
           "bounds": {"min": _r(allp.min(0)), "max": _r(allp.max(0))} if len(allp) else None}
    if not chains:
        out["warning"] = "the plane misses the scan"
    return out


def _resolve_section(d, section=None, plane=None, mesh=None, offset=None, up=None):
    if section is not None:
        sec = _section(d, section)
        if offset or up:
            mid = _mesh_id(d, mesh or sec.get("mesh"))
            fr = frame_of(d, sec["frame"], offset, up)
            V, Fc = _arrays(d, mid)
            return {"name": None, "frame": fr, "chains": _cut(V, Fc, fr), "mesh": mid, "kind": "cut"}
        return sec
    if plane is None:
        raise ValueError("give a section or a plane")
    mid = _mesh_id(d, mesh)
    fr = frame_of(d, plane, offset, up)
    V, Fc = _arrays(d, mid)
    return {"name": None, "frame": fr, "chains": _cut(V, Fc, fr), "mesh": mid, "kind": "cut"}


def _choose(sec, chains=None, within=None, skin=None, facing=None, close_gaps=None, min_length=None, max_length=None,
            closed_only=False, max_chains=None, clip=True):
    """The section's chains picked and trimmed as the read tools take them: (chains, info)."""
    fr = sec["frame"]
    cs = [dict(c, index=i) for i, c in enumerate(sec["chains"])]
    info = {"leftOut": {}}
    if chains is not None:
        if isinstance(chains, int):
            chains = [chains]
        bad = [i for i in chains if not 0 <= i < len(cs)]
        if bad:
            raise IndexError("no chain %s (the section has %d)" % (bad, len(cs)))
        cs = [cs[i] for i in chains]
    if close_gaps:
        cs, info["bridged"] = F._close_gaps(cs, float(close_gaps))
        for c in cs:
            if c.get("normals") is None or len(c["normals"]) != len(c["uv"]):
                c["normals"] = _normals_of(c["uv"], c["closed"])
    if within is not None:
        masks = [F._box_mask(fr, c["uv"], within) for c in cs]
        keep = [(c, mk) for c, mk in zip(cs, masks) if mk.any()]
        if clip:
            cs = _split_by([c for c, _ in keep], [mk for _, mk in keep], "within")
        else:
            cs = [c for c, _ in keep]
        if not cs:
            allp = np.concatenate([c["uv"] for c in sec["chains"]]) if sec["chains"] else np.zeros((1, 2))
            raise ValueError("within catches nothing: the cut spans u %.2f..%.2f, v %.2f..%.2f on the sheet" % (
                allp[:, 0].min(), allp[:, 0].max(), allp[:, 1].min(), allp[:, 1].max()))
    if skin or facing:
        allS = F._segments_of(cs)
        masks = []
        for c in cs:
            N = c.get("normals")
            if N is None or len(N) != len(c["uv"]):
                N = _normals_of(c["uv"], c["closed"])
            mk = np.ones(len(c["uv"]), bool)
            if skin:
                hits = F._ray_hits(c["uv"], N, allS, eps=0.05)
                mk &= ~hits if skin == "outer" else hits
            if facing:
                dd = _unit(facing["dir"] if isinstance(facing, dict) else facing)
                lim = math.cos(math.radians(facing.get("withinDeg", 60) if isinstance(facing, dict) else 60))
                mk &= (N @ dd) >= lim
            masks.append(F._smooth_mask(mk, c["uv"], c["closed"]))
        cs = _split_by(cs, masks, skin or "facing")
    keep = []
    for c in cs:
        L = F._length(c["uv"], c["closed"])
        why = None
        if min_length and L < min_length:
            why = "minLength"
        elif max_length and L > max_length:
            why = "maxLength"
        elif closed_only and not c["closed"]:
            why = "closedOnly"
        if why:
            info["leftOut"][why] = info["leftOut"].get(why, 0) + 1
        else:
            keep.append(c)
    keep.sort(key=lambda c: -F._length(c["uv"], c["closed"]))
    if max_chains and len(keep) > max_chains:
        info["leftOut"]["maxChains"] = len(keep) - max_chains
        keep = keep[:max_chains]
    return keep, info


def _split_by(chains, masks, why):
    out = []
    for ci, (c, mk) in enumerate(zip(chains, masks)):
        if mk.all():
            out.append(c)
            continue
        for i0, i1, _whole in F._runs(mk, c["closed"]):
            seg = F._take(c["uv"], i0, i1)
            if len(seg) < 3:
                continue
            run = dict(c.get("run") or {}, chain=c.get("index", ci), **{"from": i0, "to": i1, "by": why})
            nc = dict(c, uv=seg, closed=False, run=run)
            for k in ("raw", "normals"):
                if c.get(k) is not None:
                    nc[k] = F._take(c[k], i0, i1)
            out.append(nc)
    return out


def section_get(d, section, chains=None, space="sheet", limit=4000, skin=None, facing=None, within=None, close_gaps=None):
    """A section's chains as polylines: per chain its points in order ([u, v] on the sheet, or space 'world' / 'both'),
    closed, length, points, bounds, with the plane. At most limit points over all chains (every k-th kept: step). chains:
    indices; skin 'outer' | 'inner' keeps one skin of a thin wall; facing {"dir": [u, v], "withinDeg": 60} the points whose
    way out of the material lies within withinDeg of dir; within {"min": [u, v], "max"} or {"world": {"min", "max"}} a box;
    close_gaps mm joins chain ends that near. Changes nothing."""
    sec = _section(d, section)
    cs, info = _choose(sec, chains, within, skin, facing, close_gaps)
    limit = int(min(max(limit, 2), 50000))
    total = sum(len(c["uv"]) for c in cs)
    step = max(1, int(math.ceil(total / limit)))
    fr = sec["frame"]
    out = []
    for c in cs:
        uv = c["uv"][::step]
        row = {"index": c.get("index"), "closed": c["closed"], "length": _r(F._length(c["uv"], c["closed"]), 3),
               "points": len(uv), "bounds": {"min": _r(c["uv"].min(0)), "max": _r(c["uv"].max(0))}}
        if space in ("sheet", "both"):
            row["uv"] = np.round(uv, 4).tolist()
        if space in ("world", "both"):
            row["world"] = np.round(fr.to_world(uv), 4).tolist()
        for k in ("run", "joined"):
            if k in c:
                row[k] = c[k]
        out.append(row)
    res = {"section": sec.get("name"), "plane": fr.info(), "chains": out, "step": step}
    res.update({k: v for k, v in info.items() if v})
    return res


# =========================================================================== section_fit

def section_fit(d, section=None, chains=None, detail=0.5, tolerance=None, candidates=True, brief=False, net=None, limit=60,
                arcs=None, within=None, skin=None, facing=None, close_gaps=None, min_length=None, max_length=None,
                closed_only=False, max_chains=12, periodic=False, plane=None, mesh=None, offset=None, up=None,
                simplify=True, smooth=True):
    """A section's chains cut into the lines and arcs they are, without making a sketch: per chain its pieces in order (a
    line by its ends, length, angleDeg from +u, leanDeg off the nearest sheet axis; an arc by centre, radius, start and
    sweep; a circle), each also in world, with residual, sigma and nominal, and candidates: the relations the pieces nearly
    hold (off / sigma / sigmas, under ~2 inside the scan's noise) with the constraints ready to add (piece ids
    "c<chain>p<k>", their points ".a" ".b" ".c"). detail 0..1 (0: few long pieces, 1: every small feature); tolerance mm
    (default 8 x the chain's scatter, at least 0.3); simplify / smooth (joints the scan runs through smoothly drawn tangent;
    per chain tangentJoints, kinks, collinearPieces); arcs=n: each chain as n arcs; within, skin, facing, close_gaps,
    min_length, max_length, closed_only, max_chains choose chains; periodic=True reads regular teeth instead. section: a kept
    one, or plane= (offset=, up=) for a cut of its own. Changes nothing."""
    sec = _resolve_section(d, section, plane, mesh, offset, up)
    cs, info = _choose(sec, chains, within, skin, facing, close_gaps, min_length, max_length, closed_only,
                       None if chains is not None else max_chains)
    fr = sec["frame"]
    rows = []
    for ci, c in enumerate(cs):
        label = "c%d" % ci
        row = {"chain": c.get("index", ci), "id": label, "closed": c["closed"], "points": len(c["uv"]),
               "length": _r(F._length(c["uv"], c["closed"]), 3)}
        for k in ("run", "joined", "bridged"):
            if k in c:
                row[k] = c[k]
        if len(c["uv"]) < 6 or F._length(c["uv"], c["closed"]) < 0.5:
            row["skipped"] = "too short to fit"
            rows.append(row)
            continue
        if periodic:
            row["periodic"] = F.read_periodic(c["uv"], c["closed"], fr, normals=c.get("normals"))
            rows.append(row)
            continue
        try:
            fit = F.fit_pieces(c["uv"], c["closed"], tolerance, detail, arcs, raw=c.get("raw"), simplify=simplify,
                               smooth=smooth)
        except ValueError as e:
            row["skipped"] = str(e)
            rows.append(row)
            continue
        pcs = fit["pieces"]
        row["scatter"], row["tolerance"] = _r(fit["scatter"]), _r(fit["tolerance"])
        pdesc = []
        for k, pc in enumerate(pcs):
            F._evidence(pc, fit["scatter"])
            pid = "%sp%d" % (label, k)
            pc["id"] = pid
            pc["chain"], pc["closed_chain"] = label, c["closed"]
            pc["refs"] = {"a": pid + ".a", "b": pid + ".b", "c": pid + ".c"}
            pdesc.append(F.piece_report(pc, fr, pid, brief))
        n = len(pcs)
        if c["closed"] and n > 1:
            for k in range(n):
                pcs[(k + 1) % n]["refs"]["a"] = pcs[k]["refs"]["b"]
        else:
            for k in range(n - 1):
                pcs[k + 1]["refs"]["a"] = pcs[k]["refs"]["b"]
        row["pieces"] = pdesc
        if fit.get("joints"):
            row["tangentJoints"] = sum(1 for j in fit["joints"] if j["tangent"])
            for k in ("kinks", "collinearPieces"):
                if fit.get(k):
                    row[k] = [dict(x, pieces=["%sp%d" % (label, i) for i in x["pieces"]]) for x in fit[k]]
        allr = np.concatenate([F._dist(pc, pc["pts"]) for pc in pcs])
        row["residual"] = {"rms": _r(np.sqrt(np.mean(allr ** 2))), "max": _r(np.abs(allr).max()), "points": int(len(allr))}
        row["_pieces"] = pcs
        rows.append(row)
    if candidates and not brief and not periodic:
        for row in rows:
            pcs = row.pop("_pieces", None)
            if not pcs:
                continue
            nb = set()
            n = len(pcs)
            for k in range(n if row["closed"] else n - 1):
                if n > 1:
                    nb.add(frozenset((pcs[k]["id"], pcs[(k + 1) % n]["id"])))
            row["candidates"] = F.find_candidates(F._cand_view(pcs), net, nb, limit=limit)
    for row in rows:
        row.pop("_pieces", None)
    out = {"section": sec.get("name"), "plane": fr.info(), "chains": rows}
    allp = np.concatenate([c["uv"] for c in sec["chains"]]) if sec["chains"] else None
    if allp is not None:
        out["bounds"] = {"min": _r(allp.min(0)), "max": _r(allp.max(0))}
    out.update({k: v for k, v in info.items() if v})
    return out


# =========================================================================== fitted sketches: their slice points

class _Undo(Exception):
    pass


@contextlib.contextmanager
def _trial(s):
    """An edit to try on a sketch: if the block raises, the sketch's data is put back as it was. Unlike an aborted
    transaction (which undoes all of an enclosing one too) it works inside a transaction."""
    saved = copy.deepcopy(s._data())
    try:
        yield
    except BaseException:
        cur = s._data()
        patch = {k: v for k, v in saved.items() if k != "plane" and cur.get(k) != v}
        patch.update({k: None for k in cur if k not in saved})
        if patch:
            s.design._op("feature.edit", feature=s.id, data=patch)
        raise


_orig_try = _scan._try


def _try_nested(s, fn, *args):
    """cc.scan's _try (a constraint kept only if it solves and takes a degree of freedom), able to run inside a
    transaction: there, a refused one is taken back with _trial, not by aborting (which would undo the enclosing one)."""
    if not s.design._doc.in_transaction:
        return _orig_try(s, fn, *args)
    before = s.status()
    if before["dof"] == 0:
        return False
    try:
        with _trial(s):
            fn(*args)
            now = s.status()
            if not now["solved"] or now["dof"] >= before["dof"] or len(now.get("redundant") or []) > len(before.get("redundant") or []):
                raise _Undo()
    except (_Undo, OpError, ValueError):
        return False
    return True


_scan._try = _try_nested     # (apply_intent / auto_dimension then work inside the tools' transactions)


def _sk(d, sketch):
    if isinstance(sketch, Sketch):
        return sketch
    return d.sketch_of(sketch)


def _slices(s):
    """{curve id: (n, 2) array}: each fitted piece's slice points, kept in the sketch's data ("fit")."""
    rec = s._data().get("fit") or {}
    return {k: np.asarray(v, float).reshape(-1, 2) for k, v in (rec.get("slices") or {}).items()}


def _fit_meta(s):
    return dict((s._data().get("fit") or {}).get("meta") or {})


def _save_slices(s, slices, meta=None, extra=None, most=240):
    """Kept with the sketch (undoable, saved with the design): at most `most` points a piece, to 0.1 um."""
    rec = dict(s._data().get("fit") or {})
    live = {c["id"] for c in s.curves}
    out = {}
    for k, Q in slices.items():
        if k not in live or Q is None or not len(Q):
            continue
        Q = np.asarray(Q, float)
        if len(Q) > most:
            Q = Q[np.linspace(0, len(Q) - 1, most).round().astype(int)]
        out[k] = np.round(Q, 4).tolist()
    rec["slices"] = out
    if meta is not None:
        rec["meta"] = {k: v for k, v in meta.items() if k in live}
    if extra:
        rec.update(extra)
    s.design._op("feature.edit", feature=s.id, data={"fit": rec})


def _real_curves(s, kinds=("line", "arc", "circle")):
    return [c for c in s.curves if c["type"] in kinds and not c.get("construction") and "." not in c["id"]]


def _xy(pts, pid):
    return np.asarray(pts[pid], float)


def _arc_ends(c, pts):
    C = _xy(pts, c["center"])
    a, b = _xy(pts, c["start"]), _xy(pts, c["end"])
    r = float(np.linalg.norm(a - C))
    a0 = math.atan2(a[1] - C[1], a[0] - C[0])
    sw = (math.atan2(b[1] - C[1], b[0] - C[0]) - a0) % (2 * math.pi)
    return C, r, a0, sw or 2 * math.pi


def _curve_poly(c, pts, step_deg=3.0):
    """A sketch curve as a polyline (sketch coordinates)."""
    t = c["type"]
    if t == "line":
        return np.array([pts[c["p0"]], pts[c["p1"]]], float)
    if t == "circle":
        C, r = _xy(pts, c["center"]), float(c["radius"])
        a = np.linspace(0, 2 * math.pi, int(360 / step_deg) + 1)
        return C + r * np.c_[np.cos(a), np.sin(a)]
    if t == "arc":
        C, r, a0, sw = _arc_ends(c, pts)
        a = a0 + np.linspace(0, sw, max(3, int(math.degrees(sw) / step_deg) + 1))
        return C + r * np.c_[np.cos(a), np.sin(a)]
    if t == "ellipse":
        C, M = _xy(pts, c["center"]), _xy(pts, c["major"])
        A = float(np.linalg.norm(M - C))
        e = (M - C) / max(A, 1e-12)
        B = float(c.get("minor", c.get("minor_radius", A)))
        a = np.linspace(0, 2 * math.pi, int(360 / step_deg) + 1)
        return C + A * np.cos(a)[:, None] * e + B * np.sin(a)[:, None] * np.array([-e[1], e[0]])
    if t in ("spline", "fit_spline"):
        P = np.array([pts[p] for p in c.get("points", []) if p in pts], float)
        if t == "fit_spline" and len(P) >= 3:
            closed = c["points"][0] == c["points"][-1]
            if closed:
                return F.catmull_closed(P[:-1])
            ext = np.vstack([2 * P[0] - P[1], P, 2 * P[-1] - P[-2]])
            seg = []
            tt = np.linspace(0, 1, 12, endpoint=False)[:, None]
            for i in range(1, len(ext) - 2):
                p0, p1, p2, p3 = ext[i - 1], ext[i], ext[i + 1], ext[i + 2]
                seg.append(0.5 * (2 * p1 + (-p0 + p2) * tt + (2 * p0 - 5 * p1 + 4 * p2 - p3) * tt ** 2 +
                                  (-p0 + 3 * p1 - 3 * p2 + p3) * tt ** 3))
            return np.vstack(seg + [P[-1:]])
        return P
    if t == "conic":
        A, B, X = _xy(pts, c["start"]), _xy(pts, c["end"]), _xy(pts, c["apex"])
        tt = np.linspace(0, 1, 40)[:, None]
        return (1 - tt) ** 2 * A + 2 * tt * (1 - tt) * X + tt ** 2 * B
    return np.zeros((0, 2))


def _piece_of_curve(c, pts, slices=None, meta=None):
    """A sketch curve as a fitted-piece dict (geometry; its slice points and evidence when it has them)."""
    pc = {"id": c["id"], "kind": c["type"]}
    if c["type"] == "line":
        a, b = _xy(pts, c["p0"]), _xy(pts, c["p1"])
        pc.update(a=a, b=b, p=(a + b) / 2, d=_unit(b - a) if np.linalg.norm(b - a) > 1e-12 else np.array([1.0, 0.0]),
                  refs={"a": c["p0"], "b": c["p1"]})
    elif c["type"] == "circle":
        pc.update(c=_xy(pts, c["center"]), r=float(c["radius"]), refs={"c": c["center"]})
    else:
        C, r, a0, sw = _arc_ends(c, pts)
        pc.update(c=C, r=r, a=_xy(pts, c["start"]), b=_xy(pts, c["end"]), start=a0, sweep=sw, ccw=True,
                  refs={"c": c["center"], "a": c["start"], "b": c["end"]})
    Q = (slices or {}).get(c["id"])
    if Q is not None and len(Q) >= 3:
        pc["pts"] = np.asarray(Q, float)
        m = (meta or {}).get(c["id"]) or {}
        if m.get("n_raw") is not None:
            pc["n_raw"] = m["n_raw"]
        F._evidence(pc, m.get("scatter", 0.003))
    return pc


def _ends_of(c):
    if c["type"] == "line":
        return [c["p0"], c["p1"]]
    if c["type"] == "arc":
        return [c["start"], c["end"]]
    return []


def _neighbours(curves):
    ends = {}
    for c in curves:
        for p in _ends_of(c):
            ends.setdefault(p, []).append(c["id"])
    nb = set()
    for cs in ends.values():
        for i in range(len(cs)):
            for j in range(i + 1, len(cs)):
                nb.add(frozenset((cs[i], cs[j])))
    return nb


def _held(s, cons):
    """Is every constraint of a candidate already in the sketch?"""
    data = s._data()
    have = {(c["type"], frozenset(c["refs"])) for c in data.get("constraints", [])}
    for c in cons:
        if isinstance(c, dict):
            if any(k["type"] == c["dim"] and sorted(k["refs"]) == sorted(c["refs"]) for k in data.get("dimensions", [])):
                continue
            return False
        if (c[0], frozenset(c[1:])) not in have:
            return False
    return True


def _apply(s, e):
    """A candidate's constraint (a [kind, ref, ...] list) or dimension ({"dim", "refs", "expr"}) into the sketch."""
    if isinstance(e, dict):
        return s._dimension(e["dim"], list(e["refs"]), e["expr"], e.get("orient"))
    return s._constrain(e[0], *e[1:])


def _sketch_cands(s, net=None, limit=60, pieces=None):
    pts = s.points
    slices, meta = _slices(s), _fit_meta(s)
    curves = [c for c in _real_curves(s) if pieces is None or c["id"] in pieces]
    pcs = [_piece_of_curve(c, pts, slices, meta) for c in curves]
    at = {}
    for pc in pcs:
        for k in ("a", "b"):
            if k in pc.get("refs", {}):
                at.setdefault(pc["refs"][k], []).append(pc)
    for pc in pcs:
        if pc["kind"] != "line" or "s" not in pc:
            continue
        for k, sk in (("a", "sa"), ("b", "sb")):
            other = [o for o in at.get(pc["refs"][k], []) if o is not pc]
            if other:
                pc[sk] = F._joint_sigma(pc, other[0], pc[k], max(pc["s"], 0.003))
    view = F._cand_view(pcs)
    for v in view:
        v["chain"] = "sketch"
    cands = F.find_candidates(view, net, _neighbours(curves), limit=10 ** 6)
    out = []
    for c in cands:
        if c["off"] is not None and abs(c["off"]) < 1e-6:
            continue
        if _held(s, c["constraints"]):
            continue
        out.append(c)
    return out[:limit], pcs


def sketch_candidates(d, sketch, net=None, limit=60, pieces=None):
    """A fitted sketch's pieces read for the design behind them: per line / arc / circle its evidence (residual, sigma,
    nominal, from the slice points a fit left on it) and the relations the pieces come within the net of ({"angleDeg": 5,
    "mm": 1}) that the sketch doesn't hold yet, each with off, sigma, sigmas and its constraints ready for
    sketch_constrain(add=...). Changes nothing."""
    s = _sk(d, sketch)
    fr = sketch_frame(d, s)
    cands, pcs = _sketch_cands(s, net, limit, pieces)
    return {"sketch": s.name, "pieces": [F.piece_report(pc, fr, pc["id"]) for pc in pcs], "candidates": cands}


def _geom(s):
    pts = s.points
    g = {}
    for c in _real_curves(s):
        if c["type"] == "line":
            g[c["id"]] = ("line", _xy(pts, c["p0"]), _xy(pts, c["p1"]))
        elif c["type"] == "circle":
            g[c["id"]] = ("circ", _xy(pts, c["center"]), float(c["radius"]))
        else:
            C, r, _, _ = _arc_ends(c, pts)
            g[c["id"]] = ("circ", C, r)
    return g


def _moves(s, before):
    """How far each piece left where its curve was (a joint sliding along it is none)."""
    pts = s.points
    out = {}
    for c in _real_curves(s):
        old = before.get(c["id"])
        if old is None:
            continue
        P = _curve_poly(c, pts)
        if old[0] == "line":
            dv = _unit(old[2] - old[1]) if np.linalg.norm(old[2] - old[1]) > 1e-12 else np.array([1.0, 0.0])
            e = np.abs((P - old[1])[:, 1] * dv[0] - (P - old[1])[:, 0] * dv[1])
        else:
            e = np.abs(np.linalg.norm(P - old[1], axis=1) - old[2])
        out[c["id"]] = float(e.max())
    return out


def _limits(pcs_by_id, meta, floor):
    lim = {}
    for cid, pc in pcs_by_id.items():
        sm = F._sig_mm(pc) if pc.get("sigma") else None
        rms = (pc.get("residual") or {}).get("rms") or 0.0
        sc = (meta.get(cid) or {}).get("scatter", floor)
        lim[cid] = max(3 * (sm or 0.0), rms, sc, floor)
    return lim


def _slice_fit(s, slices=None):
    slices = _slices(s) if slices is None else slices
    pts = s.points
    by = {c["id"]: c for c in _real_curves(s, ("line", "arc", "circle", "fit_spline", "spline", "ellipse", "conic"))}
    errs = []
    for cid, Q in slices.items():
        c = by.get(cid)
        if c is None or not len(Q):
            continue
        if c["type"] in ("line", "arc", "circle"):
            errs.append(np.abs(F._dist(_piece_of_curve(c, pts), Q)))     # off the piece's own line / circle
        else:
            errs.append(F.polyline_distance(Q, _curve_poly(c, pts, 1.0)))
    if not errs:
        return None
    e = np.concatenate(errs)
    return {"rms": _r(np.sqrt(np.mean(e ** 2))), "max": _r(e.max()), "points": int(len(e))}


def _solve_state(s):
    st = s.status()
    return {"ok": bool(st["solved"]) and not st.get("failed"), "dof": st["dof"], "redundant": st.get("redundant") or [],
            "failed": st.get("failed") or [], "fit": _slice_fit(s)}


def sketch_refit(d, sketch, rounds=2):
    """The sketch's pieces moved to where their slice points put them, its constraints and dimensions held: each piece's
    best line / circle through its points, joints where neighbours meet, then solved (the solver keeps every relation,
    moving as little as it can from there). Returns {"solve", "moved"}."""
    s = _sk(d, sketch)
    base = _geom(s)
    _refit(s, _slices(s), rounds)
    return {"sketch": s.name, "solve": _solve_state(s), "moved": {k: _r(v) for k, v in _moves(s, base).items() if v > 1e-4}}


def _refit(s, slices, rounds=2):
    if not slices:
        return
    dims = s._data().get("dimensions", [])
    held_r = {r for k in dims if k["type"] in ("radius", "diameter") and not k.get("driven") for r in k["refs"]}
    for _ in range(rounds):
        pts = s.points
        curves = _real_curves(s)
        fits = {}
        for c in curves:
            Q = slices.get(c["id"])
            if Q is None or len(Q) < (2 if c["type"] == "line" else 4):
                continue
            if c["type"] == "line":
                p, dv = F._fit_line(Q)
                fits[c["id"]] = {"kind": "line", "p": p, "d": dv}
            else:
                pc = _piece_of_curve(c, pts)
                cc_, rr = F._fit_circle(Q, (pc["c"], pc["r"]))
                if not np.isfinite(rr) or rr <= 0:
                    continue
                fits[c["id"]] = {"kind": "arc", "c": cc_, "r": rr}
        if not fits:
            return
        ends = {}
        for c in curves:
            for p in _ends_of(c):
                ends.setdefault(p, []).append(c["id"])
        move = {}
        for pid, cs in ends.items():
            if pid == "O" or "." in pid:
                continue
            f = [fits[c] for c in cs if c in fits]
            q = _xy(pts, pid)
            if len(f) >= 2:
                J, _how = F._meet(f[0], f[1], q, 1e9)
            elif len(f) == 1:
                J = F._foot(f[0], q)
            else:
                continue
            move[pid] = [float(J[0]), float(J[1])]
        patch = {}
        for c in curves:
            if c["type"] in ("arc", "circle") and c["id"] in fits and c["center"] != "O" and "." not in c["center"]:
                C = fits[c["id"]]["c"]
                move[c["center"]] = [float(C[0]), float(C[1])]
                if c["type"] == "circle" and c["id"] not in held_r:
                    patch[c["id"]] = {"radius": float(fits[c["id"]]["r"])}
        args = {"move": move}
        if patch:
            args["patch"] = patch
        # Kept only if the pieces sit closer to their points than before (the solver's compromise between the free fits
        # and the relations can be worse than where they were).
        was = _slice_fit(s, slices)
        try:
            with _trial(s):
                s._edit("Refit", **args)
                now = _slice_fit(s, slices)
                st = s.status()
                if not st["solved"] or st.get("failed") or (was and now and now["rms"] > was["rms"] * 1.0001 + 1e-7):
                    raise _Undo()
        except (_Undo, OpError):
            return


def _try_relation(s, cons, base, limits, max_move, refit=True):
    """A candidate's constraints added; kept if the sketch still solves, nothing new is redundant, and refitted to its slice
    points no piece moves past its limit. Returns (status, moves): accepted | conflict | implied | moved."""
    before = s.status()
    result = {}
    try:
        with _trial(s):
            for c in cons:
                _apply(s, c)
            st = s.status()
            if not st["solved"] or len(st.get("failed") or []) > len(before.get("failed") or []):
                result["status"] = "conflict"
                raise _Undo()
            if len(st.get("redundant") or []) > len(before.get("redundant") or []):
                result["status"] = "implied"
                raise _Undo()
            if refit:
                _refit(s, _slices(s), 1)
            mv = _moves(s, base)
            over = {k: v for k, v in mv.items() if v > (max_move if max_move is not None else limits.get(k, np.inf))}
            if over:
                result["status"] = "moved"
                result["moved"] = {k: _r(v) for k, v in over.items()}
                raise _Undo()
            result["moves"] = mv
    except _Undo:
        return result["status"], result.get("moved")
    except (OpError, ValueError, KeyError):
        return "conflict", None
    return "accepted", result.get("moves")


def _accept(s, acc, net=None):
    sig = float(acc.get("sigmas", 2.0))
    kinds = acc.get("kinds")
    max_move = acc.get("maxMoveMm", acc.get("max_move"))
    cands, pcs = _sketch_cands(s, net, limit=10 ** 6)
    by_id = {pc["id"]: pc for pc in pcs}
    meta = _fit_meta(s)
    floor = max([(meta.get(k) or {}).get("scatter", 0.0) for k in by_id] + [0.003])
    limits = _limits(by_id, meta, floor)
    base = _geom(s)
    accepted, left = [], []
    for c in cands:
        row = {"kind": c["kind"], "pieces": c["pieces"], "off": c["off"], "unit": c["unit"], "sigmas": c["sigmas"],
               "constraints": c["constraints"]}
        if kinds and c["kind"] not in kinds:
            continue
        if c["sigmas"] is None or c["sigmas"] > sig:
            left.append(dict(row, why="sigmas"))
            continue
        if _held(s, c["constraints"]):
            continue
        status, mv = _try_relation(s, c["constraints"], base, limits, max_move)
        if status == "accepted":
            accepted.append(row)
        else:
            r = dict(row, why=status)
            if mv:
                r["moved"] = mv
            left.append(r)
    moved = {k: _r(v) for k, v in _moves(s, base).items() if v > 1e-4}
    out = {"accepted": accepted, "left": left,
           "moves": {"limitMm": _r(max_move) if max_move is not None else {k: _r(v) for k, v in limits.items()}}}
    kinds_moved = {}
    for r in left:
        if r["why"] == "moved":
            kinds_moved.setdefault(r["kind"], []).append(max(r["moved"].values()))
    if kinds_moved:
        out["note"] = "; ".join("%s left as moved (up to %.3f mm): maxMoveMm=%.2f takes them" % (k, max(v), max(v) * 1.05)
                                for k, v in kinds_moved.items())
    return out, moved


def sketch_constrain(d, sketch, add=(), remove=(), refit=True):
    """Add (and / or remove) relations on a fitted sketch, then refit its pieces to their slice points with every relation
    held (a blend made tangent sits where the scan says). add: constraints as candidates give them ([kind, ref, ...] lists;
    {"dim": kind, "refs", "expr"} for dimensions); remove: constraint lists or ids. Returns {"solve": {ok, dof, redundant,
    fit}, "moved": {piece: mm}, "added", "refused", "removed"}."""
    s = _sk(d, sketch)
    base = _geom(s)
    removed = []
    with d.transaction("Constrain " + s.name):
        cons = s._data().get("constraints", [])
        gone = []
        for e in remove:
            if isinstance(e, str):
                gone += [c["id"] for c in cons if c["id"] == e]
            else:
                key = (e[0], frozenset(e[1:]))
                gone += [c["id"] for c in cons if (c["type"], frozenset(c["refs"])) == key]
        if gone:
            removed = [c for c in cons if c["id"] in gone]
            s.delete(*gone)
        added, refused = [], []
        for e in add:
            before = s.status()
            try:
                with _trial(s):
                    _apply(s, e)
                    st = s.status()
                    if not st["solved"] or len(st.get("redundant") or []) > len(before.get("redundant") or []):
                        raise _Undo()
                added.append(e)
            except _Undo:
                refused.append({"constraint": e, "why": "redundant (the sketch implies it already, or over-constrains)"})
            except OpError as x:
                refused.append({"constraint": e, "why": "conflict: %s" % x})
        if refit:
            _refit(s, _slices(s))
    return {"sketch": s.name, "solve": _solve_state(s), "added": added, "refused": refused, "removed": removed,
            "moved": {k: _r(v) for k, v in _moves(s, base).items() if v > 1e-4}}


# --------------------------------------------------------------------------- drawing pieces

def _draw_pieces(s, pieces, closed):
    """Fitted pieces into a sketch in one edit, joints shared. Returns [(curve id, piece)]."""
    b = _Batch(s)
    n = len(pieces)
    if n == 1 and pieces[0]["kind"] == "circle":
        pc = pieces[0]
        c, _ = b.point((float(pc["c"][0]), float(pc["c"][1])))
        cid = b.curve("circle", False, center=c, radius=float(pc["r"]))
        ids = b.send("Fit circle")["ids"]
        return [(ids[cid], pc)]
    joints = [b.point((float(pc["a"][0]), float(pc["a"][1])))[0] for pc in pieces]
    end = joints[0] if closed else b.point((float(pieces[-1]["b"][0]), float(pieces[-1]["b"][1])))[0]
    made = []
    for t, pc in enumerate(pieces):
        a = joints[t]
        e = joints[t + 1] if t + 1 < n else end
        if pc["kind"] == "line":
            cid = b.curve("line", False, p0=a, p1=e)
        else:
            c, _ = b.point((float(pc["c"][0]), float(pc["c"][1])))
            cid = b.curve("arc", False, center=c, start=a, end=e) if pc.get("ccw", True) else \
                b.curve("arc", False, center=c, start=e, end=a)
        made.append((cid, pc))
    ids = b.send("Fit pieces")["ids"]
    return [(ids[cid], pc) for cid, pc in made]


def _hold_tangents(s, pairs):
    """Tangent constraints on the joints the fit drew tangent (the chain holds them already, so nothing moves); any the
    sketch refuses (conflict / redundant) are left off. Returns {"held": n, "refused": [[a, b], ...]}."""
    d = s.design
    kinds = {c["id"]: c["type"] for c in s.curves}
    have = {("tangent", frozenset(c["refs"])) for c in s._data().get("constraints", [])}
    todo = [(a, b) for a, b in pairs if a != b and ("tangent", frozenset((a, b))) not in have
            and not (kinds.get(a) == kinds.get(b) == "line")]
    if not todo:
        return {"held": 0, "refused": []}
    before = s.status()
    try:
        with _trial(s):
            b = _Batch(s)
            for x, y in todo:
                b.con("tangent", x, y)
            b.send("Tangents")
            st = s.status()
            if not st["solved"] or len(st.get("redundant") or []) > len(before.get("redundant") or []) or st.get("failed"):
                raise _Undo()
        return {"held": len(todo), "refused": []}
    except (_Undo, OpError):
        pass
    held, refused = 0, []
    for x, y in todo:
        before = s.status()
        try:
            with _trial(s):
                s.tangent(x, y)
                st = s.status()
                if not st["solved"] or len(st.get("redundant") or []) > len(before.get("redundant") or []):
                    raise _Undo()
            held += 1
        except (_Undo, OpError):
            refused.append([x, y])
    return {"held": held, "refused": refused}


def _new_sketch(d, name, fr):
    """A new sketch whose coordinates are the frame's: on a coordinate plane by name, else on the frame itself."""
    if fr.ref in STD and np.allclose(fr.o, 0):
        return d.sketch(name, fr.ref)
    r = d._add_feature("sketch", name, {"plane": fr.plane(), "points": {}, "curves": [], "constraints": [], "dimensions": []})
    return Sketch(d, r["id"])


def _find_sketch(d, name):
    for f in d._definition()["features"]:
        if name in (f["id"], f["name"]):
            if f["type"] != "sketch":
                raise ValueError("%r is a %s, not a sketch" % (name, f["type"]))
            return Sketch(d, f["id"])
    return None


def _pick_chains(cs, which, fr, sc_of):
    """fit.chains: 'all' | 'largest' | [i] | {"at": [u, v] | [x, y, z]}."""
    if which in (None, "all"):
        return [(c, {}) for c in cs]
    if which == "largest":
        closed = [c for c in cs if c["closed"]]
        c = max(closed, key=lambda c: abs(F._area(c["uv"]))) if closed else max(cs, key=lambda c: F._length(c["uv"], c["closed"]))
        return [(c, {"pickedBy": "largest"})]
    if isinstance(which, dict) and "at" in which:
        at = np.asarray(which["at"], float)
        q = fr.to_uv(at)[0] if at.size == 3 else at
        best = None
        for c in cs:
            dd = float(F.polyline_distance(q[None], c["uv"], c["closed"])[0])
            if dd <= max(3 * sc_of(c), 0.3) and (best is None or dd < best[0]):
                best = (dd, c)
        enclosing = [c for c in cs if c["closed"] and _pip(q, c["uv"])]
        if best:
            c, how = best[1], "on"
        elif enclosing:
            c, how = min(enclosing, key=lambda c: abs(F._area(c["uv"]))), "round"
        else:
            c, how = min(cs, key=lambda c: float(np.linalg.norm(c["uv"] - q, axis=1).min())), "nearest"
        return [(c, {"pickedBy": how, "area": _r(abs(F._area(c["uv"])) if c["closed"] else 0.0, 2),
                     "enclosing": len(enclosing)})]
    idx = [which] if isinstance(which, int) else list(which)
    by = {c.get("index"): c for c in cs}
    out = []
    for i in idx:
        if i not in by:
            raise IndexError("no chain %d here (have %s)" % (i, sorted(by)))
        out.append((by[i], {}))
    return out


def _spline_into(s, uv, closed, n):
    """A chain as one fit spline through n points, its points fixed (a closed one smooth through its start)."""
    b = _Batch(s)
    if closed:
        P = np.asarray(F.fit_closed_spline(uv, n_points=int(n))["segments"][0]["points"], float)
        pids = [b.point((float(p[0]), float(p[1])))[0] for p in P]
        t = P[1] - P[-1]
        h = 0.25 * t
        h0 = b.point(tuple(float(x) for x in P[0] + h))[0]
        h1 = b.point(tuple(float(x) for x in P[0] - h))[0]
        cid = b.curve("fit_spline", False, points=pids + [pids[0]], handle0=h0, handle1=h1)
        fixed = pids + [h0, h1]
    else:
        Q = F._resample(uv, False, max(F._length(uv, False) / 400, 0.05))
        k = max(1, len(Q) // 60)
        if k > 1:
            ker = np.ones(2 * k + 1) / (2 * k + 1)
            Qs = np.c_[np.convolve(np.pad(Q[:, 0], k, mode="edge"), ker, "valid"),
                       np.convolve(np.pad(Q[:, 1], k, mode="edge"), ker, "valid")]
            Qs[0], Qs[-1] = Q[0], Q[-1]
        else:
            Qs = Q
        P = Qs[np.linspace(0, len(Qs) - 1, int(n)).round().astype(int)]
        pids = [b.point((float(p[0]), float(p[1])))[0] for p in P]
        cid = b.curve("fit_spline", False, points=pids)
        fixed = pids
    for p in fixed:
        b.con("fix", p)
    ids = b.send("Fit spline")["ids"]
    return [ids[cid]]


def _loops_of(s, ids=None):
    """The sketch's chains of real lines / arcs / circles, in order: [([(cid, reversed)], closed)], largest first."""
    curves = [c for c in _real_curves(s) if ids is None or c["id"] in ids]
    pts = s.points
    out = []
    for c in curves:
        if c["type"] == "circle":
            out.append(([(c["id"], False)], True))
    links = [c for c in curves if c["type"] != "circle"]
    ends = {}
    for c in links:
        for p in _ends_of(c):
            ends.setdefault(p, []).append(c)
    seen = set()
    for c0 in links:
        if c0["id"] in seen:
            continue
        # walk back to an end of degree 1 (an open chain), else start here
        comp, stack = [], [c0]
        while stack:
            c = stack.pop()
            if c["id"] in seen:
                continue
            seen.add(c["id"])
            comp.append(c)
            for p in _ends_of(c):
                stack += [o for o in ends[p] if o["id"] not in seen]
        deg = {}
        for c in comp:
            for p in _ends_of(c):
                deg[p] = deg.get(p, 0) + 1
        start = next((p for p, k in deg.items() if k == 1), _ends_of(comp[0])[0])
        closed = all(k == 2 for k in deg.values())
        order, at, used = [], start, set()
        while True:
            nxt = [o for o in ends[at] if o["id"] not in used and o in comp]
            if not nxt:
                break
            c = nxt[0]
            used.add(c["id"])
            a, e = _ends_of(c)
            rev = a != at
            order.append((c["id"], rev))
            at = a if rev else e
        out.append((order, closed))
    by = {c["id"]: c for c in curves}

    def area(lp):
        P = _loop_polygon(lp[0], by, pts)
        return abs(F._area(P)) if lp[1] and len(P) > 2 else 0.0
    out.sort(key=lambda lp: -area(lp))
    return out, by


def _loop_polygon(order, by, pts):
    P = []
    for cid, rev in order:
        Q = _curve_poly(by[cid], pts)
        P.append(Q[::-1] if rev else Q)
    return np.vstack(P) if P else np.zeros((0, 2))


def _fit_like(s, tpl, uv, closed, iters=3):
    """A chain fitted with a template sketch's pieces in the same order: the template's largest loop (or chain) copied
    (pieces and relations, no dimensions), placed on the chain by its centroid and size, its pieces given the chain's points
    nearest them, refitted under the copied relations."""
    loops, by = _loops_of(tpl)
    if not loops:
        raise ValueError("the template sketch has no loop or chain")
    order, t_closed = loops[0]
    tp = tpl.points
    poly = _loop_polygon(order, by, tp)
    c_t, c_n = F._centroid(poly, t_closed), F._centroid(uv, closed)
    if t_closed and closed:
        sc = math.sqrt(abs(F._area(uv)) / max(abs(F._area(poly)), 1e-9))
    else:
        sc = F._length(uv, closed) / max(F._length(poly, False), 1e-9)

    def T(p):
        q = c_n + sc * (np.asarray(p, float) - c_t)
        return (float(q[0]), float(q[1]))
    b = _Batch(s)
    pmap = {"O": "O"}
    cmap = {"X": "X", "Y": "Y"}
    ids = [cid for cid, _ in order]
    for cid in ids:
        c = by[cid]
        for k in ("p0", "p1", "center", "start", "end"):
            if k in c and c[k] not in pmap:
                pmap[c[k]] = b.point(T(tp[c[k]]))[0]
    for cid in ids:
        c = by[cid]
        f = {k: pmap[c[k]] for k in ("p0", "p1", "center", "start", "end") if k in c}
        if c["type"] == "circle":
            f["radius"] = float(c["radius"]) * sc
        cmap[cid] = b.curve(c["type"], False, **f)
    copied = 0
    for con in tpl._data().get("constraints", []):
        refs = con["refs"]
        if all(r in pmap or r in cmap for r in refs):
            b.con(con["type"], *[pmap.get(r, cmap.get(r)) for r in refs])
            copied += 1
    real = b.send("Fit like")["ids"]
    new_ids = [real[cmap[c]] for c in ids]
    Q = F._resample(uv, closed, max(F._length(uv, closed) / 1500, 0.1))
    slices = {}
    for _ in range(iters):
        pts = s.points
        cur = {c["id"]: c for c in s.curves}
        D = np.stack([F.polyline_distance(Q, _curve_poly(cur[c], pts)) for c in new_ids], 1)
        own = np.argmin(D, axis=1)
        slices = {c: Q[own == k] for k, c in enumerate(new_ids)}
        _refit(s, slices, 1)
    rev = bool(closed and t_closed and (F._area(poly) > 0) != (F._area(uv) > 0))
    return new_ids, slices, {"like": True, "copied": {"pieces": len(new_ids), "relations": copied},
                             "map": dict(zip(ids, new_ids)), "reversed": rev, "scale": _r(sc)}


def _as_piece(c, pts, rev):
    if c["type"] == "line":
        a, b = _xy(pts, c["p0"]), _xy(pts, c["p1"])
        if rev:
            a, b = b, a
        return {"kind": "line", "p": a, "d": _unit(b - a), "s": a, "e": b}
    C = _xy(pts, c["center"])
    if c["type"] == "circle":
        return {"kind": "circle", "c": C, "r": float(c["radius"])}
    a, b = _xy(pts, c["start"]), _xy(pts, c["end"])
    return {"kind": "arc", "c": C, "r": float(np.linalg.norm(a - C)), "s": b if rev else a, "e": a if rev else b, "rev": rev}


def _inset_loop(src, order, by, by_amt, inward, dst):
    """One closed loop moved in by `by_amt` (out, inward=False): lines square to themselves, arcs concentric, joints where the
    moved pieces meet; tangent / level / plumb / parallel relations among them copied."""
    pts = src.points
    poly = _loop_polygon(order, by, pts)
    ccw = F._area(poly) > 0
    left = ccw if inward else not ccw
    pcs = [_as_piece(by[cid], pts, rev) for cid, rev in order]
    b = _Batch(dst)
    if len(pcs) == 1 and pcs[0]["kind"] == "circle":
        pc = pcs[0]
        r = pc["r"] - by_amt if inward else pc["r"] + by_amt
        if r <= 0:
            raise ValueError("inset by %g closes the circle (R%g)" % (by_amt, pc["r"]))
        c, _ = b.point((float(pc["c"][0]), float(pc["c"][1])))
        cid = b.curve("circle", False, center=c, radius=float(r))
        return [b.send("Inset")["ids"][cid]]
    moved = []
    for pc in pcs:
        if pc["kind"] == "line":
            nl = np.array([-pc["d"][1], pc["d"][0]])
            sh = (nl if left else -nl) * by_amt
            moved.append({"kind": "line", "p": pc["p"] + sh, "d": pc["d"], "s": pc["s"] + sh, "e": pc["e"] + sh})
        else:
            centre_left = not pc["rev"]
            sgn = 1.0 if centre_left == left else -1.0
            r = pc["r"] - by_amt * sgn
            if r <= 0:
                raise ValueError("inset by %g closes an arc (R%.3f)" % (by_amt, pc["r"]))
            moved.append(dict(pc, r=r))
    n = len(moved)
    J = [F._meet(moved[t - 1], moved[t], pcs[t]["s"], max(5 * by_amt, 2.0))[0] for t in range(n)]
    pids = [b.point((float(q[0]), float(q[1])))[0] for q in J]
    tmp = []
    for t, pc in enumerate(moved):
        A, B = pids[t], pids[(t + 1) % n]
        if pc["kind"] == "line":
            tmp.append(b.curve("line", False, p0=A, p1=B))
        else:
            c, _ = b.point((float(pc["c"][0]), float(pc["c"][1])))
            tmp.append(b.curve("arc", False, center=c, start=B, end=A) if pc["rev"] else
                       b.curve("arc", False, center=c, start=A, end=B))
    mp = dict(zip([cid for cid, _ in order], tmp))
    for con in src._data().get("constraints", []):
        if con["type"] in ("tangent", "horizontal", "vertical", "parallel", "perpendicular", "concentric") and \
                all(r in mp for r in con["refs"]):
            b.con(con["type"], *[mp[r] for r in con["refs"]])
    ids = b.send("Inset")["ids"]
    return [ids[t] for t in tmp]


def _inset(dst, src, by_amt):
    loops, by = _loops_of(src)
    closed = [lp for lp in loops if lp[1]]
    out = []
    for k, (order, _c) in enumerate(closed):
        out += _inset_loop(src, order, by, by_amt, k == 0, dst)
    return out


def sketch_fit(d, name, section=None, plane=None, mesh=None, fit=None, inset=None, dimension=False, offset=None, up=None):
    """A sketch fitted to the scan's cut, the profile road in one call: the chains of a section (or of a cut at plane) cut
    into lines and arcs as section_fit reads them, drawn with shared joints, each piece keeping its slice points (in the
    sketch's data, "fit": for refits, candidates and rounds). Into a new sketch `name` on the section's plane, or added to the
    existing sketch `name`. fit (all optional):
      chains: 'all' (default) | 'largest' | [i] | {"at": [u, v] | [x, y, z]} (the chain on the point, else the smallest
              closed one round it, else the nearest);
      within {"min", "max"} | {"world": {...}}, skin 'outer' | 'inner', facing {"dir", "withinDeg"}, closeGaps mm;
      detail, tolerance, arcs (n arcs a chain), spline (n fit points: one fit spline, its points fixed);
      simplify, smooth (joints the scan runs through smoothly drawn tangent and held by tangent constraints: "tangent"
              {held, refused}; each row's kinks / collinearPieces name the corners and near-collinear lines left);
      level: mm along the normal: the scan cut there, laid on this sketch (another level of a stacked part);
      like: a sketch whose pieces (in the same order, with their relations) are fitted to the chain instead;
      accept {"sigmas": 2, "kinds": [...], "maxMoveMm"}: candidates within sigmas become constraints, nearest first, each
              kept only if the sketch still solves with nothing new redundant and, refitted, no piece moves past maxMoveMm
              (default per piece: 3 sigma, at least its residual and the scatter); accept: accepted / left (why: sigmas |
              conflict | implied | moved).
    inset {"by", "of"}: the closed profile of another sketch (or this one) moved in by `by`: an inner twin. dimension=True
    dimensions it to dof 0 (round values where the slice points allow). Returns {"sketch", "fitted", "tangent", "accept",
    "moved", "solve" {ok, dof, redundant, fit {rms, max}}}."""
    fit = dict(fit or {})
    if fit.get("share"):
        raise ValueError("fit.share isn't ported to CleanCAD yet: fit the new chain into a sketch of its own")
    existing = _find_sketch(d, name)
    if existing is not None:
        fr0 = sketch_frame(d, existing)
    elif section is not None:
        fr0 = frame_of(d, _section(d, section)["frame"], offset, up)
    elif plane is not None:
        fr0 = frame_of(d, plane, offset, up)
    elif inset:
        fr0 = sketch_frame(d, inset["of"])
    else:
        raise ValueError("give a section, a plane, or the name of a sketch to fit into")
    mid = None
    if fit or not inset:
        mid = _mesh_id(d, mesh or (_section(d, section).get("mesh") if section is not None else None))
    out = {"sketch": name, "fitted": []}
    with d.transaction("Fit sketch %s" % name):
        s = existing or _new_sketch(d, name, fr0)
        fr = sketch_frame(d, s) if existing is not None else fr0
        out["sketch"] = s.name
        slices = _slices(s)
        meta = _fit_meta(s)
        level = float(fit.get("level", 0.0) or 0.0)
        if fit or not inset:
            cut_fr = fr.shifted(level) if level else fr
            if section is not None and not level and existing is None and offset is None and up is None:
                sec = _section(d, section)
            else:
                V, Fc = _arrays(d, mid)
                sec = {"name": None, "frame": cut_fr, "chains": _cut(V, Fc, cut_fr), "mesh": mid, "kind": "cut"}
            sec = dict(sec, frame=Frame(sec["frame"].o, fr.u, fr.v))
            cs, info = _choose(sec, None, fit.get("within"), fit.get("skin"), fit.get("facing"), fit.get("closeGaps"))
            sc_cache = {}

            def sc_of(c):
                k = id(c)
                if k not in sc_cache:
                    sc_cache[k] = F.chain_scatter(c["uv"], c["closed"])
                return sc_cache[k]
            picked = _pick_chains(cs, fit.get("chains"), fr, sc_of) if cs else []
            out.update({k: v for k, v in info.items() if v})
            tpl = None
            if fit.get("like"):
                if fit.get("arcs") or fit.get("spline"):
                    raise ValueError("like takes no arcs / spline")
                tpl = _sk(d, fit["like"])
            tangents = []
            for c, how in picked:
                row = {"chain": c.get("index"), "closed": c["closed"], "level": level,
                       "length": _r(F._length(c["uv"], c["closed"]), 3)}
                row.update(how)
                for k in ("run", "joined", "bridged"):
                    if k in c:
                        row[k] = c[k]
                L = F._length(c["uv"], c["closed"])
                if len(c["uv"]) < 8 or L < 2.0:
                    row["skipped"] = "too short to fit (%d points, %.2f mm)" % (len(c["uv"]), L)
                    out["fitted"].append(row)
                    continue
                sc = sc_of(c)
                uv, closed = c["uv"], c["closed"]
                if tpl is not None:
                    ids, sl, like_info = _fit_like(s, tpl, uv, closed)
                    row["like"] = like_info
                    for cid in ids:
                        slices[cid] = sl.get(cid, np.zeros((0, 2)))
                        meta[cid] = {"scatter": sc, "level": level}
                elif fit.get("spline"):
                    ids = _spline_into(s, uv, closed, fit["spline"])
                    for cid in ids:
                        slices[cid] = uv
                        meta[cid] = {"scatter": sc, "level": level}
                else:
                    fp = F.fit_pieces(uv, closed, fit.get("tolerance"), fit.get("detail", 0.5), fit.get("arcs"), scatter=sc,
                                      raw=c.get("raw"), simplify=fit.get("simplify", True), smooth=fit.get("smooth", True))
                    made = _draw_pieces(s, fp["pieces"], closed)
                    ids = [m[0] for m in made]
                    for cid, pc in made:
                        slices[cid] = np.asarray(pc["pts"], float)
                        meta[cid] = {"scatter": sc, "level": level}
                        if pc.get("n_raw") is not None:
                            meta[cid]["n_raw"] = pc["n_raw"]
                    row["scatter"], row["tolerance"] = _r(fp["scatter"]), _r(fp["tolerance"])
                    nid = len(ids)
                    for t, tan in enumerate(fp.get("smooth") or []):
                        if tan and nid > 1:
                            tangents.append((ids[t], ids[(t + 1) % nid]))
                    for k in ("kinks", "collinearPieces"):
                        if fp.get(k):
                            row.setdefault(k, []).extend(dict(x, pieces=[ids[i] for i in x["pieces"]]) for x in fp[k])
                row["pieces"] = ids
                if not closed:
                    a_, b_ = uv[0], uv[-1]
                    gap = float(np.linalg.norm(a_ - b_))
                    row["open"] = {"ends": [_r(a_), _r(b_)], "gap": _r(gap), "tryCloseGaps": _r(gap * 1.1 + 0.05)}
                out["fitted"].append(row)
            if tangents:
                out["tangent"] = _hold_tangents(s, tangents)
        if inset:
            src = _sk(d, inset["of"]) if inset.get("of") else s
            out["inset"] = {"by": inset["by"], "of": inset.get("of", name), "pieces": _inset(s, src, float(inset["by"]))}
        _save_slices(s, slices, meta, {"mesh": mid} if mid else None)
        if any(len(v) for v in slices.values()) and not fit.get("spline"):
            _refit(s, slices)
        if fit.get("accept"):
            acc, moved = _accept(s, fit["accept"], fit.get("net"))
            out["accept"] = acc
            out["moved"] = moved
        if dimension:
            P = np.concatenate([v for v in slices.values() if len(v)]) if slices else None
            out["dimensions"] = len(auto_dimension(s, points=P, max_dev=0.05))
        out["solve"] = _solve_state(s)
    out.setdefault("moved", {})
    out["sketch_object"] = s
    return out


# --------------------------------------------------------------------------- rounds

def sketch_rounds(d, sketch, rounds, reach=None, dimension=False, refit=True):
    """Corners the scan shows round, as rounds in the sketch: for each {"a", "b"[, "radius"]} (two pieces meeting at an end,
    lines or arcs) an arc tangent to both (the sketch's Fillet), its radius fitted to the slice points about the corner (the
    round a fit merged into its neighbours is still there in their points), or the radius given (held by a dimension). The
    slice points on the round go to it. Returns per round {arc, a, b, radius, sigma, nominal, sigmas, residual, points, held:
    'points' | 'given' | 'dimension', warning ('radius not read')}, the solve and what moved."""
    s = _sk(d, sketch)
    base = _geom(s)
    rows = []
    with d.transaction("Rounds %s" % s.name):
        for rd in rounds:
            a, b = str(rd["a"]), str(rd["b"])
            cur = {c["id"]: c for c in s.curves}
            if a not in cur or b not in cur:
                raise KeyError("no piece %s / %s in %s" % (a, b, s.name))
            sh = set(_ends_of(cur[a])) & set(_ends_of(cur[b]))
            if not sh:
                raise ValueError("pieces %s and %s don't meet at an end" % (a, b))
            pid = sorted(sh)[0]
            pts = s.points
            slices = _slices(s)
            pa, pb = _piece_of_curve(cur[a], pts), _piece_of_curve(cur[b], pts)
            for pc in (pa, pb):
                if pc["kind"] == "arc":
                    pc["kind"] = "arc"
            P = _xy(pts, pid)
            row = {"a": a, "b": b}
            g = None
            if rd.get("radius") is not None:
                r = float(rd["radius"])
                held = "given"
            else:
                g = F.read_corner_round(pa, pb, P, slices.get(a), slices.get(b), rd.get("reach", reach))
                r = g["radius"]
                held = "points"
                if g.get("warning"):
                    row["warning"] = g["warning"]
            nomi = F.nominal(r, g["sigma"]) if g is not None and np.isfinite(g["sigma"]) else None
            value = r
            if held == "points" and dimension:
                value = nomi["nominal"] if nomi and nomi["sigmas"] is not None and nomi["sigmas"] <= 2 else round(r, 3)
                held = "dimension"
            before = {k["id"] for k in s.dimensions}
            arc = str(s.fillet(pid, "%.6g mm" % value))
            if held == "points":
                made = [k["id"] for k in s.dimensions if k["id"] not in before]
                if made:
                    s.delete(*made)
            if g is not None and len(g["on"]):
                slices = _slices(s)
                Xr = g["on"]
                slices[arc] = Xr
                for cid in (a, b):
                    Q = slices.get(cid)
                    if Q is not None and len(Q):
                        dist, _ = F.nearest(Xr, Q)
                        slices[cid] = Q[dist > 1e-9]
                meta = _fit_meta(s)
                meta[arc] = dict(meta.get(a, {}), n_raw=None)
                _save_slices(s, slices, meta)
            row.update(arc=arc, radius=_r(r), held=held)
            if g is not None:
                row.update(sigma=_r(g["sigma"]), nominal=nomi, sigmas=nomi["sigmas"] if nomi else None,
                           residual=g["residual"], points=g["points"])
            rows.append(row)
        if refit:
            _refit(s, _slices(s))
        for row in rows:
            if row["held"] == "points":
                c = next((c for c in s.curves if c["id"] == row["arc"]), None)
                if c is not None:
                    r = float(c["radius"])
                    row["radius"] = _r(r)
                    if row.get("sigma") is not None and np.isfinite(row["sigma"]):
                        row["nominal"] = F.nominal(r, row["sigma"])
                        row["sigmas"] = row["nominal"]["sigmas"]
    return {"sketch": s.name, "rounds": rows, "solve": _solve_state(s),
            "moved": {k: _r(v) for k, v in _moves(s, base).items() if v > 1e-4}}


# --------------------------------------------------------------------------- dimensions, reports

def sketch_fit_report(s, P):
    """Distances (mm) from points (n, 2) in the sketch's plane to its curves: {"median_mm", "p90_mm", "max_mm"}."""
    pts = s.points
    polys = [_curve_poly(c, pts, 1.0) for c in s.curves if not c.get("construction")]
    polys = [p for p in polys if len(p) >= 2]
    if not polys:
        return None
    P = np.asarray(P, float)
    dd = np.min([F.polyline_distance(P, p) for p in polys], axis=0)
    return {"median_mm": float(np.median(dd)), "p90_mm": float(np.percentile(dd, 90)), "max_mm": float(dd.max())}


def auto_dimension(s, steps=(5, 1, 0.5, 0.1), rel=0.02, max_shift=0.3, points=None, max_dev=None):
    'CleanCAD auto dimension.'
    if points is None:
        return _orig_auto_dimension(s, steps, rel, max_shift)
    d = s.design
    P = np.asarray(points, float)
    rep = sketch_fit_report(s, P)
    limit = (rep["p90_mm"] if rep else 0.0) + (max_dev if max_dev is not None else max_shift)
    for tier in (dict(steps=steps, rel=rel, max_shift=max_shift), dict(steps=(0.1,), rel=1.0, max_shift=0.05),
                 dict(steps=(0.001,), rel=1.0, max_shift=0.001)):
        try:
            with _trial(s):
                made = _orig_auto_dimension(s, **tier)
                now = sketch_fit_report(s, P)
                if now and now["p90_mm"] > limit:
                    raise _Undo()
            return made
        except _Undo:
            continue
    return _orig_auto_dimension(s, (0.001,), 1.0, 0.001)


def promote(d, s, dim, name, comment=""):
    """A sketch dimension made a named parameter: dim its index in s.dimensions, its id or its parameter ("d3"). Returns
    {"param", "value"}."""
    s = _sk(d, s)
    ds = s.dimensions
    if isinstance(dim, int):
        k = ds[dim]
    else:
        k = next((x for x in ds if dim in (x["id"], x.get("param"))), None)
        if k is None:
            raise KeyError("no dimension %r in %s" % (dim, s.name))
    if not k.get("param"):
        raise ValueError("dimension %s is driven: it has no parameter" % k["id"])
    d.rename_param(k["param"], name)
    if comment:
        try:
            d._op("param.set", name=name, comment=comment)
        except OpError:
            pass
    return {"param": name, "value": d.params.get(name)}


def dims(s):
    """The sketch's dimensions as a table: [(index, kind, parameter, value, refs)]."""
    return [(i, k["type"], k.get("param"), _r(k["value"]), k["refs"]) for i, k in enumerate(s.dimensions)]


# =========================================================================== lofts through stations

def fit_loft_stations(d, name, stations, like=None, mesh=None, fit=None, inner=None, op="new", ruled=False, offsets=None):
    """A loft through stations fitted to the scan in one call: each station a plane (anything plane_describe takes; or one
    plane with offsets=[...]) whose cut is fitted like the first station sketch `like` (fit.like: the same pieces in the
    same order, with its relations, so every station has one profile of one topology), into a sketch "<name> station k";
    or {"sketch": name} for one you have. inner {"wall": mm}: a second loft through each station moved in by the wall,
    cut from the first (a hollow member). fit: more sketch_fit options for every station. Returns {"feature", "stations":
    [{sketch, fit, dof}], "inner", "errors"}."""
    fit = dict(fit or {})
    planes = [frame_of(d, stations, o) for o in offsets] if offsets is not None else list(stations)
    rows, sks = [], []
    with d.transaction("Loft %s" % name):
        for k, st in enumerate(planes, 1):
            if isinstance(st, dict) and "sketch" in st and len(st) == 1:
                sks.append(_sk(d, st["sketch"]))
                rows.append({"sketch": sks[-1].name, "given": True})
                continue
            skn = "%s station %d" % (name, k)
            f = dict(fit)
            if like:
                f["like"] = like
            r = sketch_fit(d, skn, plane=st, mesh=mesh, fit=f)
            sks.append(r["sketch_object"])
            rows.append({"sketch": r["sketch"], "fit": r["solve"]["fit"], "dof": r["solve"]["dof"],
                         "fitted": [{k_: v for k_, v in x.items() if k_ in ("chain", "pickedBy", "skipped", "like")}
                                    for x in r["fitted"]]})
        d.loft(name, sks, ruled=ruled, op=op)
        out = {"feature": name, "stations": rows, "errors": d.errors.get(name)}
        if inner:
            wall = float(inner["wall"] if isinstance(inner, dict) else inner)
            inn = []
            for k, sk in enumerate(sks, 1):
                n2 = "%s inner %d" % (name, k)
                r = sketch_fit(d, n2, plane=sketch_frame(d, sk), inset={"by": wall, "of": sk})
                inn.append(r["sketch_object"])
            made = [b["id"] for b in d.bodies if b.get("createdBy") in (name, _fid(d, name))]
            d.loft(name + " inner", inn, ruled=ruled, op="cut", bodies=made or None)
            out["inner"] = {"feature": name + " inner", "sketches": [x.name for x in inn], "errors": d.errors.get(name + " inner")}
    return out


def _fid(d, name):
    for f in d._definition()["features"]:
        if name in (f["id"], f["name"]):
            return f["id"]
    return None


def _feature(d, name):
    for f in d._definition()["features"]:
        if name in (f["id"], f["name"]):
            return f
    raise KeyError("no feature %r" % (name,))


# =========================================================================== stacks and outlines

def section_stack(d, plane, offsets, mesh=None, within=None, clip=False, skin=None, facing=None, close_gaps=None,
                  min_length=None, max_length=None, closed_only=False, max_chains=None, detail=0.5, tolerance=None,
                  pieces=False, axis=None, up=None):
    """The scan cut at several offsets of one plane in one call, each cut summed up and the chains followed across them:
    how a pocket, boss, slot or round reads (the same outline at every height, shifting: a tilted axis; growing: draft;
    rounding off). offsets: the coordinate on a coordinate plane, else mm along the normal (60 at most). Per offset and
    chain: closed, centre ([u, v] and world), area, box, size, circle {center, radius, rms} where one holds, pieces=True its
    lines and arcs. tracks: per chain followed, tiltDeg with the axis direction, draftDeg per side (+u, -u, +v, -v: positive
    grows with the offset), taperDeg (a circle's radius per mm), round (from four offsets: the radius a side follows). within:
    a world box {"min": [x, y, z], "max"}: a chain with any point in it kept whole (clip=True: only what's inside). axis:
    fromAxis {mm, towardDeg} per chain and track. Changes nothing."""
    mid = _mesh_id(d, mesh)
    V, Fc = _arrays(d, mid)
    offsets = sorted(float(o) for o in offsets)[:60]
    ax = _axis_of(d, axis) if axis is not None else None
    levels = []
    fr0 = None
    for off in offsets:
        fr = frame_of(d, plane, off, up)
        fr0 = fr0 or fr
        sec = {"name": None, "frame": fr, "chains": _cut(V, Fc, fr), "mesh": mid}
        w = within
        if w is not None and "world" not in w and np.size(w.get("min", [])) == 3:
            w = {"world": {"min": w["min"], "max": w["max"]}}
        try:
            cs, info = _choose(sec, None, w, skin, facing, close_gaps, min_length, max_length, closed_only, max_chains, clip=clip)
        except ValueError:
            cs, info = [], {"leftOut": {}}
        rows = [F._chain_summary(c, fr, pieces, detail, tolerance, ax) for c in cs]
        lv = {"offset": off, "chains": rows}
        lv.update({k: v for k, v in info.items() if v})
        levels.append(lv)
    return {"plane": fr0.info() if fr0 else None, "levels": levels, "tracks": F._tracks(levels, fr0, ax) if fr0 else []}


def section_outline(d, section=None, plane=None, chain="largest", tolerance=None, close_gaps=None, skin=None, facing=None,
                    snap_deg=None, simplify_deg=None, max_points=200, within=None, max_length=None, mesh=None):
    """One chain of a section thinned to the corners a polyline needs (Ramer-Douglas-Peucker within tolerance, default
    max(0.05, 3 x the chain's scatter), raised until at most max_points corners): {"shape": {"kind": "polyline", "closed",
    "points"}} in [u, v], count, maxDeviation. chain: index, 'largest' or {"at": [u, v] | [x, y, z]}. snap_deg lays sides
    within that many degrees of u or v exactly along them; simplify_deg takes out corners turning less. For a throw-away
    cutter: an outline the part shows is lines and arcs (sketch_fit). Changes nothing."""
    sec = _resolve_section(d, section, plane, mesh)
    cs, info = _choose(sec, None, within, skin, facing, close_gaps, None, max_length)
    if not cs:
        raise ValueError("no chain to outline")
    c, how = _pick_chains(cs, chain, sec["frame"], lambda c: F.chain_scatter(c["uv"], c["closed"]))[0]
    uv, closed = c["uv"], c["closed"]
    sc = F.chain_scatter(uv, closed)
    tol = tolerance or max(0.05, 3 * sc)
    while True:
        idx = F._rdp(uv, tol, closed)
        if len(idx) <= max_points:
            break
        tol *= 1.3
    idx = sorted(set(idx))
    C = uv[idx]
    snapped = 0
    if snap_deg:
        n = len(C)
        sides = []
        for t in range(n if closed else n - 1):
            i0 = idx[t]
            i1 = idx[t + 1] if t + 1 < n else idx[0] + len(uv)
            seg = F._take(uv, i0, i1) if closed else uv[i0:i1 + 1]
            dv = C[(t + 1) % n] - C[t]
            ang = math.degrees(math.atan2(dv[1], dv[0])) % 180
            if min(ang, 180 - ang) <= snap_deg:
                sides.append(["h", float(seg[:, 1].sum()), len(seg)])
            elif abs(ang - 90) <= snap_deg:
                sides.append(["v", float(seg[:, 0].sum()), len(seg)])
            else:
                sides.append(["free", 0.0, 0])
        keep = list(range(n))
        t = 0
        while len(sides) > 1 and t < len(sides):
            u_ = (t + 1) % len(sides) if closed else t + 1
            if u_ < len(sides) and u_ != t and sides[t][0] != "free" and sides[t][0] == sides[u_][0]:
                sides[t][1] += sides[u_][1]
                sides[t][2] += sides[u_][2]
                del sides[u_]
                del keep[u_]
                if u_ < t:
                    t -= 1
                continue
            t += 1
        C = C[keep]
        n = len(C)
        snapped = sum(1 for x in sides if x[0] != "free")
        newC = C.copy()
        for t in range(n):
            prev = sides[t - 1] if (closed or t > 0) else None
            cur = sides[t] if t < len(sides) else None
            for x in (prev, cur):
                if x and x[0] == "h":
                    newC[t][1] = x[1] / x[2]
                elif x and x[0] == "v":
                    newC[t][0] = x[1] / x[2]
        C = newC
    merged = 0
    if simplify_deg:
        while len(C) > (3 if closed else 2):
            n = len(C)
            rng = range(n) if closed else range(1, n - 1)
            turns = []
            for t in rng:
                a, b = C[t] - C[t - 1], C[(t + 1) % n] - C[t]
                turns.append((abs(math.degrees(math.atan2(a[0] * b[1] - a[1] * b[0], a @ b))), t))
            tmin, t = min(turns)
            if tmin >= simplify_deg:
                break
            C = np.delete(C, t, axis=0)
            merged += 1
    dev = F._poly_dev(uv, closed, C, closed)
    fr = sec["frame"]
    out = {"shape": {"kind": "polyline", "closed": closed, "points": np.round(C, 4).tolist()}, "count": len(C),
           "maxDeviation": _r(dev.max()), "tolerance": _r(tol), "frame": fr.info(), "chain": c.get("index"),
           "world": np.round(fr.to_world(C), 4).tolist()}
    out.update(how)
    if snapped:
        out["snapped"] = snapped
    if merged:
        out["merged"] = merged
    out.update({k: v for k, v in info.items() if v})
    return out


# =========================================================================== pictures

def _png(path, img):
    """An (h, w, 3) uint8 array as a PNG file (or its bytes, path None)."""
    h, w, _ = img.shape
    raw = b"".join(b"\x00" + img[y].tobytes() for y in range(h))

    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + \
        chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b"")
    if path is None:
        return png
    with open(path, "wb") as f:
        f.write(png)
    return path


# A 3 x 5 font: enough for numbers, ids and short words.
_FONT = {
    "0": "111101101101111", "1": "010110010010111", "2": "111001111100111", "3": "111001111001111", "4": "101101111001001",
    "5": "111100111001111", "6": "111100111101111", "7": "111001010010010", "8": "111101111101111", "9": "111101111001111",
    "-": "000000111000000", ".": "000000000000010", " ": "000000000000000", "c": "000111100100111", "p": "000111101111100",
    "a": "000011101101011", "u": "000101101101111", "v": "000101101101010", "m": "000111111101101", "x": "000101010101101",
    "y": "000101111001111", "z": "000111010100111", "o": "000111101101111", "f": "011010111010010", "s": "000011010001110",
    "e": "000111111100111", "t": "010111010010011", "r": "000110101100100", "l": "110010010010111", "i": "010000010010010",
    "n": "000110101101101", "d": "001011101101011", "k": "100101110101101", "g": "000111101111001", "h": "100110101101101",
    "b": "100110101101110", "w": "000101101111111", "|": "010010010010010", "+": "000010111010000", ":": "000010000010000",
    "=": "000111000111000", "/": "001001010100100", "(": "010100100100010", ")": "010001001001010", ",": "000000000010100",
}


class _Canvas:
    def __init__(self, w, h, bg=(255, 255, 255)):
        self.w, self.h = int(w), int(h)
        self.img = np.empty((self.h, self.w, 3), np.uint8)
        self.img[:] = bg

    def dots(self, xy, color, r=0):
        xy = np.round(np.asarray(xy, float)).astype(int)
        for dx in range(-r, r + 1):
            for dy in range(-r, r + 1):
                x, y = xy[:, 0] + dx, xy[:, 1] + dy
                ok = (x >= 0) & (x < self.w) & (y >= 0) & (y < self.h)
                self.img[y[ok], x[ok]] = color

    def line(self, P, color, width=1, dash=None):
        P = np.asarray(P, float)
        for a, b in zip(P[:-1], P[1:]):
            n = int(max(abs(b[0] - a[0]), abs(b[1] - a[1])) * 2) + 2
            t = np.linspace(0, 1, n)[:, None]
            Q = a + t * (b - a)
            if dash:
                s = np.r_[0, np.cumsum(np.linalg.norm(np.diff(Q, axis=0), axis=1))]
                Q = Q[(s % (2 * dash)) < dash]
            self.dots(Q, color, width // 2)

    def text(self, x, y, s, color, scale=2):
        x0 = int(x)
        for ch in str(s).lower():
            g = _FONT.get(ch)
            if g is None:
                x0 += 4 * scale
                continue
            for k, bit in enumerate(g):
                if bit == "1":
                    cx, cy = x0 + (k % 3) * scale, int(y) + (k // 3) * scale
                    self.img[max(cy, 0):max(min(cy + scale, self.h), 0), max(cx, 0):max(min(cx + scale, self.w), 0)] = color
            x0 += 4 * scale


def _body_loops(d, fr, exclude=()):
    out = []
    for b in d.bodies:
        if b["id"] in exclude or b.get("kind") == "mesh":
            continue
        try:
            V, Fc = _arrays(d, b["id"])
        except Exception:
            continue
        for c in _cut(V, Fc, fr, max_step=0.5):
            L = np.vstack([c["uv"], c["uv"][:1]]) if c["closed"] else c["uv"]
            out.append((b["name"], L, c["closed"]))
    return out


def _sketch_layers(d, fr):
    out = []
    for f in d._definition()["features"]:
        if f["type"] != "sketch" or f.get("suppressed"):
            continue
        s = Sketch(d, f["id"])
        try:
            sf = sketch_frame(d, s)
        except Exception:
            continue
        if not sf.same_plane(fr, tol=1e-3):
            continue
        pts = s.points
        for c in s.curves:
            P = _curve_poly(c, pts)
            if len(P) < 2:
                continue
            out.append((f["name"], c["id"], fr.to_uv(sf.to_world(P)), bool(c.get("construction"))))
    return out


def _gap_read(scan_uv, loops, T):
    if not loops or not len(scan_uv):
        return None, None
    dist = np.min([F.polyline_distance(scan_uv, L) for _, L, _c in loops], axis=0)
    read = dist <= 10 * T
    over = read & (dist > T)
    closed = [L for _, L, c in loops if c and len(L) > 3]
    inside = np.zeros(len(scan_uv), bool)
    if over.any() and closed:
        par = np.zeros(over.sum(), int)
        for L in closed:
            par += _pip_many(scan_uv[over], L[:-1]).astype(int)
        inside[np.flatnonzero(over)] = par % 2 == 1
    g = {"points": int(len(scan_uv)), "read": int(read.sum()), "over": int(over.sum()),
         "outside": int((over & ~inside).sum()), "inside": int((over & inside).sum()),
         "max": _r(dist[read].max()) if read.any() else None,
         "rms": _r(np.sqrt(np.mean(dist[read] ** 2))) if read.any() else None}
    return g, (dist, over)


def section_render(d, section=None, plane=None, mesh=None, offsets=None, up=None, frame=None, tolerance=0.2, layers=None,
                   width=800, height=None, path=None, offset=None):
    """A PNG of a section, for checking a slice against what was built on it: the scan's cut as grey points on the sheet
    ([u, v] mm, +u right, +v up), a mm grid, the design bodies' cut as orange outlines, sketches lying in that plane in
    blue (construction dashed) with their curve ids, and scan points off the bodies' outline by more than tolerance in red.
    gap {points, read (within 10 x tolerance), over, outside (the model is short there), inside (it stands proud), max, rms,
    overBox (the world box round the red points)}. section, or plane (anything plane_describe takes) for a cut of its own;
    offsets (2 - 9): that many parallel cuts side by side; up turns the sheet; frame {"at": [u, v] | [x, y, z], "size": mm}
    or {"world": {"min", "max"}} looks at a part; layers: any of 'scan', 'bodies', 'sketches'. Returns {"picture" (the
    path), "gap", "sheet", "map" (pixel (c, r) is [left + c * unitsPerPx, top - r * unitsPerPx] in the first tile),
    "tiles"}. path: a file, a folder, or None (the scratch folder)."""
    layers = ["scan", "bodies", "sketches"] if layers is None else list(layers)
    if section is not None:
        sec = _section(d, section)
        base, mid = sec["frame"], sec.get("mesh")
    else:
        if plane is None:
            raise ValueError("give a section or a plane")
        base, mid, sec = None, None, None
    mid = _mesh_id(d, mesh or mid)
    V, Fc = _arrays(d, mid)
    offs = list(offsets)[:9] if offsets else [offset]
    tiles = []
    for off in offs:
        if base is not None:
            fr = frame_of(d, base, off, up)
            chains = sec["chains"] if off is None and up is None else _cut(V, Fc, fr)
        else:
            fr = frame_of(d, plane, off, up)
            chains = _cut(V, Fc, fr)
        tiles.append((off, fr, chains))
    prep, lims = [], None
    for off, fr, chains in tiles:
        scan_uv = np.concatenate([c["uv"] for c in chains]) if chains else np.zeros((0, 2))
        loops = _body_loops(d, fr, (mid,)) if "bodies" in layers else []
        if frame and "world" in frame:
            lo, hi = (np.asarray(frame["world"][q], float) for q in ("min", "max"))
            corners = np.array([[x, y, z] for x in (lo[0], hi[0]) for y in (lo[1], hi[1]) for z in (lo[2], hi[2])])
            UV = fr.to_uv(corners)
            box = (UV.min(0), UV.max(0))
        elif frame and "at" in frame:
            at = np.asarray(frame["at"], float)
            c = fr.to_uv(at)[0] if at.size == 3 else at
            h = float(frame.get("size", 20)) / 2
            box = (c - h, c + h)
        else:
            allp = [scan_uv] + [L for _, L, _c in loops]
            allp = np.concatenate([p for p in allp if len(p)]) if any(len(p) for p in allp) else np.zeros((1, 2))
            pad = 0.04 * max(np.ptp(allp, axis=0).max(), 1.0)
            box = (allp.min(0) - pad, allp.max(0) + pad)
        lims = box if lims is None else (np.minimum(lims[0], box[0]), np.maximum(lims[1], box[1]))
        prep.append((off, fr, scan_uv, loops))
    n = len(prep)
    span = np.maximum(lims[1] - lims[0], 1e-6)
    margin, title_h = 30, 22
    tile_w = max(120, (int(width) - margin) // n - margin)
    upp = span[0] / tile_w
    tile_h = int(height - 2 * margin - title_h) if height else int(np.clip(span[1] / upp, 80, 2000))
    upp = max(upp, span[1] / tile_h)
    W = margin + n * (tile_w + margin)
    H = tile_h + 2 * margin + title_h
    cv = _Canvas(W, H)
    tile_rows, gaps_all = [], []
    step = 10 ** math.floor(math.log10(max(span.max() / 8, 1e-3)))
    for m_ in (1, 2, 5):
        if span.max() / (step * m_) <= 12:
            step *= m_
            break
    for k, (off, fr, scan_uv, loops) in enumerate(prep):
        x0 = margin + k * (tile_w + margin)
        y0 = margin + title_h

        def px(UV):
            UV = np.atleast_2d(UV)
            return np.c_[x0 + (UV[:, 0] - lims[0][0]) / upp, y0 + (lims[1][1] - UV[:, 1]) / upp]
        for g in np.arange(math.ceil(lims[0][0] / step) * step, lims[1][0] + 1e-9, step):
            cv.line(px(np.array([[g, lims[0][1]], [g, lims[1][1]]])), (222, 226, 230))
            if k == 0 or True:
                cv.text(px(np.array([[g, lims[0][1]]]))[0][0] - 4, y0 + tile_h + 4, "%g" % round(g, 6), (134, 142, 150), 1)
        for g in np.arange(math.ceil(lims[0][1] / step) * step, lims[1][1] + 1e-9, step):
            cv.line(px(np.array([[lims[0][0], g], [lims[1][0], g]])), (222, 226, 230))
            if k == 0:
                cv.text(2, px(np.array([[lims[0][0], g]]))[0][1] - 2, "%g" % round(g, 6), (134, 142, 150), 1)
        g, extra = _gap_read(scan_uv, loops, float(tolerance))
        if "scan" in layers and len(scan_uv):
            cv.dots(px(scan_uv), (134, 142, 150))
        for _, L, _c in loops:
            cv.line(px(L), (232, 89, 12), 2)
        if "sketches" in layers:
            for sk, cid, P, cons in _sketch_layers(d, fr):
                cv.line(px(P), (25, 113, 194), 1 if cons else 2, dash=4 if cons else None)
                if not cons:
                    mid_px = px(P[len(P) // 2])[0]
                    cv.text(mid_px[0] + 3, mid_px[1] + 3, cid, (25, 113, 194), 2)
        if extra is not None and "scan" in layers:
            dist, over = extra
            if over.any():
                cv.dots(px(scan_uv[over]), (224, 49, 49), 1)
                Wo = fr.to_world(scan_uv[over])
                g["overBox"] = {"min": _r(Wo.min(0), 3), "max": _r(Wo.max(0), 3)}
        title = (fr.desc if off is None else "offset %g" % off)
        if g:
            title += " | over %d of %d read, max %.3f" % (g["over"], g["read"], g["max"] or 0)
        cv.text(x0, margin - 4, title[:80], (33, 37, 41), 2)
        tile_rows.append({"offset": off, "gap": g, "sheet": fr.info()})
        if g:
            gaps_all.append(g)
    mp = {"left": _r(lims[0][0] - margin * upp), "top": _r(lims[1][1] + (margin + title_h) * upp), "unitsPerPx": _r(upp, 6)}
    if path is None or path.endswith("/") or os.path.isdir(path):
        folder = path or os.path.join(os.environ.get("TMPDIR", "/tmp"), "cleancad-scan")
        os.makedirs(folder, exist_ok=True)
        path = os.path.join(folder, "section-%s.png" % (section or "plane").replace(" ", "_") if isinstance(section, (str, type(None))) else "section.png")
    _png(path, cv.img)
    gap = gaps_all[0] if len(gaps_all) == 1 else ({k: sum(g[k] for g in gaps_all) for k in ("points", "read", "over", "outside", "inside")}
                                                  if gaps_all else None)
    if gap is not None and len(gaps_all) > 1:
        gap["max"] = max((g["max"] or 0) for g in gaps_all)
    return {"picture": path, "gap": gap, "sheet": tiles[0][1].info(), "map": mp, "tiles": tile_rows if n > 1 else None,
            "layers": layers, "size": [W, H]}


# =========================================================================== silhouettes

def _surface_samples(V, Fc, spacing):
    """Points over a mesh's surface no further apart than about `spacing`."""
    A, B, C = V[Fc[:, 0]], V[Fc[:, 1]], V[Fc[:, 2]]
    longest = np.maximum.reduce([np.linalg.norm(B - A, axis=1), np.linalg.norm(C - B, axis=1), np.linalg.norm(A - C, axis=1)])
    k = np.clip(np.ceil(longest / spacing).astype(int), 1, 12)
    out = [V]
    for kk in np.unique(k):
        sel = k == kk
        if kk <= 1:
            out.append((A[sel] + B[sel] + C[sel]) / 3)
            continue
        ij = [(i, j) for i in range(kk + 1) for j in range(kk + 1 - i)]
        for i, j in ij:
            a, b = i / kk, j / kk
            out.append(A[sel] * (1 - a - b) + B[sel] * a + C[sel] * b)
    return np.vstack(out)


def _dilate(mask, r):
    """Binary dilation by a disc of r cells."""
    if r <= 0:
        return mask.copy()
    out = mask.copy()
    H, W = mask.shape
    ri = int(math.ceil(r))
    for dy in range(-ri, ri + 1):
        for dx in range(-ri, ri + 1):
            if dx * dx + dy * dy > r * r + 1e-9 or (dx == 0 and dy == 0):
                continue
            ys, yd = (slice(0, H - dy), slice(dy, H)) if dy >= 0 else (slice(-dy, H), slice(0, H + dy))
            xs, xd = (slice(0, W - dx), slice(dx, W)) if dx >= 0 else (slice(-dx, W), slice(0, W + dx))
            out[yd, xd] |= mask[ys, xs]
    return out


def _fill_holes(mask):
    """Cells not reachable from the border through empty cells become full."""
    H, W = mask.shape
    outside = np.zeros_like(mask)
    outside[0, :] = ~mask[0, :]
    outside[-1, :] = ~mask[-1, :]
    outside[:, 0] |= ~mask[:, 0]
    outside[:, -1] |= ~mask[:, -1]
    free = ~mask
    while True:
        grown = outside.copy()
        grown[1:, :] |= outside[:-1, :]
        grown[:-1, :] |= outside[1:, :]
        grown[:, 1:] |= outside[:, :-1]
        grown[:, :-1] |= outside[:, 1:]
        grown &= free
        if (grown == outside).all():
            break
        outside = grown
    return ~outside


def _trace(mask, lo, cell):
    """The boundaries of a grid's full cells as closed loops (outer ones counter-clockwise), in sheet mm."""
    H, W = mask.shape          # rows: v, columns: u
    m = np.pad(mask, 1)
    nxt = {}
    ys, xs = np.nonzero(m[1:-1, 1:-1])
    for y, x in zip(ys.tolist(), xs.tolist()):
        Y, X = y + 1, x + 1
        if not m[Y - 1, X]:
            nxt.setdefault((x, y), []).append((x + 1, y))
        if not m[Y, X + 1]:
            nxt.setdefault((x + 1, y), []).append((x + 1, y + 1))
        if not m[Y + 1, X]:
            nxt.setdefault((x + 1, y + 1), []).append((x, y + 1))
        if not m[Y, X - 1]:
            nxt.setdefault((x, y + 1), []).append((x, y))
    loops = []
    while nxt:
        start = next(iter(nxt))
        P = [start]
        cur = start
        while True:
            outs = nxt.get(cur)
            if not outs:
                break
            nx = outs.pop()
            if not outs:
                del nxt[cur]
            if nx == start:
                break
            P.append(nx)
            cur = nx
        if len(P) >= 4:
            Q = lo + np.asarray(P, float) * cell
            loops.append(Q)
    return loops


def _outline_loops(V, fr, gap=0.0, slab=None, cell=0.25, Fc=None):
    pts = V if Fc is None else _surface_samples(V, Fc, cell)
    if slab is not None:
        h = fr.height(pts)
        pts = pts[(h >= slab[0]) & (h <= slab[1])]
    UV = fr.to_uv(pts)
    cell = max(float(cell), float(np.ptp(UV, axis=0).max()) / 1500)
    lo = UV.min(0) - gap - 4 * cell
    hi = UV.max(0) + gap + 4 * cell
    shape = (np.ceil((hi - lo) / cell).astype(int) + 1)[::-1]       # rows v, columns u
    ij = np.floor((UV - lo) / cell).astype(int)
    occ = np.zeros(shape, bool)
    occ[ij[:, 1], ij[:, 0]] = True
    occ = _dilate(occ, 2)
    occ = _fill_holes(occ)
    occ = ~_dilate(~occ, 2) if gap <= 0 else occ          # (a closing: back to size)
    if gap > 0:
        occ = _dilate(occ, max(gap / cell - 2, 0))
    loops = _trace(occ, lo, cell)
    out = []
    for L in loops:
        if F._area(L) <= 0:
            continue
        k = 3
        ker = np.ones(2 * k + 1) / (2 * k + 1)
        pad = np.vstack([L[-k:], L, L[:k]])
        S = np.c_[np.convolve(pad[:, 0], ker, "valid"), np.convolve(pad[:, 1], ker, "valid")]
        out.append(F._resample(S, True, cell))
    out.sort(key=lambda L: -abs(F._area(L)))
    return out


def outline(d, mesh=None, plane="XY", gap=0.0, slab=None, cell=0.25):
    """The scan's silhouette on a plane (projected along its normal), grown by `gap` mm: the outline a part must stay outside
    of to clear the scan by gap. slab=(lo, hi): only the scan between those heights above the plane. Returns loops (n, 2)
    in [u, v], largest first, counter-clockwise."""
    mid = _mesh_id(d, mesh)
    V, Fc = _arrays(d, mid)
    return _outline_loops(V, frame_of(d, plane), gap, slab, cell, Fc)


def clearance_sketch(d, mesh, plane, gap, sketch_name, tol=0.3, slab=None, kind="auto"):
    """A sketch on `plane` whose outline clears the scan's silhouette by `gap` mm (fitted as lines and arcs, intent-snapped,
    dimensioned). Cut it from a body for a pocket, or offset from it to build a bracket round the scan. Returns {"sketch",
    "fit", "dof"}."""
    mid = _mesh_id(d, mesh)
    V, Fc = _arrays(d, mid)
    fr = frame_of(d, plane)
    loops = _outline_loops(V, fr, gap, slab, 0.25, Fc)
    if not loops:
        raise ValueError("the scan has no silhouette on that plane")
    L = loops[0]
    prof = _fit_one(L, True, kind, tol, {})
    with d.transaction("Clearance sketch"):
        s = _new_sketch(d, sketch_name, fr)
        _profile_to_sketch(s, prof, True)
        _scan.apply_intent(s, tol=tol)
        auto_dimension(s, points=L, max_dev=tol / 2)
    return {"sketch": s, "fit": sketch_fit_report(s, L), "dof": s.status()["dof"]}


# =========================================================================== fit_section, kinds

def _fit_ellipse(P):
    """Direct least squares (Fitzgibbon): {"center", "a", "b", "angle"} or None."""
    x, y = P[:, 0] - P[:, 0].mean(), P[:, 1] - P[:, 1].mean()
    D1 = np.c_[x * x, x * y, y * y]
    D2 = np.c_[x, y, np.ones_like(x)]
    S1, S2, S3 = D1.T @ D1, D1.T @ D2, D2.T @ D2
    try:
        T = -np.linalg.solve(S3, S2.T)
    except np.linalg.LinAlgError:
        return None
    M = S1 + S2 @ T
    C1 = np.array([[0, 0, 2], [0, -1, 0], [2, 0, 0]], float)
    try:
        M = np.linalg.solve(C1, M)
    except np.linalg.LinAlgError:
        return None
    w, v = np.linalg.eig(M)
    v = np.real(v)
    cond = 4 * v[0] * v[2] - v[1] ** 2
    k = np.flatnonzero(cond > 0)
    if not len(k):
        return None
    a1 = v[:, k[0]]
    a, b, c = a1
    dd, e, f = T @ a1
    den = b * b - 4 * a * c
    if abs(den) < 1e-18:
        return None
    x0 = (2 * c * dd - b * e) / den
    y0 = (2 * a * e - b * dd) / den
    num = 2 * (a * e * e + c * dd * dd - b * dd * e + den * f)
    root = math.sqrt((a - c) ** 2 + b * b)
    A = -math.sqrt(max(num * (a + c + root), 0)) / den
    B = -math.sqrt(max(num * (a + c - root), 0)) / den
    ang = 0.5 * math.atan2(-b, c - a)
    if A < B:
        A, B = B, A
        ang += math.pi / 2
    return {"center": [x0 + P[:, 0].mean(), y0 + P[:, 1].mean()], "a": float(A), "b": float(B), "angle": float(ang)}


def _ellipse_dist(P, el):
    c = np.asarray(el["center"])
    ca, sa = math.cos(el["angle"]), math.sin(el["angle"])
    Q = (P - c) @ np.array([[ca, -sa], [sa, ca]])
    t = np.arctan2(Q[:, 1] * el["a"], Q[:, 0] * el["b"])
    for _ in range(4):
        ex, ey = el["a"] * np.cos(t), el["b"] * np.sin(t)
        dx, dy = -el["a"] * np.sin(t), el["b"] * np.cos(t)
        g = (ex - Q[:, 0]) * dx + (ey - Q[:, 1]) * dy
        h = dx * dx + dy * dy + (ex - Q[:, 0]) * (-ex) + (ey - Q[:, 1]) * (-ey)
        t = t - g / np.where(np.abs(h) > 1e-12, h, 1e-12)
    return np.hypot(el["a"] * np.cos(t) - Q[:, 0], el["b"] * np.sin(t) - Q[:, 1])


def _fit_one(P, closed, kind, tol, kw):
    """A loop as a profile {"segments", "tangent_joins", "fillets", "family", "fit_report"} of the kind asked for."""
    P = np.asarray(P, float)

    def report(res):
        return {"median_mm": float(np.median(res)), "p90_mm": float(np.percentile(res, 90)), "max_mm": float(res.max())}
    if kind in ("circle", "auto") and closed:
        got = _scan._try_circle(P, tol) if kind == "auto" else None
        if kind == "circle" or got:
            c, r = F._fit_circle(P)
            res = np.abs(np.linalg.norm(P - c, axis=1) - r)
            return {"segments": [{"kind": "circle", "center": list(c), "r": float(r)}], "tangent_joins": [], "fillets": [],
                    "family": {"name": "circle"}, "fit_report": report(res)}
    if kind in ("slot", "auto") and closed:
        got = _scan._try_slot(P, tol * (3 if kind == "slot" else 1))
        if got:
            return {"segments": [], "slot": got, "tangent_joins": [], "fillets": [], "family": {"name": "slot"},
                    "fit_report": {"median_mm": got["error"], "p90_mm": got["error"], "max_mm": got["error"]}}
    if kind in ("ellipse", "auto") and closed:
        el = _fit_ellipse(P)
        if el is not None and el["b"] > 0:
            res = _ellipse_dist(P, el)
            if kind == "ellipse" or (np.percentile(res, 90) <= tol and el["a"] / el["b"] > 1.05):
                return {"segments": [dict(el, kind="ellipse")], "tangent_joins": [], "fillets": [], "family": {"name": "ellipse"},
                        "fit_report": report(res)}
    if kind == "symmetric":
        return F.fit_outline_symmetric(P, tol, **{k: v for k, v in kw.items() if k == "fillets_max"})
    if kind == "spline":
        return F.fit_closed_spline(P, tol=tol)
    if kind == "chain":
        fp = F.fit_pieces(P, closed, tol, smooth=True)
        segs = []
        for pc in fp["pieces"]:
            if pc["kind"] == "circle":
                segs.append({"kind": "circle", "center": list(pc["c"]), "r": float(pc["r"])})
            elif pc["kind"] == "line":
                segs.append({"kind": "line", "p0": list(pc["a"]), "p1": list(pc["b"])})
            else:
                m = pc["c"] + pc["r"] * np.array([math.cos(pc["start"] + pc["sweep"] / 2), math.sin(pc["start"] + pc["sweep"] / 2)])
                segs.append({"kind": "arc", "p0": list(pc["a"]), "p1": list(pc["b"]), "center": list(pc["c"]), "r": float(pc["r"]),
                             "mid": list(m)})
        res = F.residuals(P, segs)
        return {"segments": segs, "tangent_joins": list(fp.get("smooth") or []), "fillets": [], "family": {"name": "chain"},
                "fit_report": report(res)}
    return F.fit_outline(P, closed, tol, **{k: v for k, v in kw.items() if k in ("fillets_max", "min_len", "max_radius", "tangent_deg")})


def _profile_to_sketch(s, prof, closed):
    """A profile (lines, arcs, circles, ellipses, closed splines, a slot) into a sketch, joints shared, tangent joins held.
    Returns the curve ids."""
    if prof.get("slot"):
        return _scan._draw(s, prof["slot"])
    segs = prof["segments"]
    if len(segs) == 1 and segs[0]["kind"] == "circle":
        sg = segs[0]
        return _scan._draw(s, {"type": "circle", "center": sg["center"], "radius": sg["r"]})
    if len(segs) == 1 and segs[0]["kind"] == "ellipse":
        sg = segs[0]
        c = np.asarray(sg["center"], float)
        e = s.ellipse(tuple(float(x) for x in c), tuple(float(x) for x in c + sg["a"] * np.array([math.cos(sg["angle"]), math.sin(sg["angle"])])),
                      "%.6g mm" % sg["b"])
        return [str(e)]
    if len(segs) == 1 and segs[0]["kind"] == "spline":
        return _spline_into(s, np.asarray(segs[0]["dense"] if "dense" in segs[0] else segs[0]["points"], float), True,
                            len(segs[0]["points"]))
    b = _Batch(s)
    first = prev = None
    made = []
    for i, sg in enumerate(segs):
        last = i == len(segs) - 1
        a = prev if prev is not None else b.point(tuple(float(x) for x in sg["p0"]))[0]
        if first is None:
            first = a
        e = first if (closed and last) else b.point(tuple(float(x) for x in sg["p1"]))[0]
        if sg["kind"] == "line":
            made.append(b.curve("line", False, p0=a, p1=e))
        else:
            C = np.asarray(sg["center"], float)
            P0, M = np.asarray(sg["p0"], float) - C, np.asarray(sg["mid"], float) - C
            ccw = P0[0] * M[1] - P0[1] * M[0] > 0
            c, _ = b.point((float(C[0]), float(C[1])))
            made.append(b.curve("arc", False, center=c, start=a, end=e) if ccw else b.curve("arc", False, center=c, start=e, end=a))
        prev = e
    ids = b.send("Fit profile")["ids"]
    out = [ids[m] for m in made]
    joins = prof.get("tangent_joins") or []
    pairs = []
    for i, tj in enumerate(joins[:len(out)]):
        if tj and (i + 1 < len(out) or closed) and len(out) > 1:
            x, y = out[i], out[(i + 1) % len(out)]
            if not (segs[i]["kind"] == "line" and segs[(i + 1) % len(segs)]["kind"] == "line"):
                pairs.append((x, y))
    if pairs:
        _hold_tangents(s, pairs)
    return out


def _clip_loop(L, point, normal):
    """A closed loop clipped to the half-plane n . (p - point) >= 0 (Sutherland-Hodgman): the cut closed by a straight line
    along it."""
    n = np.asarray(normal, float)
    q = np.asarray(point, float)
    out = []
    m = len(L)
    for i in range(m):
        a, b = L[i], L[(i + 1) % m]
        da, db = (a - q) @ n, (b - q) @ n
        if da >= 0:
            out.append(a)
        if (da >= 0) != (db >= 0):
            t = da / (da - db)
            out.append(a + t * (b - a))
    return F._resample(np.asarray(out), True, 0.25) if len(out) >= 3 else None


def fit_section(d, body, plane="XY", sketch_name=None, offset=0.0, loop="all", tol=0.2, intent=True, dimension=True,
                kind="auto", fillets_max=None, clip=None):
    'CleanCAD fit section.'
    if kind == "auto" and not fillets_max and not clip:
        return _orig_fit_section(d, body, plane, sketch_name, offset, loop, tol, intent, dimension)
    mid = _scan._body_id(d, body)
    V, Fc = _arrays(d, mid)
    fr = frame_of(d, plane, offset)
    chains = [c for c in _cut(V, Fc, fr) if c["closed"] and len(c["uv"]) >= 6]
    loops = [c["uv"] for c in chains]
    for point, normal in clip or []:
        loops = [x for x in (_clip_loop(L, point, normal) for L in loops) if x is not None]
    if not loops:
        raise ValueError("the plane doesn't cut the scan (or the clip removed everything)")
    loops.sort(key=lambda L: -abs(F._area(L)))
    if loop != "all":
        loops = [loops[int(loop)]]
    kw = {"fillets_max": fillets_max} if fillets_max else {}
    fits = [(L, _fit_one(L, True, kind, tol, kw)) for L in loops]
    with d.transaction("Fit section"):
        s = _new_sketch(d, sketch_name, fr)
        for L, prof in fits:
            _profile_to_sketch(s, prof, True)
        kept = _scan.apply_intent(s, tol=max(tol, 0.1)) if intent else []
        dims_ = auto_dimension(s, points=np.concatenate([L for L, _ in fits]), max_dev=tol / 2) if dimension else []
    rep = sketch_fit_report(s, np.concatenate([L for L, _ in fits]))
    fl = []
    for _, prof in fits:
        for fi in prof.get("fillets", []):
            fl.append({"at": fi["at"], "world": fr.to_world([fi["at"]])[0].tolist(), "r": fi["r"]})
    return {"sketch": s, "dof": s.status()["dof"], "fit": {"p90_mm": rep["p90_mm"] if rep else None, "max_mm": rep["max_mm"] if rep else None},
            "loops": [p.get("family", {}).get("name") for _, p in fits], "intent": kept, "dimensions": dims_, "fillets": fl}


_orig_fit_section = _scan.fit_section


def apply_fillets(d, name, body, fillets, round_to=0.5):
    """Fillets a fit drew sharp (fit_section / fit_sweep with fillets_max) put back as fillet features on `body`: the edge
    nearest each corner's world point, one feature per radius (rounded to round_to mm). fillets: [{"world": [x, y, z], "r"}].
    Returns the feature names."""
    groups = {}
    for f in fillets:
        r = round(f["r"] / round_to) * round_to
        groups.setdefault(r, []).append(f["world"])
    names = []
    for r, ps in sorted(groups.items()):
        edges = []
        for p in ps:
            e = d.edges(body).near(p, 1)
            edges += list(e)
        n = name if len(groups) == 1 else "%s r%g" % (name, r)
        d.fillet(n, edges, "%g mm" % r)
        names.append(n)
    return names


# =========================================================================== lofts, datums

def fit_loft(d, mesh, name, levels, axis="Z", kind="spline", n_points=16, tol=0.3, pick="largest", op="new", ruled=False,
             deviation=True, on_fail="raise"):
    """A freeform body from the scan's sections: at each level along a world axis the cut's loop fitted (kind 'spline': a
    closed fit spline of n_points; or 'auto' / 'ellipse' / 'outline' / 'chain'), sketched, and lofted through. pick:
    'largest', or an (u, v) point: the loop nearest it at the first level, then the one nearest the last centre (follows a
    member that moves). on_fail='skip' leaves out a level that can't be fitted. Returns {"sections": [{level, p90_mm,
    max_mm}], "feature", "errors", "skipped", "deviation" (scan vs loft between the first and last level)}."""
    mid = _mesh_id(d, mesh)
    V, Fc = _arrays(d, mid)
    base = {"Z": "XY", "X": "YZ", "Y": "XZ"}[axis.upper()]
    k = "XYZ".index(axis.upper())
    sks, report, skipped = [], [], []
    track = None if pick == "largest" else np.asarray(pick, float)
    with d.transaction("Fit loft %s" % name):
        for i, h in enumerate(levels):
            fr = frame_of(d, base, h)
            loops = [c["uv"] for c in _cut(V, Fc, fr) if c["closed"] and len(c["uv"]) >= 8]
            if not loops:
                msg = "no closed section at %s = %g" % (axis, h)
                if on_fail != "skip":
                    raise ValueError(msg)
                skipped.append(msg)
                continue
            L = max(loops, key=lambda q: abs(F._area(q))) if track is None else \
                min(loops, key=lambda q: np.linalg.norm(q.mean(0) - track))
            track = L.mean(0) if pick != "largest" else None
            try:
                prof = F.fit_closed_spline(L, n_points=n_points, tol=tol) if kind == "spline" else _fit_one(L, True, kind, tol, {})
            except Exception as e:
                if on_fail != "skip":
                    raise ValueError("section at %s = %g: %s" % (axis, h, e)) from None
                skipped.append(str(e))
                continue
            s = _new_sketch(d, "%s s%d" % (name, i), fr)
            _profile_to_sketch(s, prof, True)
            if kind != "spline":
                _scan.apply_intent(s, tol=tol)
                auto_dimension(s, points=L, max_dev=tol / 2)
            sks.append(s)
            rep = sketch_fit_report(s, L)
            report.append({"level": h, "p90_mm": round(rep["p90_mm"], 3), "max_mm": round(rep["max_mm"], 3)})
        d.loft(name, sks, ruled=ruled, op=op)
    out = {"sections": report, "feature": name, "errors": d.errors.get(name), "skipped": skipped}
    if deviation and not out["errors"]:
        made = [b["id"] for b in d.bodies if b.get("createdBy") in (name, _fid(d, name))]
        if made:
            lo, hi = min(levels), max(levels)
            raw_points, raw = d._doc.mesh_distances(mid, json.dumps(made), 50000, True)
            P = np.frombuffer(raw_points, dtype=np.float32).reshape(-1, 3)
            e = np.frombuffer(raw, dtype=np.float32)
            sel = (P[:, k] >= lo) & (P[:, k] <= hi)
            out["deviation"] = _scan._stats(e[sel]) if sel.any() else None
    return out


def _nearest_surface(V, Fc, q):
    """The point on a mesh nearest q (over its triangles), and that triangle."""
    A, B, C = V[Fc[:, 0]], V[Fc[:, 1]], V[Fc[:, 2]]
    c = (A + B + C) / 3
    near = np.argsort(np.linalg.norm(c - q, axis=1))[:64]
    best = (np.inf, None, None)
    for t in near:
        p = _closest_on_triangle(q, A[t], B[t], C[t])
        dd = float(np.linalg.norm(p - q))
        if dd < best[0]:
            best = (dd, p, t)
    return best[1], best[2], best[0]


def _closest_on_triangle(p, a, b, c):
    ab, ac, ap = b - a, c - a, p - a
    d1, d2 = ab @ ap, ac @ ap
    if d1 <= 0 and d2 <= 0:
        return a
    bp = p - b
    d3, d4 = ab @ bp, ac @ bp
    if d3 >= 0 and d4 <= d3:
        return b
    vc = d1 * d4 - d3 * d2
    if vc <= 0 and d1 >= 0 and d3 <= 0:
        return a + ab * (d1 / (d1 - d3))
    cp = p - c
    d5, d6 = ab @ cp, ac @ cp
    if d6 >= 0 and d5 <= d6:
        return c
    vb = d5 * d2 - d1 * d6
    if vb <= 0 and d2 >= 0 and d6 <= 0:
        return a + ac * (d2 / (d2 - d6))
    va = d3 * d6 - d5 * d4
    if va <= 0 and (d4 - d3) >= 0 and (d5 - d6) >= 0:
        return b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)))
    den = 1.0 / (va + vb + vc)
    return a + ab * (vb * den) + ac * (vc * den)


def datum_plane(d, mesh, point, name, radius=3.0):
    """A construction plane tangent to the scan at the surface point nearest `point` (a plane fitted to the scan within
    radius). Returns {"feature", "point", "normal", "flatness_mm"}."""
    mid = _mesh_id(d, mesh)
    V, Fc = _arrays(d, mid)
    Q, t, _ = _nearest_surface(V, Fc, np.asarray(point, float))
    X = _samples_normals(V, Fc, radius / 6)[0]
    X = X[np.linalg.norm(X - Q, axis=1) <= radius]
    if len(X) < 10:
        raise ValueError("too few scan points within %g mm of %s" % (radius, _r(Q)))
    c = X.mean(0)
    w, v = np.linalg.eigh(np.cov((X - c).T))
    n = v[:, 0]
    tn = np.cross(V[Fc[t, 1]] - V[Fc[t, 0]], V[Fc[t, 2]] - V[Fc[t, 0]])
    if n @ tn < 0:
        n = -n
    flat = float(np.abs((X - c) @ n).max())
    o = Q - ((Q - c) @ n) * n
    e1 = _nearest_std_u(n)
    e2 = np.cross(n, e1)
    pts = [tuple(float(x) for x in p) for p in (o, o + 10 * e1, o + 10 * e2)]
    f = d.plane(name, type="three_points", points=pts)
    return {"feature": f, "point": o.tolist(), "normal": n.tolist(), "flatness_mm": flat}


def datum_point(d, mesh, point, name):
    """A construction point on the scan's surface nearest `point`. Returns {"feature", "point", "moved_mm"}."""
    mid = _mesh_id(d, mesh)
    V, Fc = _arrays(d, mid)
    Q, _, dd = _nearest_surface(V, Fc, np.asarray(point, float))
    f = d.point(name, type="vertex", point=tuple(float(x) for x in Q))
    return {"feature": f, "point": Q.tolist(), "moved_mm": float(dd)}


# =========================================================================== ideal shapes (named parameters, for fit_params)

def _param(d, name, value, comment):
    expr = value if isinstance(value, str) else "%.6g mm" % value
    if name in d.params:
        d.set(**{name: expr})
    else:
        d.param(name, expr, comment)
    return name


def d_section(d, s, prefix, w=28.0, h=14.0, rc=4.0, top=6.0):
    """A symmetric D-section about the sketch's v axis: a flat top {p}_top above the sketch origin (e.g. the sweep path),
    corner arcs (radius {p}_rc) tangent to it, one bottom arc tangent to both corners; overall width {p}_w, height {p}_h.
    Returns {"params", "curves"}; fit the parameters with cc.scan.fit_params."""
    s = _sk(d, s)
    pw = _param(d, prefix + "_w", w, "%s section width" % prefix)
    ph = _param(d, prefix + "_h", h, "%s section height" % prefix)
    pr = _param(d, prefix + "_rc", rc, "%s section corner radius" % prefix)
    pt = _param(d, prefix + "_top", top, "%s flat top above the path" % prefix)
    xc = w / 2 - rc
    # the bottom arc through (0, top - h), tangent inside to both corners: |cb - cr| = rb - rc
    rb = (xc ** 2 + (h - rc) ** 2 - rc ** 2) / (2 * (h - 2 * rc)) if h > 2 * rc + 1e-9 else \
        (xc ** 2 + (h - rc) ** 2) / (2 * (h - rc))
    yb = top - h + rb
    u = _unit(np.array([xc, top - rc - yb]))
    jr = np.array([0, yb]) + rb * u
    jl = jr * [-1, 1]
    b = _Batch(s)
    tl, _ = b.point((-xc, top))
    tr, _ = b.point((xc, top))
    cl, _ = b.point((-xc, top - rc))
    cr, _ = b.point((xc, top - rc))
    cb, _ = b.point((0.0, yb))
    pj_r, _ = b.point(tuple(jr))
    pj_l, _ = b.point(tuple(jl))
    hp, _ = b.point((0.0, top - h))
    topl = b.curve("line", False, p0=tl, p1=tr)
    ar = b.curve("arc", False, center=cr, start=pj_r, end=tr)
    bot = b.curve("arc", False, center=cb, start=pj_l, end=pj_r)
    al = b.curve("arc", False, center=cl, start=tl, end=pj_l)
    for x, y in ((topl, ar), (topl, al), (ar, bot), (al, bot)):
        b.con("tangent", x, y)
    b.con("symmetric", tl, tr, "Y")
    b.con("coincident", cb, "Y")
    b.con("coincident", hp, bot)
    b.con("coincident", hp, "Y")
    b.dim("radius", [ar], pr)
    b.dim("distance", [cl, cr], "%s - 2 * %s" % (pw, pr), orient="horizontal")
    b.dim("distance", [tl, hp], ph, orient="vertical")
    b.dim("distance", [tl, "X"], pt)
    ids = b.send("D-section")["ids"]
    return {"params": [pw, ph, pr, pt], "curves": [ids[x] for x in (topl, ar, bot, al)]}


def u_channel(d, s, prefix, width=35.0, end=0.0, length=60.0, end_shape="round", rc=8.0, R=30.0):
    """A U channel symmetric about the sketch's v axis: two parallel walls {p}_w apart, {p}_len long, closed by a round end
    (a semicircle whose far point is at v = {p}_end), or end_shape='flat': an end arc of radius {p}_R joined to the walls by
    corner arcs {p}_rc, all tangent. Returns {"params", "curves"}."""
    s = _sk(d, s)
    pw = _param(d, prefix + "_w", width, "%s channel width" % prefix)
    pe = _param(d, prefix + "_end", end, "%s channel end position" % prefix)
    pl = _param(d, prefix + "_len", length, "%s channel straight length" % prefix)
    b = _Batch(s)
    hw = width / 2
    if end_shape == "flat":
        pr = _param(d, prefix + "_rc", rc, "%s channel corner radius" % prefix)
        pR = _param(d, prefix + "_R", R, "%s channel end radius" % prefix)
        ye = end - R
        xc = hw - rc
        yc = ye + math.sqrt(max((R - rc) ** 2 - xc ** 2, 1e-6))
        u = _unit(np.array([xc, yc - ye]))
        J = np.array([0, ye]) + R * u
        ce, _ = b.point((0.0, ye))
        ccr, _ = b.point((xc, yc))
        ccl, _ = b.point((-xc, yc))
        jr, _ = b.point(tuple(J))
        jl, _ = b.point((-J[0], J[1]))
        wrt, _ = b.point((hw, yc))
        wlt, _ = b.point((-hw, yc))
        frp, _ = b.point((hw, yc - length))
        flp, _ = b.point((-hw, yc - length))
        top, _ = b.point((0.0, end)) if end else ("O", None)
        endarc = b.curve("arc", False, center=ce, start=jr, end=jl)
        cr = b.curve("arc", False, center=ccr, start=wrt, end=jr)
        cl = b.curve("arc", False, center=ccl, start=jl, end=wlt)
        wr = b.curve("line", False, p0=frp, p1=wrt)
        wl = b.curve("line", False, p0=wlt, p1=flp)
        front = b.curve("line", False, p0=flp, p1=frp)
        b.con("vertical", wr)
        b.con("vertical", wl)
        for x, y in ((wr, cr), (wl, cl), (cr, endarc), (cl, endarc)):
            b.con("tangent", x, y)
        b.con("coincident", ce, "Y")
        b.con("symmetric", frp, flp, "Y")
        b.con("equal", cl, cr)
        b.dim("radius", [cr], pr)
        b.dim("radius", [endarc], pR)
        b.dim("distance", [wrt, wlt], pw, orient="horizontal")
        b.con("coincident", top, endarc)
        if end:
            b.con("coincident", top, "Y")
            b.dim("distance", ["O", top], pe, orient="vertical")
        b.dim("distance", [wr], pl)
        ids = b.send("U channel")["ids"]
        return {"params": [pw, pe, pl, pr, pR], "curves": [ids[x] for x in (wr, cr, endarc, cl, wl, front)]}
    c, _ = b.point((0.0, end - hw))
    a, _ = b.point((hw, end - hw))
    e, _ = b.point((-hw, end - hw))
    fa, _ = b.point((hw, end - hw - length))
    fb, _ = b.point((-hw, end - hw - length))
    top, _ = b.point((0.0, end)) if end else ("O", None)
    arc = b.curve("arc", False, center=c, start=a, end=e)
    wr = b.curve("line", False, p0=fa, p1=a)
    wl = b.curve("line", False, p0=e, p1=fb)
    fr_ = b.curve("line", False, p0=fb, p1=fa)
    b.con("vertical", wr)
    b.con("vertical", wl)
    b.con("tangent", wr, arc)
    b.con("tangent", wl, arc)
    b.con("coincident", c, "Y")
    b.dim("radius", [arc], "%s / 2" % pw)
    b.con("coincident", top, arc)
    if end:
        b.con("coincident", top, "Y")
        b.dim("distance", ["O", top], pe, orient="vertical")
    b.dim("distance", [wr], pl)
    b.con("horizontal", fr_)
    ids = b.send("U channel")["ids"]
    return {"params": [pw, pe, pl], "curves": [ids[x] for x in (wr, arc, wl, fr_)]}


def slab(d, s, prefix, length=50.0, t=17.0, angle=-24.0, center=(0.0, 0.0), ends="square"):
    """A uniform slab: two parallel faces {p}_t apart, tilted {p}_ang from the sketch's u axis, centred at {p}_cu / {p}_cv.
    ends='square': ends square to the faces, overall length {p}_len (round the corners with a fillet feature afterwards,
    usually how it was designed); ends='round': semicircle ends, {p}_len between their centres. Returns {"params",
    "curves"}."""
    s = _sk(d, s)
    pl = _param(d, prefix + "_len", length, "%s length" % prefix)
    pt = _param(d, prefix + "_t", t, "%s thickness" % prefix)
    pa = _param(d, prefix + "_ang", "%g deg" % abs(angle), "%s tilt from the sketch's u axis (%s)" % (prefix, "down" if angle < 0 else "up"))
    pu = _param(d, prefix + "_cu", center[0], "%s centre u" % prefix)
    pv = _param(d, prefix + "_cv", center[1], "%s centre v" % prefix)
    a = math.radians(angle)
    dv = np.array([math.cos(a), math.sin(a)])
    n = np.array([-dv[1], dv[0]])
    C = np.asarray(center, float)
    b = _Batch(s)
    mid, _ = b.point(tuple(C + [1e-6, 1e-6]))
    if ends == "square":
        q = [C - dv * length / 2 + n * t / 2, C + dv * length / 2 + n * t / 2, C + dv * length / 2 - n * t / 2,
             C - dv * length / 2 - n * t / 2]
        P = [b.point(tuple(x))[0] for x in q]
        ls = [b.curve("line", False, p0=P[i], p1=P[(i + 1) % 4]) for i in range(4)]
        top, e2, bot, e1 = ls
        b.con("parallel", top, bot)
        b.con("perpendicular", top, e1)
        b.con("perpendicular", top, e2)
        b.dim("distance", [top], pl)
        b.dim("distance", [P[0], bot], pt)
        diag = b.curve("line", True, p0=P[0], p1=P[2])
        b.con("midpoint", mid, diag)
        curves = ls
    else:
        c1, c2 = C - dv * length / 2, C + dv * length / 2
        r = t / 2
        p1, p2 = b.point(tuple(c1 + n * r))[0], b.point(tuple(c2 + n * r))[0]
        p3, p4 = b.point(tuple(c2 - n * r))[0], b.point(tuple(c1 - n * r))[0]
        k1, k2 = b.point(tuple(c1))[0], b.point(tuple(c2))[0]
        top = b.curve("line", False, p0=p1, p1=p2)
        bot = b.curve("line", False, p0=p3, p1=p4)
        e2 = b.curve("arc", False, center=k2, start=p3, end=p2)
        e1 = b.curve("arc", False, center=k1, start=p1, end=p4)
        for x, y in ((top, e2), (bot, e2), (top, e1), (bot, e1)):
            b.con("tangent", x, y)
        b.con("equal", e1, e2)
        b.dim("radius", [e1], "%s / 2" % pt)
        axis = b.curve("line", True, p0=k1, p1=k2)
        b.dim("distance", [axis], pl)
        b.con("midpoint", mid, axis)
        top_line = axis
        curves = [top, e2, bot, e1]
    b.dim("distance", ["O", mid], pu, orient="horizontal")
    b.dim("distance", ["O", mid], pv, orient="vertical")
    b.dim("angle", [curves[0] if ends == "square" else top_line, "X"], pa)
    ids = b.send("Slab")["ids"]
    return {"params": [pl, pt, pa, pu, pv], "curves": [ids[x] for x in curves]}


# =========================================================================== members

def _member_frame(o, t, ref):
    """A sheet through o square to t, its u as near ref as can be."""
    t = _unit(t)
    x = np.asarray(ref, float) - (np.asarray(ref, float) @ t) * t
    if np.linalg.norm(x) < 1e-6:
        x = np.eye(3)[np.argmin(np.abs(t))]
        x = x - (x @ t) * t
    x = _unit(x)
    return Frame(o, x, np.cross(t, x))


def _area_centroid(L):
    c = F._centroid(L, True)
    return c, abs(F._area(L))


def trace_spine(d, mesh, start, direction, step=4.0, ref=(1, 0, 0), max_steps=400, area_jump=1.6, both=False):
    """A member's centreline: from `start` (a point inside it) along `direction`, the scan cut square to the current
    direction, a step on to the next section's centre, turning to follow, till the section's area jumps (by area_jump x: a
    junction or an end). both=True traces back too. ref: the sections' u (the mirror plane's normal keeps them upright).
    Returns {"points" (n, 3), "tangents", "areas", "stopped"}: points are section area centroids."""
    mid = _mesh_id(d, mesh)
    V, Fc = _arrays(d, mid)

    def run(p, t):
        pts, tans, areas, why = [], [], [], "max_steps"
        prev = None
        for _ in range(max_steps):
            fr = _member_frame(p, t, ref)
            loops = [c["uv"] for c in _cut(V, Fc, fr) if c["closed"]]
            if not loops:
                why = "left the mesh"
                break
            L = min(loops, key=lambda q: np.linalg.norm(_area_centroid(q)[0]))
            c2, a = _area_centroid(L)
            if np.linalg.norm(c2) > 3 * step + math.sqrt(a):
                why = "lost the member"
                break
            if areas and (a > area_jump * np.median(areas[-5:]) or a < np.median(areas[-5:]) / area_jump):
                why = "area jump (%.0f -> %.0f mm2): junction or end" % (np.median(areas[-5:]), a)
                break
            c = fr.to_world(c2)[0]
            if prev is not None:
                t = _unit(0.6 * t + 0.4 * _unit(c - prev))
            pts.append(c)
            tans.append(t)
            areas.append(a)
            prev = c
            p = c + t * step
        return pts, tans, areas, why
    start, d0 = np.asarray(start, float), _unit(direction)
    P, T, A, why = run(start, d0)
    if both:
        Pb, Tb, Ab, why_b = run(start - d0 * step, -d0)
        P = Pb[::-1] + P
        T = [-t for t in Tb[::-1]] + T
        A = Ab[::-1] + A
        why = {"back": why_b, "forward": why}
    P = np.array(P)
    if len(P) >= 3:
        T = np.gradient(P, axis=0)
        T /= np.linalg.norm(T, axis=1)[:, None]
    return {"points": P, "tangents": np.asarray(T), "areas": np.asarray(A), "stopped": why}


def fit_path(d, points, plane, sketch_name, tol=0.5, extend=(0.0, 0.0), tangent=True, dimension=True, max_segments=8):
    """A path sketch on `plane` (usually the mirror plane) through 3D points (a spine): a tangent chain of lines and arcs,
    the fewest within tol (tangent=False: split and fit, joints may kink), intent-snapped and dimensioned. extend=(a, b)
    runs the ends on along their tangents by a / b mm (into the bodies the member joins). Returns {"sketch", "curves" (ids
    in order, for sweep), "fit", "dof", "off_plane_mm", "segments"}."""
    fr = frame_of(d, plane)
    P = np.asarray(points, float)
    UV = fr.to_uv(P)
    off = float(np.abs(fr.height(P)).max())
    if extend[0] or extend[1]:
        k = max(2, len(UV) // 10)
        t0 = _unit(UV[0] - UV[min(k, len(UV) - 1)])
        t1 = _unit(UV[-1] - UV[max(-1 - k, -len(UV))])
        st = float(np.median(np.linalg.norm(np.diff(UV, axis=0), axis=1)))
        pre = [UV[0] + t0 * x for x in np.arange(extend[0], 0, -st)] if extend[0] else []
        post = [UV[-1] + t1 * x for x in np.arange(st, extend[1] + 1e-9, st)] if extend[1] else []
        UV = np.vstack([np.array(pre).reshape(-1, 2), UV, np.array(post).reshape(-1, 2)])
    with d.transaction("Fit path %s" % sketch_name):
        s = _new_sketch(d, sketch_name, fr)
        if tangent:
            fp = F.fit_pieces(F._resample(UV, False, max(F._length(UV, False) / 600, 0.05)), False, tol=tol, smooth=True)
            made = _draw_pieces(s, fp["pieces"], False)
            ids = [m[0] for m in made]
            pairs = [(ids[t], ids[t + 1]) for t, tan in enumerate(fp.get("smooth") or []) if tan and t + 1 < len(ids)]
            if pairs:
                _hold_tangents(s, pairs)
            kinds = "".join(m[1]["kind"][0] for m in made)
        else:
            prof = F.fit_outline(UV, False, tol)
            ids = _profile_to_sketch(s, prof, False)
            kinds = "".join(g["kind"][0] for g in prof["segments"])
        _scan.apply_intent(s, tol=tol, symmetric=False)
        if dimension:
            auto_dimension(s, points=UV, max_dev=tol / 2)
    return {"sketch": s, "curves": ids, "fit": sketch_fit_report(s, UV), "dof": s.status()["dof"], "off_plane_mm": off,
            "segments": kinds}


def _path_polyline(d, s, curves=None):
    """A path sketch's curves end to end in the world: (points (n, 3), ids in order)."""
    loops, by = _loops_of(s, curves)
    if not loops:
        raise ValueError("the path sketch has no chain")
    order, _closed = max(loops, key=lambda lp: sum(len(_curve_poly(by[c], s.points)) for c, _ in lp[0]))
    fr = sketch_frame(d, s)
    P = _loop_polygon(order, by, s.points)
    keep = np.r_[True, np.linalg.norm(np.diff(P, axis=0), axis=1) > 1e-9]
    return fr.to_world(P[keep]), [c for c, _ in order]


def _along(P, t):
    """The point and unit tangent at fraction t of a 3D polyline's length."""
    seg = np.linalg.norm(np.diff(P, axis=0), axis=1)
    s = np.r_[0, np.cumsum(seg)]
    x = t * s[-1]
    i = int(np.clip(np.searchsorted(s, x) - 1, 0, len(seg) - 1))
    f = (x - s[i]) / max(seg[i], 1e-12)
    return P[i] + f * (P[i + 1] - P[i]), _unit(P[i + 1] - P[i])


def fit_sweep(d, mesh, name, path_sketch, curves=None, stations=12, ref=(1, 0, 0), kind="auto", tol=0.3, skip_ends=0.12,
              op="new", fillets_max=None, symmetric=True, template=None, round_to=0.5):
    """One constant profile swept along a path sketch: the scan cut square to the path at `stations` places (skip_ends of
    its length left out at each end: they blend into other bodies), overlaid in the path's frame (u = ref), fitted once
    (kind as fit_section; 'auto': circle / slot / ellipse, else symmetric about the path's plane), dimensioned, sketched
    square to the path at its start and swept. template: an ideal profile (a function (d, sketch) -> {"params"}, such as
    lambda d, s: cc.scan.d_section(d, s, "arm")) whose parameters are fitted to the sections instead. Returns {"sketch",
    "feature", "profile_fit", "variation" (each station's p90 off the common profile), "fillets", "params", "errors"}."""
    mid = _mesh_id(d, mesh)
    V, Fc = _arrays(d, mid)
    ps = _sk(d, path_sketch)
    P, ids = _path_polyline(d, ps, curves)
    clouds = []
    for t in np.linspace(skip_ends, 1 - skip_ends, stations):
        o, tg = _along(P, t)
        fr = _member_frame(o, tg, ref)
        loops = [c["uv"] for c in _cut(V, Fc, fr) if c["closed"]]
        if not loops:
            continue
        L = min(loops, key=lambda q: np.linalg.norm(_area_centroid(q)[0]))
        clouds.append(F._resample(L, True, F._length(L, True) / 200))
    if len(clouds) < 2:
        raise ValueError("fewer than 2 sections found along the path")
    Pc = np.concatenate(clouds)
    c = Pc.mean(0)
    ang = np.arctan2(Pc[:, 1] - c[1], Pc[:, 0] - c[0])
    bins = np.linspace(-math.pi, math.pi, 241)
    ring = []
    for a0, a1 in zip(bins[:-1], bins[1:]):
        sel = (ang >= a0) & (ang < a1)
        if sel.any():
            ring.append(np.median(Pc[sel], axis=0))
    ring = np.array(ring)
    prof = None
    if template is None:
        if kind == "auto" and symmetric:
            prof = _fit_one(ring, True, "auto", tol, {})
            if prof.get("family", {}).get("name") in ("outline", None):
                prof = _fit_one(ring, True, "symmetric", tol, {"fillets_max": fillets_max} if fillets_max else {})
        else:
            prof = _fit_one(ring, True, kind, tol, {"fillets_max": fillets_max} if fillets_max else {})
    o0, t0 = _along(P, 0.0)
    fr0 = _member_frame(o0, t0, ref)
    fitted = None
    with d.transaction("Fit sweep %s" % name):
        s = _new_sketch(d, name + " profile", fr0)
        if template is not None:
            tp = template(d, s)
            fitted = _scan.fit_params(d, s, tp["params"], ring, round_to=round_to, tol=tol)
        else:
            _profile_to_sketch(s, prof, True)
            _scan.apply_intent(s, tol=tol, symmetric=symmetric)
            auto_dimension(s, points=ring, max_dev=tol / 2)
        d.sweep(name, s, [ps.ref(c) for c in ids], op=op)
    var = [round(sketch_fit_report(s, C)["p90_mm"], 3) for C in clouds]
    fl = [{"at": f["at"], "r": f["r"], "world": fr0.to_world([f["at"]])[0].tolist()} for f in (prof or {}).get("fillets", [])]
    return {"sketch": s, "feature": name, "profile_fit": sketch_fit_report(s, ring), "variation": var, "dof": s.status()["dof"],
            "path_length": float(np.linalg.norm(np.diff(P, axis=0), axis=1).sum()), "fillets": fl, "errors": d.errors.get(name),
            "params": fitted["values"] if fitted else None, "ring": ring}


def _tube_loop(V, Fc, p, t, ref):
    fr = _member_frame(p, t, ref)
    chains = _cut(V, Fc, fr)
    closed = [c["uv"] for c in chains if c["closed"] and len(c["uv"]) > 4]
    inside = [L for L in closed if _pip((0.0, 0.0), L)]
    if not inside:
        near_open = [c["uv"] for c in chains if not c["closed"]]
        if near_open and min(np.linalg.norm(L, axis=1).min() for L in near_open) < 3 * max(
                [np.ptp(L, axis=0).max() for L in near_open] + [1.0]):
            return "open"
        return "lost"
    L = min(inside, key=lambda q: abs(F._area(q)))
    c2, a = _area_centroid(L)
    Q = L - c2
    w, Vv = np.linalg.eigh(np.cov(Q.T))
    ext = [float(np.ptp(Q @ Vv[:, k])) for k in (1, 0)]
    return fr.to_world(c2)[0], ext[0], ext[1], a, fr


def tube_trace(d, mesh, start, direction, both=False, step=None, max_length=3000.0, jump=0.15, ref=(1, 0, 0), tol=0.2,
               path=None, max_segments=6):
    """Follow a tube (an arm, a handle, a pipe) through the scan: cut square to it, take the closed loop round the centre
    (centre, major and minor size), step on from the last centres, and stop where the loop is lost, the wall opens, or the
    size jumps by more than `jump` (15 %: a flange, a junction); a smaller step in size goes into warnings. both=True
    follows it both ways. The centres are then fitted as one chain of straights and tangent bends in their plane: route
    (with the tube's size on each run), residual, startPlane (square to the route at its start). path='name' also draws the
    route as a path sketch (fit_path) for fit_sweep. Returns {"stations", "stops", "route", "runs", "residual",
    "startPlane", "plane", "warnings", "size", "centres", "path"}."""
    mid = _mesh_id(d, mesh)
    V, Fc = _arrays(d, mid)
    start, d0 = np.asarray(start, float), _unit(direction)
    first = _tube_loop(V, Fc, start, d0, ref)
    if isinstance(first, str):
        raise ValueError("no closed loop round start square to direction (%s)" % first)
    c0, maj0, min0, _, _ = first
    step = float(step or max(maj0 / 8, 0.5))
    warnings = []

    def run(c, t, sign):
        st, why, travelled = [], "maxLengthMm", 0.0
        sizes = [maj0]
        prev = c
        while travelled < max_length:
            p = prev + t * step
            res = _tube_loop(V, Fc, p, t, ref)
            if isinstance(res, str):
                why = "loop lost" if res == "lost" else "wall open"
                break
            cn = res[0]
            tn = _unit(0.5 * t + 0.5 * _unit(cn - prev)) if np.linalg.norm(cn - prev) > 1e-9 else t
            res2 = _tube_loop(V, Fc, cn, tn, ref)
            if not isinstance(res2, str):
                res = res2
            cn, maj, mnr, area, _ = res
            med = float(np.median(sizes[-5:]))
            ch = maj / med - 1
            if abs(ch) > jump:
                why = "size jump %.1f -> %.1f mm (%+.0f %%): a flange, junction or end" % (med, maj, 100 * ch)
                break
            if abs(ch) > jump / 3:
                warnings.append("size step %.1f -> %.1f mm near %s (a cuff, a weld?)" % (med, maj, np.round(cn, 2).tolist()))
            travelled += float(np.linalg.norm(cn - prev))
            sizes.append(maj)
            st.append({"at": cn, "dir": tn * sign, "major": maj, "minor": mnr, "area": area})
            t, prev = tn, cn
        return st, {"why": why, "at": np.round(prev, 3).tolist(), "travelled": round(travelled, 2)}
    s0 = {"at": c0, "dir": d0, "major": maj0, "minor": min0, "area": first[3]}
    fw, stop_f = run(c0, d0, 1.0)
    stations, stops = [s0] + fw, {"forward": stop_f}
    if both:
        bw, stop_b = run(c0, -d0, -1.0)
        stations = bw[::-1] + stations
        stops["back"] = stop_b
    P = np.array([s["at"] for s in stations])
    out = {"stations": len(stations), "stops": stops, "warnings": warnings,
           "size": {"major": round(float(np.median([s["major"] for s in stations])), 3),
                    "minor": round(float(np.median([s["minor"] for s in stations])), 3)}, "centres": np.round(P, 4)}
    if len(P) < 4:
        out["warnings"].append("too few stations to fit a route")
        return out
    cen = P.mean(0)
    w, Vv = np.linalg.eigh(np.cov((P - cen).T))
    nrm = Vv[:, 0]
    off = float(np.abs((P - cen) @ nrm).max())
    length = float(np.linalg.norm(np.diff(P, axis=0), axis=1).sum())
    if off > max(1.0, 0.02 * length):
        out["warnings"].append("the centres leave a plane by %.2f mm: route not fitted (a 3D route); centres given" % off)
        return out
    u = Vv[:, 2]
    fr = Frame(cen, u, np.cross(nrm, u))
    UV = fr.to_uv(P)
    fp = F.fit_pieces(F._resample(UV, False, max(length / 600, 0.05)), False, tol=max(tol, 1e-3), smooth=True)
    pcs = fp["pieces"]
    route = []
    res_all = []
    for pc in pcs:
        a, b = np.asarray(pc["a"], float), np.asarray(pc["b"], float)
        if pc["kind"] == "line":
            row = {"kind": "straight", "start": np.round(fr.to_world(a)[0], 3).tolist(), "end": np.round(fr.to_world(b)[0], 3).tolist(),
                   "length": round(float(np.linalg.norm(b - a)), 3)}
            dirw = _unit(fr.to_world(b)[0] - fr.to_world(a)[0])
            row["fromZDeg"] = round(math.degrees(math.acos(min(1.0, abs(dirw[2])))), 2)
        else:
            row = {"kind": "bend", "center": np.round(fr.to_world(pc["c"])[0], 3).tolist(), "radius": round(float(pc["r"]), 3),
                   "angleDeg": round(abs(math.degrees(pc.get("sweep", 0.0))), 2), "start": np.round(fr.to_world(a)[0], 3).tolist(),
                   "end": np.round(fr.to_world(b)[0], 3).tolist()}
        dd = np.abs(F._dist(pc, UV))
        res_all.append(dd)
        route.append(row)
    D = np.stack(res_all, 1)
    own = np.argmin(D, axis=1)
    for k, row in enumerate(route):
        sel = [s for s, o in zip(stations, own) if o == k]
        if sel:
            row["major"] = round(float(np.median([s["major"] for s in sel])), 3)
            row["minor"] = round(float(np.median([s["minor"] for s in sel])), 3)
    res = D[np.arange(len(UV)), own]
    out["route"] = route
    out["runs"] = [{k: r[k] for k in ("kind", "length", "radius", "angleDeg", "major", "minor") if k in r} for r in route]
    out["residual"] = {"rms": round(float(np.sqrt(np.mean(res ** 2))), 4), "max": round(float(res.max()), 4)}
    pc0 = pcs[0]
    t0 = F._travel(pc0, pc0["a"], pc0["pts"], False)
    tw = _unit(t0[0] * fr.u + t0[1] * fr.v)
    x0 = _member_frame(fr.to_world(pc0["a"])[0], tw, ref).u
    out["startPlane"] = {"origin": np.round(fr.to_world(pc0["a"])[0], 4).tolist(), "normal": np.round(tw, 6).tolist(),
                         "x_dir": np.round(x0, 6).tolist()}
    out["plane"] = {"origin": np.round(cen, 4).tolist(), "normal": np.round(fr.n, 6).tolist(), "x_dir": np.round(u, 6).tolist(),
                    "offPlaneMm": round(off, 4)}
    if path:
        fpth = fit_path(d, P, fr, path, tol=tol, max_segments=max_segments)
        out["path"] = {"sketch": path, "curves": fpth["curves"], "dof": fpth["dof"], "fit": fpth["fit"], "segments": fpth["segments"]}
    return out


# =========================================================================== surfaces

def _region_box(region):
    if isinstance(region, dict) and "box" in region:
        b = region["box"]
        return [list(map(float, b["min"])), list(map(float, b["max"]))] if isinstance(b, dict) else [list(map(float, b[0])), list(map(float, b[1]))]
    if isinstance(region, (list, tuple)) and len(region) == 2:
        return [list(map(float, region[0])), list(map(float, region[1]))]
    raise ValueError("region: {'box': {'min', 'max'}} (or [lo, hi])")


def _region_read(d, mid, body_ids, box, normal=None):
    """How close the bodies sit to the scan inside a box: {"rms", "max", "p90", "points"}, and the worst place."""
    raw_points, raw = d._doc.mesh_distances(mid, json.dumps(body_ids), 50000, True)
    P = np.frombuffer(raw_points, dtype=np.float32).reshape(-1, 3)
    e = np.frombuffer(raw, dtype=np.float32)
    lo, hi = np.asarray(box[0]), np.asarray(box[1])
    sel = np.all((P >= lo) & (P <= hi), axis=1)
    if not sel.any():
        return {"points": 0}
    a = np.abs(e[sel])
    k = int(np.argmax(a))
    return {"rms": _r(np.sqrt(np.mean(a * a))), "max": _r(a.max()), "p90": _r(np.percentile(a, 90)), "points": int(sel.sum()),
            "worst": {"at": _r(P[sel][k], 3), "mm": _r(e[sel][k])}}


def surface_fit(d, name, region, mesh=None, shape="freeform", fit=None, extend=None):
    'CleanCAD surface fit.'
    if shape != "freeform":
        raise ValueError("shape %r: CleanCAD's surface from a scan is freeform; fit_plane / fit_cylinder read the others" % shape)
    fit = dict(fit or {})
    mid = _mesh_id(d, mesh)
    box = _region_box(region)
    if isinstance(region, dict) and (region.get("normal") or region.get("exclude")):
        raise ValueError("region normal / exclude aren't ported: give a box round the sheet's part of the scan")
    ext = extend if extend is not None else float(fit.get("expandPct", 0.0)) / 100.0
    feat = _scan.surface(d, name, mid, box=box, grid=fit.get("net"), smooth=fit.get("smoothness", 0.01), extend=ext)
    return surface_read(d, feat, mesh=mid)


def surface_read(d, name, mesh=None):
    """A surface feature's fit to the scan inside its region: {"feature", "status", "rms", "max", "p90", "points", "worst"}."""
    f = _feature(d, name)
    mid = _mesh_id(d, mesh or f["data"].get("mesh"))
    status = next((t[2] for t in d.timeline() if t[0] == f["name"]), None)
    out = {"feature": f["name"], "status": status, "errors": d.errors.get(f["name"])}
    made = [b["id"] for b in d.bodies if b.get("createdBy") in (f["name"], f["id"])]
    box = f["data"].get("box")
    if made and box:
        out.update(_region_read(d, mid, made, box))
        out["body"] = made[0]
    return out


def _inside_scan(V, Fc, Q):
    """Is each point inside the closed scan? (Rays along +Z counted through its triangles.)"""
    A, B, C = V[Fc[:, 0]], V[Fc[:, 1]], V[Fc[:, 2]]
    out = np.zeros(len(Q), bool)
    lo2, hi2 = np.minimum(np.minimum(A, B), C)[:, :2], np.maximum(np.maximum(A, B), C)[:, :2]
    for i, q in enumerate(Q):
        sel = np.all((lo2 <= q[:2]) & (hi2 >= q[:2]), axis=1)
        a, b, c = A[sel], B[sel], C[sel]
        v0, v1 = b - a, c - a
        den = v0[:, 0] * v1[:, 1] - v0[:, 1] * v1[:, 0]
        ok = np.abs(den) > 1e-15
        w = q[:2] - a[:, :2]
        s_ = (w[:, 0] * v1[:, 1] - w[:, 1] * v1[:, 0]) / np.where(ok, den, 1)
        t_ = (v0[:, 0] * w[:, 1] - v0[:, 1] * w[:, 0]) / np.where(ok, den, 1)
        hit = ok & (s_ >= 0) & (t_ >= 0) & (s_ + t_ <= 1)
        z = a[:, 2] + s_ * v0[:, 2] + t_ * v1[:, 2]
        out[i] = int(np.sum(hit & (z > q[2]))) % 2 == 1
    return out


def trim(d, name, tools, mesh=None, cells=None, op="new"):
    """Sheets, bodies and planes closed into a solid against the scan: Boundary Fill of the tools, the cells taken those the
    scan says are inside it (each cell is offered points well inside the scan; a cell any of them falls in is kept), or
    cells= points you give. Returns {"feature", "status", "volume", "errors", "cells"}."""
    mid = _mesh_id(d, mesh)
    V, Fc = _arrays(d, mid)
    if cells is None:
        lo, hi = V.min(0), V.max(0)
        n = 9
        g = np.stack(np.meshgrid(*[np.linspace(lo[k], hi[k], n + 2)[1:-1] for k in range(3)], indexing="ij"), -1).reshape(-1, 3)
        inside = _inside_scan(V, Fc, g)
        cand = g[inside]
        if not len(cand):
            raise ValueError("no point found inside the scan: is it closed? give cells=")
        cells = [tuple(float(x) for x in p) for p in cand]
    feat = d.boundary_fill(name, tools, cells=cells, op=op)
    made = [b for b in d.bodies if b.get("createdBy") in (name, _fid(d, name))]
    return {"feature": feat, "status": next((t[2] for t in d.timeline() if t[0] == name), None), "errors": d.errors.get(name),
            "volume": round(sum(b["volume"] for b in made), 3) if made else None, "cells": len(cells)}


def _dijkstra(n, adj, src):
    import heapq
    dist = np.full(n, np.inf)
    pred = np.full(n, -1)
    dist[src] = 0
    h = [(0.0, src)]
    while h:
        dd, u = heapq.heappop(h)
        if dd > dist[u]:
            continue
        for v, w in adj[u]:
            nd = dd + w
            if nd < dist[v]:
                dist[v] = nd
                pred[v] = u
                heapq.heappush(h, (nd, v))
    return dist, pred


def _longest_path(V, edges):
    ids, inv = np.unique(edges, return_inverse=True)
    inv = inv.reshape(-1, 2)
    n = len(ids)
    if n < 2:
        return None
    w = np.linalg.norm(V[edges[:, 0]] - V[edges[:, 1]], axis=1)
    adj = [[] for _ in range(n)]
    for (a, b), x in zip(inv.tolist(), w.tolist()):
        adj[a].append((b, x))
        adj[b].append((a, x))
    d0, _ = _dijkstra(n, adj, 0)
    d0[~np.isfinite(d0)] = -1
    a = int(np.argmax(d0))
    da, pred = _dijkstra(n, adj, a)
    da[~np.isfinite(da)] = -1
    b = int(np.argmax(da))
    path = [b]
    while path[-1] != a and pred[path[-1]] >= 0:
        path.append(int(pred[path[-1]]))
    return ids[np.array(path[::-1])]


def _chains_of(V, edges, band, min_len):
    rest = edges
    out = []
    for _ in range(64):
        if len(rest) == 0:
            break
        ch = _longest_path(V, rest)
        if ch is None or len(ch) < 2:
            break
        L = np.sum(np.linalg.norm(np.diff(V[ch], axis=0), axis=1))
        if L < min_len:
            break
        out.append(ch)
        allc = V[np.concatenate(out)]
        d0, _ = F.nearest(allc, V[rest[:, 0]])
        d1, _ = F.nearest(allc, V[rest[:, 1]])
        rest = rest[(d0 > band) | (d1 > band)]
    return out


def _split_turns(P, deg, win):
    if len(P) < 3:
        return [P]
    L = np.r_[0, np.cumsum(np.linalg.norm(np.diff(P, axis=0), axis=1))]
    cuts = []
    for k in range(1, len(P) - 1):
        a = min(int(np.searchsorted(L, L[k] - win)), k - 1)      # (sparse points: the neighbours)
        b = max(min(int(np.searchsorted(L, L[k] + win)), len(P) - 1), k + 1)
        u, v = P[k] - P[a], P[b] - P[k]
        c = u @ v / max(np.linalg.norm(u) * np.linalg.norm(v), 1e-12)
        if np.degrees(np.arccos(np.clip(c, -1, 1))) > deg:
            cuts.append(k)
    if not cuts:
        return [P]
    groups, cur = [], [cuts[0]]
    for k in cuts[1:]:
        if L[k] - L[cur[-1]] <= win:
            cur.append(k)
        else:
            groups.append(cur)
            cur = [k]
    groups.append(cur)
    pieces, a = [], 0
    for k in [g[len(g) // 2] for g in groups]:
        pieces.append(P[a:k + 1])
        a = k
    pieces.append(P[a:])
    return pieces


def _dp3(P, tol):
    keep = {0, len(P) - 1}
    stack = [(0, len(P) - 1)]
    while stack:
        a, b = stack.pop()
        if b <= a + 1:
            continue
        dv = P[b] - P[a]
        ln = np.linalg.norm(dv)
        seg = P[a + 1:b] - P[a]
        dist = np.linalg.norm(seg, axis=1) if ln < 1e-12 else np.linalg.norm(np.cross(seg, dv / ln), axis=1)
        i = int(np.argmax(dist))
        if dist[i] > tol:
            keep.add(a + 1 + i)
            stack += [(a, a + 1 + i), (a + 1 + i, b)]
    return sorted(keep)


def network_suggest_creases(d, mesh=None, box=None, strongDeg=25.0, weakDeg=12.0, limit=40, min_len=None, merge=None):
    'CleanCAD network suggest creases.'
    mid = _mesh_id(d, mesh)
    V, Fc = _arrays(d, mid)
    E = np.vstack([Fc[:, [0, 1]], Fc[:, [1, 2]], Fc[:, [2, 0]]])
    sp = min(float(np.median(np.linalg.norm(V[E[:, 0]] - V[E[:, 1]], axis=1))), float(np.linalg.norm(np.ptp(V, axis=0))) / 200)
    min_len = min_len or max(3.0, 8 * sp)
    fid = np.tile(np.arange(len(Fc)), 3)
    Es = np.sort(E, axis=1)
    key = Es[:, 0].astype(np.int64) * len(V) + Es[:, 1]
    order = np.argsort(key, kind="stable")
    ks = key[order]
    pair = np.nonzero(ks[1:] == ks[:-1])[0]
    f1, f2 = fid[order[pair]], fid[order[pair + 1]]
    N = np.cross(V[Fc[:, 1]] - V[Fc[:, 0]], V[Fc[:, 2]] - V[Fc[:, 0]])
    N /= np.maximum(np.linalg.norm(N, axis=1), 1e-30)[:, None]
    fold = np.degrees(np.arccos(np.clip((N[f1] * N[f2]).sum(1), -1, 1)))
    edges = Es[order[pair]]
    if box is not None:
        lo, hi = np.asarray(box["min"], float), np.asarray(box["max"], float)
        mid_ = V[edges].mean(1)
        inb = np.all((mid_ >= lo) & (mid_ <= hi), axis=1)
        edges, fold = edges[inb], fold[inb]
    weak = fold > weakDeg
    edges, fold = edges[weak], fold[weak]
    if not len(edges):
        return []
    parent = np.arange(len(V))

    def find(x):
        while parent[x] != x:
            parent[x] = parent[parent[x]]
            x = parent[x]
        return x
    for a, b in edges.tolist():
        ra, rb = find(a), find(b)
        if ra != rb:
            parent[ra] = rb
    lab = np.array([find(a) for a in edges[:, 0].tolist()])
    out = []
    for comp in np.unique(lab):
        sel = lab == comp
        if fold[sel].max() < strongDeg:
            continue
        ce, cf = edges[sel], fold[sel]
        for chain in _chains_of(V, ce, 2.5 * sp, min_len):
            for P in _split_turns(V[chain], 45.0, 3 * sp):
                L = float(np.sum(np.linalg.norm(np.diff(P, axis=0), axis=1)))
                if L < min_len:
                    continue
                near = np.isin(ce, chain).any(1)
                out.append({"points": P.copy(), "length": round(L, 2), "angle": round(float(np.median(cf[near])), 2)})
    r = merge or 5 * sp
    for i, o in enumerate(out):
        for k in (0, -1):
            for j, o2 in enumerate(out):
                if j <= i:
                    continue
                for k2 in (0, -1):
                    if np.linalg.norm(o["points"][k] - o2["points"][k2]) <= r:
                        m = (o["points"][k] + o2["points"][k2]) / 2
                        o["points"][k] = m
                        o2["points"][k2] = m
    for o in out:
        o["points"] = o["points"][_dp3(o["points"], max(0.05, 0.5 * sp))]
    out.sort(key=lambda c: -c["length"])
    return [{"curve": {"points": np.round(c["points"], 3).tolist(), "crease": True}, "length": c["length"], "angle": c["angle"]}
            for c in out[:limit]]


# =========================================================================== numbers from the scan ("fit")

def _is_fit(v):
    return isinstance(v, str) and v.strip().lower() == "fit"


def fit_record(fit, step, unit):
    """A fitter's {value, sigma, points, ...} with the nominal (the value rounded to step), how many sigmas it lies off it,
    and the number the feature uses: the nominal when the fit is within 2 sigma of it, else the value."""
    rec = {k: (v.tolist() if isinstance(v, np.ndarray) else (v.item() if isinstance(v, np.generic) else v)) for k, v in fit.items()}
    value, sigma = float(rec["value"]), float(rec.get("sigma") or 0.0)
    nom = round(round(value / step) * step, 6)
    off = abs(value - nom)
    rec.update(value=round(value, 6), sigma=round(sigma, 6), nominal=nom, unit=unit,
               sigmas=round(off / sigma, 2) if sigma > 1e-12 else None)
    rec["used"] = nom if off <= max(2 * sigma, 0.1 * step) else round(value, 4)
    return rec


def _cross2(a, b):
    return a[..., 0] * b[..., 1] - a[..., 1] * b[..., 0]


def _round_profile_dist(X, u1, u2, th, r, kind):
    big = 1e9
    s1, s2 = X @ u1, X @ u2
    d1, d2 = np.abs(_cross2(X, u1)), np.abs(_cross2(X, u2))
    if kind == "fillet":
        L = r / math.tan(th / 2)
        bis = (u1 + u2) / np.linalg.norm(u1 + u2)
        c = bis * r / math.sin(th / 2)
        T1, T2 = L * u1, L * u2
        D = X - c
        da = np.abs(np.linalg.norm(D, axis=1) - r)
        v1, v2 = T1 - c, T2 - c
        cr = _cross2(v1, v2)
        in_arc = (_cross2(v1, D) * cr >= 0) & (_cross2(D, v2) * cr >= 0)
        cands = [np.where(s1 >= L, d1, big), np.where(s2 >= L, d2, big), np.where(in_arc, da, big)]
    else:
        L = r
        A, B = r * u1, r * u2
        AB = B - A
        t = np.clip(((X - A) @ AB) / max(AB @ AB, 1e-12), 0, 1)
        dseg = np.linalg.norm(X - (A + t[:, None] * AB), axis=1)
        cands = [np.where(s1 >= L, d1, big), np.where(s2 >= L, d2, big), dseg]
        T1, T2 = A, B
    cands += [np.linalg.norm(X - T1, axis=1), np.linalg.norm(X - T2, axis=1)]
    return np.minimum.reduce(cands)


def _huber(dd, delta):
    a = np.abs(dd)
    return np.where(a <= delta, 0.5 * a * a, delta * (a - 0.5 * delta)).sum()


def _edge_items(d, edges):
    """Edges as [(body id, edge dict from d.topology, faces dicts)]."""
    from .design import _refs
    out = []
    topo = {}
    for r in _refs(edges):
        if "topo" not in r:
            got = d.resolve(r)
            tops = got.get("topo") or []
            body = got.get("body")
        else:
            tops = [r["topo"]]
            body = r["body"]
        bid = d.body(body)["id"]
        if bid not in topo:
            topo[bid] = d.topology(bid)
        t = topo[bid]
        for k in (tops if isinstance(tops, list) else [tops]):
            e = t["edges"][int(k)]
            out.append((bid, e, [t["faces"][int(f)] for f in e.get("faces", [])]))
    return out


def fit_edge_round(d, mesh, edges, kind="fillet", reach=None):
    """A fillet's radius (kind 'fillet') or an even chamfer's distance ('chamfer') read off the scan across sharp model
    edges between flat faces: at stations along each edge the scan cut square to it is fitted with the corner rounded
    (bevelled) at one size, tangent to both faces; the median over the stations. Returns {"value", "sigma", "points",
    "stations", "reach"}."""
    mid = _mesh_id(d, mesh)
    V, Fc = _arrays(d, mid)
    items = _edge_items(d, edges)
    if not items:
        raise ValueError("no edges to read")
    size = float(np.linalg.norm(V.max(0) - V.min(0)))
    R0 = float(reach) if reach is not None else 0.05 * size
    got, npts, R = [], 0, R0
    for mult in ((1,) if reach is not None else (1, 2, 4)):
        R = R0 * mult
        got, npts = [], 0
        for _bid, e, fs in items:
            if e.get("type") != "line" or len(fs) != 2 or any(f.get("type") != "plane" for f in fs):
                continue
            a, b = (np.asarray(x, float) for x in e["ends"])
            L = float(np.linalg.norm(b - a))
            tan = _unit(b - a)
            for t in np.linspace(0.15, 0.85, 5 if L > 4 * R else 3):
                p = a + t * (b - a)
                us = []
                for f in fs:
                    n = _unit(f["dir"])
                    w = _unit(np.cross(n, tan))
                    if (np.asarray(f["c"], float) - p) @ w < 0:
                        w = -w
                    us.append(w)
                fr = Frame(p, us[0], np.cross(tan, us[0]))
                u1 = np.array([1.0, 0.0])
                u2 = fr.to_uv(p + us[1])[0]
                u2 = u2 / np.linalg.norm(u2)
                th = math.acos(float(np.clip(u1 @ u2, -1, 1)))
                if th < math.radians(5) or th > math.radians(175):
                    continue
                X = [c["uv"] for c in _cut(V, Fc, fr, max_step=max(0.05, R / 40))]
                if not X:
                    continue
                X = np.concatenate(X)
                X = X[np.linalg.norm(X, axis=1) <= R * 1.3]
                if len(X) < 8:
                    continue
                delta = 0.02 * R + 0.02
                loss = lambda r: _huber(_round_profile_dist(X, u1, u2, th, r, kind), delta)
                grid = np.linspace(0.03 * R, 0.95 * R, 40)
                Ls = [loss(r) for r in grid]
                i = int(np.argmin(Ls))
                r = F.minimize_scalar(loss, grid[max(i - 1, 0)], grid[min(i + 1, len(grid) - 1)])
                dist = _round_profile_dist(X, u1, u2, th, r, kind)
                s1, s2 = X @ u1, X @ u2
                Lr = r / math.tan(th / 2) if kind == "fillet" else r
                if ((s1 < Lr * 0.95) & (s2 < Lr * 0.95) & (dist < 3 * delta)).sum() < 3:
                    continue
                got.append(r)
                npts += len(X)
        if got and (reach is not None or np.median(got) < 0.85 * R):
            break
    if not got:
        raise ValueError("%s fit: no round read off the scan across the edges (reach %.2f mm; give reach= or a number)" % (kind, R))
    v = float(np.median(got))
    g = np.asarray(got)
    sigma = 1.4826 * float(np.median(np.abs(g - v))) if len(g) > 2 else float(g.std())
    return {"value": v, "sigma": sigma, "points": int(npts), "stations": len(got), "reach": round(R, 3)}


def _face_outline(d, bid, face_topo):
    t = d.topology(bid)
    pts = []
    for e in t["edges"]:
        if face_topo in e.get("faces", []) and e.get("ends"):
            pts += e["ends"]
    return np.asarray(pts, float)


def _vertex_normals(V, Fc):
    N = np.cross(V[Fc[:, 1]] - V[Fc[:, 0]], V[Fc[:, 2]] - V[Fc[:, 0]])
    VN = np.zeros_like(V)
    for k in range(3):
        np.add.at(VN, Fc[:, k], N)
    return VN / np.maximum(np.linalg.norm(VN, axis=1), 1e-30)[:, None]


def _samples_normals(V, Fc, spacing=None):
    """Points over a mesh's surface (its vertices, and inside triangles larger than `spacing`: a scanner's triangles are
    small, a mesh of a model's may not be), each with its surface's normal."""
    A, B, C = V[Fc[:, 0]], V[Fc[:, 1]], V[Fc[:, 2]]
    N = np.cross(B - A, C - A)
    N /= np.maximum(np.linalg.norm(N, axis=1), 1e-30)[:, None]
    if spacing is None:
        spacing = max(float(np.linalg.norm(np.ptp(V, axis=0))) / 300, 0.05)
    longest = np.maximum.reduce([np.linalg.norm(B - A, axis=1), np.linalg.norm(C - B, axis=1), np.linalg.norm(A - C, axis=1)])
    k = np.clip(np.ceil(longest / spacing).astype(int), 1, 40)
    pts, nrm = [V], [_vertex_normals(V, Fc)]
    for kk in np.unique(k):
        sel = np.flatnonzero(k == kk)
        if kk <= 1:
            continue
        for i in range(1, kk):
            for j in range(1, kk - i):
                a, b = i / kk, j / kk
                pts.append(A[sel] * (1 - a - b) + B[sel] * a + C[sel] * b)
                nrm.append(N[sel])
    return np.vstack(pts), np.vstack(nrm)


def fit_draft_angle(d, mesh, faces, pull, reach=None):
    """A draft angle read off the scan: on each flat face the scan inside its outline fitted with a plane (twice, dropping
    points past 3 robust sigmas), its lean along the pull (degrees, positive leaning in). The median over the faces.
    Returns {"value", "sigma", "points", "faces", "coverage"}."""
    from .design import _refs
    mid = _mesh_id(d, mesh)
    V, Fc = _arrays(d, mid)
    V, VN = _samples_normals(V, Fc)
    pull = _unit(pull)
    angles, sigmas, npts, cover = [], [], 0, []
    for r in _refs(faces):
        if "topo" not in r:
            got = d.resolve(r)
            body, tops = got["body"], got["topo"]
        else:
            body, tops = r["body"], [r["topo"]]
        bid = d.body(body)["id"]
        top = d.topology(bid)
        for k in (tops if isinstance(tops, list) else [tops]):
            f = top["faces"][int(k)]
            if f.get("type") != "plane":
                raise ValueError("draft fit: faces must be planar")
            c = np.asarray(f["c"], float)
            n0 = _unit(f["dir"])
            e1 = np.cross(n0, pull)
            if np.linalg.norm(e1) < 1e-6:
                raise ValueError("draft fit: a face is square to the pull")
            e1 = _unit(e1)
            e2 = np.cross(n0, e1)
            pts = _face_outline(d, bid, int(k))
            if len(pts) < 3:
                continue
            poly2 = np.c_[(pts - c) @ e1, (pts - c) @ e2]
            ang_ = np.arctan2(poly2[:, 1] - poly2[:, 1].mean(), poly2[:, 0] - poly2[:, 0].mean())
            poly = poly2[np.argsort(ang_)]
            ext = poly.max(0) - poly.min(0)
            R = float(reach) if reach is not None else max(0.5, 0.05 * float(ext.max()))
            sel = (np.abs((V - c) @ n0) < R) & (VN @ n0 > math.cos(math.radians(30)))
            Q = V[sel]
            UV = np.c_[(Q - c) @ e1, (Q - c) @ e2]
            inside = _pip_many(UV, poly) & (F.polyline_distance(UV, poly, True) > 0.08 * float(ext.min()))
            Q = Q[inside]
            if len(Q) < 12:
                continue
            cc_ = Q.mean(0)
            nf = np.linalg.svd(Q - cc_, full_matrices=False)[2][2]
            res = (Q - cc_) @ nf
            sg = 1.4826 * float(np.median(np.abs(res - np.median(res)))) + 1e-9
            Q = Q[np.abs(res) < 3 * sg]
            cc_ = Q.mean(0)
            nf = np.linalg.svd(Q - cc_, full_matrices=False)[2][2]
            if nf @ n0 < 0:
                nf = -nf
            res = (Q - cc_) @ nf
            a = math.degrees(math.asin(float(np.clip(nf @ pull, -1, 1))))
            hq = (Q - cc_) @ e2
            sa = math.degrees(float(res.std()) / max(float(hq.std()) * math.sqrt(len(Q)), 1e-9))
            cover.append(float(hq.max() - hq.min()) / max(float(ext[1]), 1e-9))
            angles.append(a)
            sigmas.append(sa)
            npts += len(Q)
    if not angles:
        raise ValueError("draft fit: no scan points inside the faces' outlines")
    v = float(np.median(angles))
    spread = float(np.std(angles)) if len(angles) > 1 else 0.0
    return {"value": v, "sigma": max(spread, float(np.median(sigmas))), "points": int(npts), "faces": len(angles),
            "coverage": [round(x, 3) for x in cover]}


def fit_cap_distance(d, mesh, sketch, start=0.0, near=None, nearest=False, flip=False):
    """Where the scan caps a sketch's profile along its normal (an extrude to the scan): scan points over the profile (away
    from its outline) whose surface faces along the normal, grouped by height; the farthest group ahead of the start
    (nearest=True: the nearest; near=h: the one nearest h); its mean height. Returns {"value", "sigma", "points", "caps"}."""
    mid = _mesh_id(d, mesh)
    V, Fc = _arrays(d, mid)
    V, VN = _samples_normals(V, Fc)
    s = _sk(d, sketch)
    fr = sketch_frame(d, s)
    n = -fr.n if flip else fr.n
    UV = fr.to_uv(V)
    H = (V - fr.o) @ n
    cap = np.abs(VN @ n) > math.cos(math.radians(25))
    loops, by = _loops_of(s)
    polys = [_loop_polygon(o, by, s.points) for o, c in loops if c]
    if not polys:
        raise ValueError("the sketch has no closed profile")
    outer = polys[0]
    mask = cap & _pip_many(UV, outer)
    for hp in polys[1:]:
        mask &= ~_pip_many(UV, hp)
    margin = max(0.3, 0.03 * math.sqrt(abs(F._area(outer))))
    idx = np.flatnonzero(mask)
    if len(idx):
        dd = np.min([F.polyline_distance(UV[idx], p, True) for p in polys], axis=0)
        mask[idx[dd <= margin]] = False
    mask &= H > start + 1e-3
    h = np.sort(H[mask])
    if len(h) < 10:
        raise ValueError("to the scan: no scan face caps the profile ahead of the sketch (%d points; flip=True?)" % len(h))
    cuts = np.nonzero(np.diff(h) > 0.5)[0]
    groups = [g for g in np.split(h, cuts + 1) if len(g) >= max(10, 0.02 * len(h))]
    meds = [float(np.median(g)) for g in groups]
    k = int(np.argmin([abs(v - float(near)) for v in meds])) if near is not None else (0 if nearest else len(groups) - 1)
    g = groups[k]
    med = float(np.median(g))
    sg = 1.4826 * float(np.median(np.abs(g - med))) + 1e-9
    g = g[np.abs(g - med) < 3 * sg + 0.05]
    return {"value": float(g.mean()), "sigma": float(g.std()), "points": int(len(g)), "caps": [round(v, 3) for v in meds]}


_FIT_FIELDS = {"fillet": ("radius", 0.1, "mm"), "chamfer": ("distance", 0.1, "mm"), "draft": ("angle", 0.1, "deg"),
               "extrude": ("distance", 0.1, "mm")}


def fit_value(d, kind, mesh=None, **how):
    'CleanCAD fit value.'
    field, step, unit = _FIT_FIELDS[kind]
    mid = _mesh_id(d, mesh)
    if kind in ("fillet", "chamfer"):
        got = fit_edge_round(d, mid, how["edges"], kind, how.get("reach"))
    elif kind == "draft":
        got = fit_draft_angle(d, mid, how["faces"], how["pull"], how.get("reach"))
    else:
        got = fit_cap_distance(d, mid, how["sketch"], how.get("start", 0.0), how.get("near"), how.get("nearest", False),
                               how.get("flip", False))
    rec = fit_record(got, step, unit)
    rec["how"] = {"kind": kind, "field": field, "mesh": mid,
                  **{k: v for k, v in how.items() if k in ("reach", "start", "near", "nearest", "flip")}}
    return rec


def _keep_fit(d, name, field, rec):
    f = _feature(d, name)
    fits = dict(f["data"].get("fit") or {})
    fits[field] = rec
    d._op("feature.edit", feature=f["id"], data={"fit": fits})


def _pull_of(d, plane, flip):
    fr = frame_of(d, plane)
    return -fr.n if flip else fr.n


def fitted_feature(d, kind, name, args, mesh=None, reach=None):
    """Design.fillet / chamfer / draft / extrude with their number "fit": measured first, then the feature built with the
    number to use, its record kept in the feature's data ("fit": {field: record}). Returns what the method returns."""
    field = _FIT_FIELDS[kind][0]
    if kind in ("fillet", "chamfer"):
        how = {"edges": args["edges"], "reach": reach}
    elif kind == "draft":
        how = {"faces": args["faces"], "pull": _pull_of(d, args["plane"], args.get("flip")), "reach": reach}
    else:
        how = {"sketch": args["sketch"], "nearest": args.get("op") == "cut", "flip": bool(args.get("flip"))}
    rec = fit_value(d, kind, mesh, **how)
    args = dict(args)
    args[field] = "%.6g %s" % (rec["used"], rec["unit"])
    method = getattr(type(d), kind)
    with d.transaction("%s fitted to the scan" % kind.capitalize()):
        out = method(d, **args)
        if not args.get("preview"):
            _keep_fit(d, out if isinstance(out, str) else name, field, rec)
    return out


def refit(d, name, fields=None):
    """A feature's "fit" numbers read off the scan again (after the scan was aligned again, or what it's built on moved):
    all of them, or `fields`. The edges / faces it was given are found again on the model just before it. Returns
    {"fitted": {field: record}, "was": {field: record}}."""
    f = _feature(d, name)
    fits = dict(f["data"].get("fit") or {})
    if not fits:
        raise ValueError("%s has no numbers fitted to the scan" % f["name"])
    keys = list(fits) if fields is None else ([fields] if isinstance(fields, str) else list(fields))
    was = {k: dict(fits[k]) for k in keys if k in fits}
    from .variants import fork
    ff = fork(d)
    names = [x["name"] for x in d._definition()["features"]]
    i = names.index(f["name"])
    for later in names[i:]:
        ff.suppress(later)
    new = {}
    for k in keys:
        rec = fits.get(k)
        if not rec or not isinstance(rec, dict) or "how" not in rec:
            continue
        how = dict(rec["how"])
        kind = how.pop("kind")
        how.pop("field", None)
        mesh = how.pop("mesh", None)
        data = f["data"]
        if kind in ("fillet", "chamfer"):
            how["edges"] = data.get("edges") or []
        elif kind == "draft":
            how["faces"] = data.get("faces") or []
            how["pull"] = _pull_of(ff, data["plane"], data.get("flip"))
        else:
            how["sketch"] = data["profiles"]["sketch"]
        got = fit_value(ff, kind, mesh, **how)
        new[k] = got
    with d.transaction("Refit %s" % f["name"]):
        fits.update(new)
        patch = {"fit": fits}
        for k, rec in new.items():
            patch[k] = "%.6g %s" % (rec["used"], rec["unit"])
        d._op("feature.edit", feature=f["id"], data=patch)
    return {"fitted": new, "was": was}

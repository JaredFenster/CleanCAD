"""Clearance and length studies. Sweeps run on private copies, with job progress."""
import builtins
import csv
import json
import math
from pathlib import Path

import numpy as np

from .geometry import positive
from .model import all_tendons, get, transforms, _features, _state


class Table(list):
    def __init__(self, rows=(), **metadata):
        super().__init__(rows)
        self.metadata = metadata

    def to_csv(self, path):
        keys = list(dict.fromkeys(key for row in self for key in row))
        with open(path, "w", encoding="utf-8", newline="") as stream:
            writer = csv.DictWriter(stream, fieldnames=keys)
            writer.writeheader()
            writer.writerows({k: json.dumps(v) if isinstance(v, (list, dict)) else v for k, v in r.items()} for r in self)
        return str(path)

    def __str__(self):
        if not self:
            return "No results"
        keys = list(dict.fromkeys(key for row in self for key in row))
        values = [[str(r.get(k, "")) for k in keys] for r in self]
        widths = [max(len(k), *(len(r[i]) for r in values)) for i, k in enumerate(keys)]
        return "\n".join(" | ".join(s.ljust(w) for s, w in zip(r, widths)) for r in [keys] + values)


def selected(design, tendons="all"):
    if tendons == "all":
        return all_tendons(design)
    if isinstance(tendons, str):
        tendons = [tendons]
    return [get(design, getattr(t, "id", t)) for t in tendons]


def private_copy(design):
    """Copy the current live pose too; the caller's pending moves stay pending."""
    import cleancad as cc
    pending = json.loads(design._doc.assembly_pending()) if design.occurrences else {}
    out = cc.fork(design)
    if pending:
        out._op("assembly.pose", **pending)
    return out


def _solid_ids(design, bodies):
    # Tendon bodies are represented by their current centreline tubes below.
    tendon_ids = {f["id"] + ".b0" for f in _features(design)}
    tendon_ids.update(_state(design).get("reference_bodies", []))
    return [b["id"] for b in json.loads(design._doc.body_index_json()) if b["id"] not in tendon_ids] if bodies is None else list(bodies)


def _named_guide_contacts(design, body, label, tendon, solution, hit, poses, cache, tolerance):
    """Recognise an imported named guide at a solved wrap, without guessing by name alone."""
    leaf = " > ".join(label.split(" > ")[-2:]).lower()
    if not any(word in leaf for word in ("roller", "pulley", "bearing", "capstan", "post")) or hit is None:
        return []
    if any(word in leaf for word in ("spacer", "washer", "screw", "shaft")):
        return []
    body_id, _, occurrence = body.partition("@")
    frame = np.asarray(poses.get(occurrence, np.eye(4)[:3].reshape(-1)), float).reshape(3, 4)
    if body_id not in cache:
        cache[body_id] = json.loads(design._doc.topology_json(body_id))["edges"]
    circles = [e for e in cache[body_id] if e["type"] == "circle"]
    names = []
    for contact in solution.contacts:
        element = solution.elements[contact["element"]]
        if element.get("contact_body") or element.get("occurrence", "") != occurrence:
            continue
        segment = contact["segment"]
        # Clearance's point is on the tube surface. It must be at this wrap,
        # not at a different span crossing the same guide body.
        points = np.asarray(segment.sample(tolerance))
        vectors = np.diff(points, axis=0)
        factors = np.clip(np.sum((np.asarray(hit) - points[:-1]) * vectors, axis=1) / np.sum(vectors * vectors, axis=1), 0, 1)
        distance = np.linalg.norm(np.asarray(hit) - points[:-1] - factors[:, None] * vectors, axis=1).min()
        if distance > tendon.material.diameter / 2 + 2 * tolerance:
            continue
        for edge in circles:
            center = frame[:, :3] @ np.asarray(edge["c"]) + frame[:, 3]
            axis = frame[:, :3] @ np.asarray(edge["dir"])
            offset = center - segment.center
            if abs(np.dot(axis, segment.axis)) < 1 - 1e-8 or np.linalg.norm(np.cross(offset, segment.axis)) > 1e-5:
                continue
            if abs(edge["r"] - segment.radius) <= tendon.material.diameter + 2 * tolerance:
                names.append(element.get("name", element["kind"]))
                break
    return names


def clearance(design, tendons="all", margin=1.5, *, bodies=None, tolerance=.01, closest=None, color=False, penetration_step=.1, report_progress=True,
              include_designed_contacts=True):
    """All pairs under margin (mm), or closest N per selected tendon.

    Circular contacts are sampled with a chord-error bound, reported in metadata.
    Designed contact surfaces remain visible in the report; none are silently
    excluded. Stored allowed-overlap rules are handled by CleanCAD itself.
    """
    import cleancad as cc
    margin = positive(margin, "clearance margin (mm)", zero=True)
    tolerance = positive(tolerance, "chord tolerance (mm)")
    ts = selected(design, tendons)
    all_ts = all_tendons(design)
    poses = transforms(design)
    names = {t.id: "tendon:" + t.id for t in all_ts}
    labels = {names[t.id]: t.name for t in all_ts}
    labels.update(json.loads(design._doc.body_labels_json()))
    contacts = {}
    for t in all_ts:
        for e in t.data["path"]:
            if e.get("contact_body"):
                body = e["contact_body"]
                if "@" not in body and e.get("occurrence"):
                    body += "@" + e["occurrence"]
                contacts.setdefault((names[t.id], body), []).append(e.get("name", e["kind"]))
    solutions = {names[t.id]: t.solve(poses) for t in all_ts}
    handles = {names[t.id]: t for t in all_ts}
    topology = {}
    tubes = {names[t.id]: {"points": solutions[names[t.id]].polyline(tolerance), "radius": t.material.diameter / 2} for t in all_ts}
    solids = _solid_ids(design, bodies)
    # The native API treats an empty body list as all bodies. Use an empty
    # private design for a tendon-only check, avoiding self-tests of their solids.
    checker = design if solids else cc.Design("Tendon-only clearance", show=False)
    rows, seen = [], set()
    queries = [[names[t.id] for t in ts]] if closest is None else [[names[t.id]] for t in ts]
    for i, query in enumerate(queries):
        if report_progress:
            cc.report("Tendon clearance", done=i, total=len(queries))
        hits = checker.clearance(bodies=solids, polylines=tubes, of=query,
                                min_gap=margin if closest is None else None, closest=closest or 10,
                                penetration_step=penetration_step)
        if hits.cancelled:
            raise cc.JobCancelled("clearance cancelled")
        if hits.failed:
            raise RuntimeError("clearance has unresolved pairs: " + repr(hits.failed))
        for h in hits:
            key = tuple(sorted((h["a"], h["b"])))
            if key in seen:
                continue
            seen.add(key)
            gap = h["distance"]
            guides = contacts.get((h["a"], h["b"]), contacts.get((h["b"], h["a"]), []))
            basis = "explicit route body" if guides else ""
            for tube, body, point in ((h["a"], h["b"], h.get("a_point")), (h["b"], h["a"], h.get("b_point"))):
                if not guides and tube in solutions and body not in solutions:
                    guides = _named_guide_contacts(design, body, labels.get(body, body), handles[tube], solutions[tube], point, poses, topology, tolerance)
                    if guides:
                        basis = "named coaxial guide at solved wrap"
            if guides and not include_designed_contacts:
                continue
            rows.append(dict(a=labels.get(h["a"], h["a"]), b=labels.get(h["b"], h["b"]),
                             a_id=h["a"], b_id=h["b"], designed_contact=bool(guides), contact_elements=guides, contact_basis=basis,
                             gap_mm=gap, a_point_mm=h.get("a_point"), b_point_mm=h.get("b_point"),
                             margin_mm=margin, under_margin=gap < margin, method=h.get("method")))
    if color:
        bad = {r[k] for r in rows if r["under_margin"] for k in ("a", "b")}
        with design.transaction("Colour tendons by clearance"):
            for t in ts:
                t.edit(color="#db4a45" if t.name in bad else "#309d65")
    return Table(sorted(rows, key=lambda r: r["gap_mm"]), chord_tolerance_mm=tolerance,
                 curve_chord_gap_error_mm=2 * tolerance, margin_mm=margin, penetration_step_mm=penetration_step,
                 depth_method="sampled centreline; surface tessellation locates deepest candidate, exact B-rep refines it")


def _drive(d, joint, value):
    result = d.drive(joint, float(value), commit=False)
    if not result["ok"] or result.get("limited") or abs(d.joint_value(joint) - value) > 1e-5:
        raise ValueError("joint %s could not reach %g deg: %s" % (joint, value, result.get("message", "limit or constraint")))


def _rotation(d, joint):
    rows = [j for j in d.joints if joint in (j.get("name"), j.get("key"), j.get("feature"))]
    if len(rows) != 1 or rows[0].get("type") not in ("revolute", "cylindrical"):
        raise ValueError("choose one unambiguous rotational joint: %s" % joint)


def _joint_values(d):
    return {j["key"]: (j["name"], {k + ("_deg" if k in ("rotation", "rotation2", "yaw", "pitch", "roll") else "_mm"): v
                                  for k, v in j.get("values", {}).items()}) for j in d.joints}


def _sweep(d, joint, range, tendons, samples, report, margin, limits):
    import cleancad as cc
    _rotation(d, joint)
    ts = selected(d, tendons)
    rows = []
    baseline = _joint_values(d)
    target = next(j["key"] for j in d.joints if joint in (j["name"], j["key"], j.get("feature", j.get("id"))))
    warnings = []
    for i, angle in enumerate(np.linspace(*range, samples)):
        cc.report("Sweep %s: %.3f deg" % (joint, angle), done=i, total=samples)
        result = d.drive(joint, float(angle), commit=False)
        actual = d.joint_value(joint)
        limited = not result["ok"] or result.get("limited", False) or abs(actual - angle) > 1e-5
        message = result.get("message") or "limit or constraint"
        if limited:
            if limits == "raise":
                raise ValueError("joint %s could not reach %g deg: %s" % (joint, angle, message))
            if message not in warnings:
                warnings.append(message)
        moved = {}
        for key, (name, values) in _joint_values(d).items():
            if key == target:
                continue
            changes = {k: v - baseline[key][1][k] for k, v in values.items() if abs(v - baseline[key][1][k]) > 1e-6}
            if changes:
                moved[name + " [" + key + "]"] = changes
        poses = transforms(d)
        gaps = clearance(d, [t.id for t in ts], margin, report_progress=False) if "min_gap" in report else []
        for t in ts:
            name = t.name
            row = dict(joint=joint, angle_deg=actual, requested_deg=float(angle), limited=limited,
                       warning=message if limited else "", other_joint_changes=moved,
                       tendon=name, length_mm=t.solve(poses).length)
            if "min_gap" in report:
                own = [r for r in gaps if name in (r["a"], r["b"])]
                if not own:
                    own = clearance(d, [t.id], margin, closest=1, report_progress=False)
                row.update(min_gap_mm=own[0]["gap_mm"] if own else None,
                           other=(own[0]["b"] if own[0]["a"] == name else own[0]["a"]) if own else None)
            rows.append(row)
    cc.report("Sweep complete", done=samples, total=samples)
    angles = [r["angle_deg"] for r in rows]
    return Table(rows, sampled=True, samples=samples, requested_interval_deg=list(range),
                 interval_deg=[min(angles), max(angles)] if angles else None, warnings=warnings, margin_mm=margin)


def sweep(design, *, joint, range=(-45, 45), tendons="all", samples=19, report=("length", "min_gap"), margin=1.5, background=True, limits="clamp"):
    """A cancellable sampled study on a private design; no source undo steps.

    Sampling is not a continuous collision guarantee. Increase samples around
    narrow events. Angles in degrees; reported centreline lengths/gaps in mm.
    Unreachable requests record the reached angle and warning; limits="raise"
    requires the whole requested range. Other joint changes are from the start.
    """
    import cleancad as cc
    if limits not in ("clamp", "raise"):
        raise ValueError("limits must be clamp or raise")
    if int(samples) != samples or samples < 2:
        raise ValueError("a sweep needs at least two samples")
    if len(range) != 2 or not np.isfinite(range).all() or range[0] >= range[1]:
        raise ValueError("joint range must be two increasing finite angles (deg)")
    d = private_copy(design)
    args = (d, joint, range, tendons, int(samples), report, margin, limits)
    return cc.job(_sweep, *args, name="Tendon sweep " + joint) if background else _sweep(*args)


def jacobian(design, tendons="all", joints=(), step_deg=.05):
    """Central finite differences: moment arm dl/dq in mm/rad (q is rotational)."""
    step = positive(step_deg, "difference step (deg)")
    rows = []
    for joint in joints:
        d = private_copy(design)
        _rotation(d, joint)
        ts = selected(d, tendons)
        q = d.joint_value(joint)
        _drive(d, joint, q - step)
        lower = {t.id: t.length() for t in ts}
        _drive(d, joint, q + step)
        for t in ts:
            derivative = (t.length() - lower[t.id]) / (2 * math.radians(step))
            rows.append(dict(tendon=t.name, joint=joint, angle_deg=q, moment_arm_mm_per_rad=derivative))
    return Table(rows, difference_step_deg=step)


def joint_excursion(design, *, ranges, threshold=1, samples=19, background=True):
    """Measure cable length excursion over explicit joint angle ranges, in degrees."""
    import cleancad as cc
    if not ranges:
        raise ValueError("Supply joint names and angular ranges")
    threshold = positive(threshold, "length excursion threshold (mm)", zero=True)
    d = private_copy(design)

    def run():
        rows = []
        for joint, interval in ranges.items():
            study = sweep(d, joint=joint, range=interval, samples=samples, report=("length",), background=False)
            other = {}
            for sample in study:
                for name, changes in sample["other_joint_changes"].items():
                    for key, value in changes.items():
                        extent = other.setdefault(name, {}).setdefault(key, [0, 0])
                        extent[0], extent[1] = min(extent[0], value), max(extent[1], value)
            for tendon in selected(d):
                name = tendon.name
                lengths = [r["length_mm"] for r in study if r["tendon"] == name]
                excursion = max(lengths) - min(lengths)
                rows.append(dict(tendon=name, joint=joint, from_deg=study.metadata["interval_deg"][0], to_deg=study.metadata["interval_deg"][1],
                                 requested_from_deg=interval[0], requested_to_deg=interval[1],
                                 limited=any(r["limited"] for r in study), warnings=study.metadata["warnings"],
                                 other_joint_change_ranges=other,
                                 min_length_mm=min(lengths), max_length_mm=max(lengths), change_mm=excursion,
                                 threshold_mm=threshold, flagged=excursion > threshold))
        return Table(rows, sampled=True, samples=samples)
    return cc.job(run, name="Joint excursion") if background else run()

"""Tangent spans, circular contact arcs and prescribed capstan helices, in mm.

Circular guides use the tendon centreline radius. Adjacent circular guides must
have parallel axes and coplanar grooves. An axial approach to a groove is kept
as a straight span and its fleet angle reported; it is not a contact helix.
"""
from dataclasses import dataclass
import math

import numpy as np


def vector(value, name="point"):
    out = np.asarray(value, dtype=float)
    if out.shape != (3,) or not np.isfinite(out).all():
        raise ValueError("%s must be three finite numbers" % name)
    return out


def unit(value):
    out = vector(value, "direction")
    size = float(np.linalg.norm(out))
    if size < 1e-12:
        raise ValueError("a direction must be nonzero")
    return out / size


def positive(value, name, zero=False):
    value = float(value)
    if not math.isfinite(value) or (value < 0 if zero else value <= 0):
        raise ValueError("%s must be finite and %s" % (name, "nonnegative" if zero else "positive"))
    return value


def basis(axis, x=None):
    n = unit(axis)
    x = vector(x) if x is not None else np.eye(3)[int(np.argmin(np.abs(n)))]
    x = unit(x - n * np.dot(n, x))
    return x, np.cross(n, x), n


@dataclass
class Segment:
    kind: str
    start: np.ndarray
    end: np.ndarray
    length: float
    element: int
    center: object = None
    axis: object = None
    angle: float = 0.0
    rise: float = 0.0

    @property
    def radius(self):
        return float(np.linalg.norm(self.start - self.center)) if self.center is not None else math.inf

    def tangent(self, end=False):
        if self.kind == "line":
            return unit(self.end - self.start)
        radial = (self.end - self.center - self.axis * self.rise) if end else self.start - self.center
        return unit(np.cross(self.axis, radial) * self.angle + self.axis * self.rise)

    def sample(self, tolerance=0.01):
        if self.kind == "line":
            return [self.start.tolist(), self.end.tolist()]
        # A chord is never further than tolerance from the circular projection.
        step = 2 * math.acos(max(-1.0, 1 - min(tolerance, self.radius) / self.radius))
        count = max(1, int(math.ceil(abs(self.angle) / min(step, math.pi / 12))))
        u = self.start - self.center
        v = np.cross(self.axis, u)
        return [(self.center + u * math.cos(self.angle * t) + v * math.sin(self.angle * t)
                 + self.axis * self.rise * t).tolist() for t in np.linspace(0, 1, count + 1)]


@dataclass
class Solution:
    segments: list
    contacts: list
    elements: list
    closed: bool = False

    @property
    def length(self):
        return sum(s.length for s in self.segments)

    def polyline(self, tolerance=0.01):
        tolerance = positive(tolerance, "chord tolerance (mm)")
        out = []
        for segment in self.segments:
            points = segment.sample(tolerance)
            out.extend(points[1:] if out and np.linalg.norm(np.asarray(out[-1]) - points[0]) < 1e-8 else points)
        return out


def _sign(element):
    side = element.get("side", "ccw").lower()
    # Directions are viewed from the positive axis towards the groove centre.
    if side not in ("cw", "ccw"):
        raise ValueError("side must be 'cw' or 'ccw' viewed from the positive axis; choose it explicitly")
    return 1 if side == "ccw" else -1


def _circle(element):
    return element["kind"] in ("pulley", "roller", "post", "bearing") and "turns" not in element


def _helix(element, index):
    x, y, n = basis(element.get("axis", (0, 0, 1)), element.get("x"))
    c = vector(element["center"])
    r = positive(element["radius"], "capstan centreline radius (mm)")
    turns = positive(element["turns"], "capstan turns")
    pitch = float(element.get("pitch", 0))
    if not math.isfinite(pitch):
        raise ValueError("capstan pitch must be finite (mm/turn)")
    a = math.radians(float(element.get("start_angle", 0)))
    if not math.isfinite(a):
        raise ValueError("capstan start angle must be finite (deg)")
    angle = _sign(element) * 2 * math.pi * turns
    rise = pitch * turns
    start = c + r * (x * math.cos(a) + y * math.sin(a))
    end = c + r * (x * math.cos(a + angle) + y * math.sin(a + angle)) + n * rise
    return Segment("helix", start, end, math.hypot(r * angle, rise), index, c, n, angle, rise)


def world_elements(path, transforms=None):
    """Resolve local attachment frames without changing the saved route."""
    result = []
    for raw in path:
        e = dict(raw)
        occurrence = e.get("occurrence")
        if occurrence:
            if transforms is None or occurrence not in transforms:
                raise ValueError("missing tendon attachment occurrence: %s" % occurrence)
            m = np.asarray(transforms[occurrence], float).reshape(3, 4)
            for key in ("point", "center"):
                if key in e:
                    e[key] = (m[:, :3] @ vector(e[key]) + m[:, 3]).tolist()
            for key in ("axis", "x"):
                if key in e:
                    e[key] = (m[:, :3] @ vector(e[key])).tolist()
        result.append(e)
    return result


def solve(path, transforms=None, closed=False):
    """Solve an ordered route. Lengths and arcs are analytic, not chord sums.

    A capstan prescribes its helix phase, turns and pitch. Its approach/departure
    tangency error is reported as a fleet angle. Unsupported skew pulley pairs
    raise rather than silently inventing a spatial contact solution.
    """
    es = world_elements(path, transforms)
    if len(es) < 2:
        raise ValueError("a tendon needs at least two path elements")
    allowed = {"anchor", "free", "eyelet", "bowden", "pulley", "roller", "post", "bearing", "capstan"}
    helices = {}
    for i, e in enumerate(es):
        if e.get("kind") not in allowed:
            raise ValueError("unknown tendon element: %r" % e.get("kind"))
        if _circle(e):
            vector(e["center"])
            positive(e["radius"], "guide centreline radius (mm)")
            unit(e["axis"])
            _sign(e)
        elif e["kind"] == "capstan" or "turns" in e:
            helices[i] = _helix(e, i)
        else:
            vector(e["point"])
    if not closed and (_circle(es[0]) or _circle(es[-1])):
        raise ValueError("an open route must end at points or capstan zones, not a circular guide")
    incoming, outgoing, spans = {}, {}, {}
    for i in range(len(es) if closed else len(es) - 1):
        j = (i + 1) % len(es)
        a, b = es[i], es[j]
        ca, cb = _circle(a), _circle(b)
        p = vector(a["center"] if ca else helices[i].end if i in helices else a["point"])
        q = vector(b["center"] if cb else helices[j].start if j in helices else b["point"])
        if ca or cb:
            n = unit((a if ca else b)["axis"])
            sa, sb = _sign(a) if ca else 1, _sign(b) if cb else 1
            ra, rb = float(a["radius"]) if ca else 0, float(b["radius"]) if cb else 0
            if ca and cb:
                alignment = float(np.dot(n, unit(b["axis"])))
                if abs(abs(alignment) - 1) > 1e-8 or abs(np.dot(q - p, n)) > 1e-7:
                    raise ValueError("adjacent pulley grooves must be coplanar with parallel axes")
                sb *= 1 if alignment > 0 else -1
            delta = q - p
            delta -= n * np.dot(delta, n)
            distance = float(np.linalg.norm(delta))
            k = (sa * ra - sb * rb) / distance if distance > 1e-12 else math.inf
            if abs(k) >= 1 - 1e-12:
                raise ValueError("no tangent span between elements %d and %d" % (i + 1, j + 1))
            along = delta / distance
            normal = k * along - math.sqrt(1 - k * k) * np.cross(n, along)
            p += sa * ra * normal
            q += sb * rb * normal
        outgoing[i], incoming[j] = p, q
        length = float(np.linalg.norm(q - p))
        if length > 1e-9:
            spans[i] = Segment("line", p, q, length, i)
    segments, contacts = [], []
    for i, e in enumerate(es):
        contact = None
        if _circle(e):
            c, n = vector(e["center"]), unit(e["axis"])
            u, v = incoming[i] - c, outgoing[i] - c
            angle = _sign(e) * (math.atan2(_sign(e) * np.dot(n, np.cross(u, v)), np.dot(u, v)) % (2 * math.pi))
            if abs(angle) > 1e-10:
                contact = Segment("arc", incoming[i], outgoing[i], abs(angle) * float(e["radius"]), i, c, n, angle)
        elif i in helices:
            contact = helices[i]
        if contact:
            segments.append(contact)
            fleet = []
            for span, at_end in ((spans.get((i - 1) % len(es)), False), (spans.get(i), True)):
                if span:
                    fleet.append(math.degrees(math.acos(float(np.clip(np.dot(span.tangent(), contact.tangent(at_end)), -1, 1)))))
            contacts.append({"element": i, "name": e.get("name", str(i + 1)), "kind": e["kind"],
                             "angle_deg": abs(math.degrees(contact.angle)), "direction": e["side"],
                             "radius_mm": contact.radius, "length_mm": contact.length,
                             "entry_mm": contact.start.tolist(), "exit_mm": contact.end.tolist(),
                             "fleet_deg": max(fleet, default=0), "segment": contact})
        if i in spans:
            segments.append(spans[i])
    return Solution(segments, contacts, es, bool(closed))

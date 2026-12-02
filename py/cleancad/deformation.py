"""Native, joint-driven spring and cable envelopes. All distances are mm, angles degrees.

These are kinematic mesh bodies, not an elastic/material simulation. Recipes are saved,
journaled and undoable; live sampling does not rebuild a feature or execute Python.
"""
import copy
import json
import math


def _number(value):
    value = float(value)
    if not math.isfinite(value):
        raise ValueError("deformation values must be finite")
    return value


def _vector(value):
    value = [_number(x) for x in value]
    if len(value) != 3:
        raise ValueError("deformation vectors need three numbers")
    return value


def driver(joint, *, value=None, scale=1, offset=0, min=None, max=None):
    """Map a solved joint value: output = offset + scale * value, optionally clamped.

    Input is degrees for angular DOFs, mm for slides. Use the joint's instance key
    when it occurs more than once. Names are resolved to stable keys on creation/edit.
    """
    out = dict(joint=str(joint), scale=_number(scale), offset=_number(offset))
    if value is not None:
        out["value"] = str(value)
    if min is not None:
        out["min"] = _number(min)
    if max is not None:
        out["max"] = _number(max)
    if min is not None and max is not None and float(min) > float(max):
        raise ValueError("driver min exceeds max")
    return out


def anchor(point, *, occurrence=None, tangent=None, up=None, direction=None, drive=None):
    """An attachment in world coordinates, or the named occurrence's local frame.

    tangent: cubic Bezier handle vector (outgoing; incoming is its negative).
    up: the spring's radial reference direction, rotated with this attachment.
    direction + drive: offset this point by direction * mapped joint value, locally.
    """
    out = dict(point=_vector(point))
    if occurrence is not None:
        out["occurrence"] = str(occurrence)
    for key, field in (("tangent", tangent), ("up", up), ("direction", direction)):
        if field is not None:
            out[key] = _vector(field)
            if sum(x*x for x in out[key]) < 1e-18:
                raise ValueError(key + " cannot be zero")
    if (direction is None) != (drive is None):
        raise ValueError("direction and drive must be supplied together")
    if drive is not None:
        out["drive"] = copy.deepcopy(drive)
    return out


def _prepare(design, recipe):
    recipe = copy.deepcopy(recipe)
    recipe["anchors"] = [copy.deepcopy(a) if isinstance(a, dict) else anchor(a) for a in recipe["anchors"]]
    json.dumps(recipe, allow_nan=False)
    color = recipe.get("color", "#8393a2")
    if not isinstance(color, str) or len(color) != 7 or not color.startswith("#"):
        raise ValueError("deformation color must be #rrggbb")
    int(color[1:], 16)
    drivers = list(recipe.get("drivers", {}).values()) + [a["drive"] for a in recipe["anchors"] if "drive" in a]
    joints = design.joints if drivers else []
    for spec in drivers:
        if isinstance(spec, (int, float)):
            _number(spec)
            continue
        matches = [j for j in joints if spec["joint"] in (j["id"], j["key"], j["name"])]
        if len(matches) != 1:
            raise ValueError("deformation joint must identify one instance: " + spec["joint"])
        j = matches[0]
        if not j["values"]:
            raise ValueError("deformation driver needs a movable joint")
        value = spec.get("value", next(iter(j["values"])))
        if value not in j["values"]:
            raise ValueError("joint has no value: " + value)
        spec.update(joint=j["key"], value=value, initial=j["values"][value])
    return recipe


def create(design, name, *, kind, anchors, diameter, radius=None, turns=None,
           samples=None, sides=12, drivers=None, phase=0, clockwise=False, color="#8393a2",
           rest_length=None, segment_lengths=None, gravity=None, stiffness=None, preload=None, force_curve=None):
    """Create a saved root-level deformation feature; prefer spring() or cable().

    samples: intervals per whole spring, or per cable span. Fixed topology during
    motion; defaults to 32 intervals per turn for springs and 24 per cable span.
    """
    if design.active_component:
        raise ValueError("activate the assembly/root before creating a deformation")
    if kind not in ("spring", "cable"):
        raise ValueError("deformation kind: spring or cable")
    recipe = dict(version=1, kind=kind, anchors=list(anchors), diameter=_number(diameter),
                  sides=sides, color=color)
    if kind == "spring":
        if radius is None or turns is None:
            raise ValueError("spring needs radius and turns")
        recipe.update(radius=_number(radius), turns=_number(turns), phase=_number(phase), clockwise=bool(clockwise))
    elif radius is not None or turns is not None:
        raise ValueError("radius and turns apply to springs")
    recipe["samples"] = samples if samples is not None else max(32, math.ceil(float(turns)*32)) if kind == "spring" else 24
    if drivers:
        recipe["drivers"] = copy.deepcopy(drivers)
    for key, value in (("rest_length", rest_length), ("segment_lengths", segment_lengths), ("gravity", gravity),
                       ("stiffness", stiffness), ("preload", preload), ("force_curve", force_curve)):
        if value is not None:
            recipe[key] = copy.deepcopy(value)
    recipe = _prepare(design, recipe)
    with design.transaction("New deformation " + str(name)):
        result = design.feature("deformation", str(name), recipe=recipe)
        if design.__dict__.get("_batch") is None and result.status == "error":
            raise ValueError(str(name) + ": " + "; ".join(result.messages))
        ident = result.id
    return Deformation(design, ident)


def spring(design, name, *, start, end, radius, wire_diameter, turns, **options):
    """Helical spring between two axis-end attachments; radius is the coil centreline radius.

    Endpoints follow their occurrences. Optional drivers map length, radius, turns
    or phase directly to joint values. A length driver overrides endpoint distance,
    keeping its direction. Wire diameter stays constant.

    rest_length + stiffness (N/mm) and optional preload (N) report signed axial
    force: preload + stiffness * (rest_length - span). Alternatively force_curve
    lists [compression_mm, force_N] pairs; no extrapolation beyond its range.
    Forces are readouts, not solver feedback; coil bind makes the force unknown.
    """
    return create(design, name, kind="spring", anchors=[start, end], radius=radius,
                  diameter=wire_diameter, turns=turns, **options)


def cable(design, name, *, points, diameter, **options):
    """A smooth cable through attached points, with optional local tangent handles.

    Cubic routes allow changing length. For an inextensible hanging span, supply
    rest_length with two anchors, or segment_lengths with one fixed material length
    per span between guides. gravity defaults to world (0,0,-1). This uses native
    catenaries, without tangent handles, contact or sliding redistribution. Too-short
    or vertically degenerate slack spans explicitly report physics.valid=False.
    Use cleancad.tendon for analytical wrap/contact with pulleys.
    """
    return create(design, name, kind="cable", anchors=points, diameter=diameter, **options)


def get(design, name):
    f = design._feature(str(name))
    if f["type"] != "deformation":
        raise ValueError(str(name) + " is not a deformation")
    return Deformation(design, f["id"])


def all_deformations(design):
    return [Deformation(design, f["id"]) for f in design._features("deformation")]


class Deformation:
    """Stable feature handle; reads observe edits, undo, redo and pending joint motion."""
    def __init__(self, design, id):
        self.design, self.id = design, str(id)

    @property
    def data(self):
        return self.design._feature(self.id)["data"]["recipe"]

    @property
    def name(self):
        return self.design._feature(self.id)["name"]

    @property
    def body(self):
        return self.id + ".b0"

    def sample(self, *, mesh=False):
        """Current centreline, length, span, bounds, warnings and native sampling time.

        mesh=True also returns mesh.points and mesh.triangles. No document changes,
        no position capture, no feature rebuild; safe on a background document.
        """
        return json.loads(self.design._doc.deformation_sample_json(self.id, "mesh" if mesh else "summary"))

    def edit(self, **changes):
        """Undoable recipe edit. anchors replaces all attachments; drivers replaces all mappings."""
        unknown = set(changes) - {"anchors", "diameter", "radius", "turns", "phase", "clockwise", "samples", "sides", "drivers", "color",
                                  "rest_length", "segment_lengths", "gravity", "stiffness", "preload", "force_curve"}
        if unknown:
            raise ValueError("unknown deformation fields: " + ", ".join(sorted(unknown)))
        recipe = self.data
        recipe.update(changes)
        for key in ("rest_length", "segment_lengths", "gravity", "stiffness", "preload", "force_curve"):
            if key in recipe and recipe[key] is None:
                del recipe[key]
        recipe = _prepare(self.design, recipe)
        with self.design.transaction("Edit deformation " + self.name):
            result = self.design.edit(self.id, recipe=recipe)
            if self.design.__dict__.get("_batch") is None and result.status == "error":
                raise ValueError("; ".join(result.messages))
        return self

    def bake(self, name=None):
        """Freeze the current pose into a new, unshown mesh part. Source stays live and unchanged.

        The result can be saved, exported as STL/OBJ or converted using mesh_convert.
        It is a faceted approximation, not an exact swept B-rep.
        """
        from .design import Design
        sample = json.loads(self.design._doc.deformation_sample_json(self.id, "shape"))
        part = Design(name or (self.name + " snapshot"), show=False)
        part.feature("base_feature", self.name, bodies=sample["bodies"])
        return part

    def export_stl(self, path):
        """Export this envelope at its CURRENT live pose without capturing/moving the assembly."""
        if not str(path).lower().endswith(".stl"):
            raise ValueError("export_stl needs a .stl path")
        return self.bake().export(path)

    def __repr__(self):
        return "<Deformation %r (%s)>" % (self.name, self.data["kind"])

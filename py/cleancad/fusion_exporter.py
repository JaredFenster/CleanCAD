"""Runs inside Autodesk Fusion, by the Fusion bridge add-in or Fusion's own Scripts and Add-Ins: writes the open design's timeline to a folder, as
export.json and STEP files, for cc.fusion.load to rebuild. It imports nothing of CleanCAD's.

    export("C:/some/folder")

What it can read parametrically it writes out; whatever it can't (a feature type it doesn't know, or anything that goes wrong reading
one, a wrong guess about Fusion's API included) comes across as a STEP file of the model at that point in the timeline. So the worst that
happens to a feature is that it arrives without its history. Fusion's lengths are centimetres: everything here is converted to mm.

Each timeline row is read with the marker rolled to it (item.rollTo(True) just before, for a feature's inputs; rollTo(False) just
after); after it, the row's "after" is the bodies there ({"name", "volume" mm3, "area" mm2, "component"}: physical properties at high
accuracy) and "volume" their sum, so cc.fusion.load can compare the rebuild step by step (its report's "steps", "first_divergence").
The marker goes back where it was at the end.
"""
import json
import math
import os
import re
import traceback

import adsk.core
import adsk.fusion

FORMAT = "cleancad-fusion-export"
VERSION = 1


def _mm(v):
    return float(v) * 10.0


def _xyz(p):
    return [_mm(p.x), _mm(p.y), _mm(p.z)]


def _dir(v):
    return [float(v.x), float(v.y), float(v.z)]


def _kind(e):
    return e.objectType.split("::")[-1]


def _try(fn, default=None):
    try:
        return fn()
    except Exception:
        return default


def _list(collection):
    return [collection.item(i) for i in range(collection.count)]


def _param(p):
    """A ModelParameter: its name and expression, and its value in mm / degrees / plain."""
    unit = _try(lambda: p.unit, "")
    value = float(p.value)
    if unit in ("rad", "deg"):
        value = math.degrees(value)
    elif unit not in ("", "No Units"):
        value = _mm(value)      # any length: the API's value is cm whatever it's displayed in
    return {"param": p.name, "expression": p.expression, "value": value, "unit": unit}


# ---- Sketches

class _Ids:
    """Short ids for a sketch's entities, by token (Fusion's own objects are new Python objects at each access)."""

    def __init__(self):
        self.ids = {}

    def of(self, entity, prefix="e"):
        token = entity.entityToken
        if token not in self.ids:
            self.ids[token] = "%s%d" % (prefix, len(self.ids) + 1)
        return self.ids[token]


def _sketch(s):
    ids = _Ids()
    points = {}

    def point(p):
        pid = ids.of(p, "p")
        if pid not in points:
            g = p.geometry
            points[pid] = {"at": [_mm(g.x), _mm(g.y)], "fixed": bool(_try(lambda: p.isFixed, False))}
        return pid

    curves = []
    loose = []
    sc = s.sketchCurves

    def common(c, out):
        out["id"] = ids.of(c, "c")
        out["construction"] = bool(_try(lambda: c.isConstruction, False))
        if _try(lambda: c.isReference, False):
            out["projected"] = True
        curves.append(out)

    for c in _list(sc.sketchLines):
        common(c, {"type": "line", "p0": point(c.startSketchPoint), "p1": point(c.endSketchPoint)})
    for c in _list(sc.sketchCircles):
        common(c, {"type": "circle", "center": point(c.centerSketchPoint), "radius": _mm(c.radius)})
    for c in _list(sc.sketchArcs):
        # Through its middle, so nobody needs to agree which way round it runs.
        geometry = c.geometry
        a0, a1 = geometry.startAngle, geometry.endAngle
        middle = (a0 + a1) / 2 if a1 >= a0 else (a0 + a1) / 2 + math.pi
        cen = geometry.center
        ref = geometry.referenceVector
        ref_angle = math.atan2(ref.y, ref.x)
        at = ref_angle + middle
        common(c, {"type": "arc", "center": point(c.centerSketchPoint), "start": point(c.startSketchPoint), "end": point(c.endSketchPoint),
                   "mid": [_mm(cen.x + geometry.radius * math.cos(at)), _mm(cen.y + geometry.radius * math.sin(at))], "radius": _mm(c.radius)})
    for c in _list(sc.sketchEllipses):
        g = c.geometry
        major = g.majorAxis
        n = math.hypot(major.x, major.y) or 1.0
        common(c, {"type": "ellipse", "center": point(c.centerSketchPoint),
                   "major_end": [_mm(g.center.x + major.x / n * g.majorRadius), _mm(g.center.y + major.y / n * g.majorRadius)], "minor": _mm(g.minorRadius)})
    for c in _list(sc.sketchFittedSplines):
        common(c, {"type": "fit_spline", "points": [point(p) for p in _list(c.fitPoints)]})
    for c in _list(_try(lambda: sc.sketchFixedSplines) or _Empty()):
        # A fixed spline: its shape as points along it.
        g = c.geometry
        ev = g.evaluator
        ok, a, b = ev.getParameterExtents()
        pts = []
        for i in range(25):
            ok, p = ev.getPointAtParameter(a + (b - a) * i / 24)
            pts.append([_mm(p.x), _mm(p.y)])
        common(c, {"type": "fit_spline", "at": pts})
    for c in _list(_try(lambda: sc.sketchConicCurves) or _Empty()):
        common(c, {"type": "conic", "start": point(c.startSketchPoint), "end": point(c.endSketchPoint), "apex": point(c.apexSketchPoint), "rho": float(c.rho.value if hasattr(c.rho, "value") else c.rho)})
    for name in ("sketchEllipticalArcs",):
        extra = _try(lambda: getattr(sc, name))
        if extra is not None and extra.count:
            raise ValueError("elliptical arcs aren't carried across")
    known = set(points)
    for p in _list(s.sketchPoints):
        pid = point(p)
        if pid not in known and not _try(lambda: p.connectedEntities.count, 0):
            if pid != "origin":
                loose.append(pid)
    texts = []
    for t in _list(_try(lambda: s.sketchTexts) or _Empty()):
        texts.append({"text": t.text, "height": _mm(t.height), "font": t.fontName, "at": [_mm(t.position.x), _mm(t.position.y)] if _try(lambda: t.position) else None})

    def ref(entity):
        if entity is None:
            return None
        kind = _kind(entity)
        if kind == "SketchPoint":
            return point(entity)
        return ids.of(entity, "c")

    constraints = []
    # The attributes each constraint keeps its entities in.
    fields = {"CoincidentConstraint": ("point", "entity"), "HorizontalConstraint": ("line",), "VerticalConstraint": ("line",),
              "HorizontalPointsConstraint": ("pointOne", "pointTwo"), "VerticalPointsConstraint": ("pointOne", "pointTwo"),
              "ParallelConstraint": ("lineOne", "lineTwo"), "PerpendicularConstraint": ("lineOne", "lineTwo"),
              "CollinearConstraint": ("lineOne", "lineTwo"), "TangentConstraint": ("curveOne", "curveTwo"), "EqualConstraint": ("curveOne", "curveTwo"),
              "ConcentricConstraint": ("entityOne", "entityTwo"), "MidPointConstraint": ("point", "midPointCurve"),
              "SymmetryConstraint": ("entityOne", "entityTwo", "symmetryLine"), "SmoothConstraint": ("curveOne", "curveTwo")}
    dropped = []
    for c in _list(s.geometricConstraints):
        kind = _kind(c)
        try:
            constraints.append({"type": kind.replace("Constraint", "").lower(), "refs": [ref(getattr(c, f)) for f in fields[kind]]})
        except Exception:
            dropped.append(kind)
    dimensions = []
    for k in _list(s.sketchDimensions):
        kind = _kind(k)
        try:
            d = _param(k.parameter)
            d["driven"] = not _try(lambda: k.isDriving, True)
            if kind == "SketchLinearDimension":
                orient = k.orientation
                orients = adsk.fusion.DimensionOrientations
                d.update(type="distance", refs=[ref(k.entityOne), ref(k.entityTwo)],
                         orient="horizontal" if orient == orients.HorizontalDimensionOrientation else "vertical" if orient == orients.VerticalDimensionOrientation else "aligned")
            elif kind == "SketchOffsetDimension":
                d.update(type="distance", refs=[ref(k.line), ref(k.entityTwo)], orient="aligned")
            elif kind == "SketchAngularDimension":
                d.update(type="angle", refs=[ref(k.lineOne), ref(k.lineTwo)])
            elif kind == "SketchDiameterDimension":
                d.update(type="diameter", refs=[ref(k.entity)])
            elif kind == "SketchRadialDimension":
                d.update(type="radius", refs=[ref(k.entity)])
            elif kind == "SketchEllipseMajorRadiusDimension":
                d.update(type="major_radius", refs=[ref(k.ellipse)])
            elif kind == "SketchEllipseMinorRadiusDimension":
                d.update(type="minor_radius", refs=[ref(k.ellipse)])
            else:
                raise ValueError(kind)
            dimensions.append(d)
        except Exception:
            dropped.append(kind)
    t = s.transform
    origin, x, y, z = t.getAsCoordinateSystem()
    return {"frame": {"origin": _xyz(origin), "x": _dir(x), "y": _dir(y), "normal": _dir(z)},
            "plane": _try(lambda: s.referencePlane.name), "points": points, "curves": curves, "loose": loose, "texts": texts,
            "constraints": constraints, "dimensions": dimensions, "dropped": dropped}


class _Empty:
    count = 0

    def item(self, i):
        raise IndexError(i)


# ---- What features refer to

def _edge(e):
    out = {"length": _mm(_try(lambda: e.length, 0.0))}
    g = e.geometry
    kind = _kind(g)
    if kind == "Circle3D":
        out.update(kind="circle", center=_xyz(g.center), radius=_mm(g.radius))
    else:
        out["kind"] = {"Line3D": "line", "Arc3D": "arc"}.get(kind, "other")
        if kind == "Arc3D":
            out["radius"] = _mm(g.radius)
        out["ends"] = [_xyz(e.startVertex.geometry), _xyz(e.endVertex.geometry)]
    ok, a, b = e.evaluator.getParameterExtents()
    ok, p = e.evaluator.getPointAtParameter((a + b) / 2)
    out["mid"] = _xyz(p)
    return out


def _face(f):
    return {"centroid": _xyz(f.centroid), "area": float(f.area) * 100.0, "normal": _dir(f.evaluator.getNormalAtPoint(f.pointOnFace)[1]) if _try(lambda: f.evaluator) else None}


def _profile(p):
    area = p.areaProperties()
    return {"sketch": p.parentSketch.name, "area": float(area.area) * 100.0, "centroid": [_mm(area.centroid.x), _mm(area.centroid.y)]}


def _profiles(input_):
    kind = _kind(input_)
    if kind == "Profile":
        return [_profile(input_)]
    if kind == "BRepFace":
        return [{"face": _face(input_)}]
    if kind == "ObjectCollection":
        return [q for item in _list(input_) for q in _profiles(item)]
    raise ValueError("profile of kind " + kind)


def _operation(f):
    ops = adsk.fusion.FeatureOperations
    op = f.operation
    return {ops.JoinFeatureOperation: "join", ops.CutFeatureOperation: "cut", ops.IntersectFeatureOperation: "intersect",
            ops.NewBodyFeatureOperation: "new", ops.NewComponentFeatureOperation: "component"}[op]


def _extent(ext):
    kind = _kind(ext)
    if kind == "DistanceExtentDefinition":
        return dict(_param(ext.distance), kind="distance")
    if kind == "ThroughAllExtentDefinition":
        return {"kind": "all", "flip": bool(_try(lambda: ext.isPositiveDirection is False, False))}
    raise ValueError("extent of kind " + kind)


def _axis(a):
    kind = _kind(a)
    if kind == "SketchLine":
        return {"sketch": a.parentSketch.name, "p0": [_mm(a.startSketchPoint.geometry.x), _mm(a.startSketchPoint.geometry.y)],
                "p1": [_mm(a.endSketchPoint.geometry.x), _mm(a.endSketchPoint.geometry.y)]}
    if kind == "ConstructionAxis":
        return {"name": a.name}
    if kind == "BRepEdge":
        return {"edge": _edge(a)}
    raise ValueError("axis of kind " + kind)


def _bodies(f):
    return [b.name for b in _list(f.bodies)]


# ---- Feature by feature: each returns what cc.fusion.load needs, or raises (then it's a STEP file)

def _extrude(f):
    out = {"profiles": _profiles(f.profile), "op": _operation(f)}
    kinds = adsk.fusion.FeatureExtentTypes
    if f.extentType == kinds.OneSideFeatureExtentType:
        out["direction"] = "one"
    elif f.extentType == kinds.SymmetricFeatureExtentType:
        out["direction"] = "symmetric"
        out["whole"] = bool(_try(lambda: f.symmetricExtent.isFullLength, False))
    else:
        out["direction"] = "two"
        out["side2"] = _extent(f.extentTwo)
    out["side1"] = _extent(f.extentOne) if out["direction"] != "symmetric" or _try(lambda: f.extentOne) else _extent(f.symmetricExtent)
    taper = _try(lambda: f.taperAngleOne)
    if taper is not None and abs(taper.value) > 1e-9:
        out["taper"] = _param(taper)
    start = _try(lambda: f.startExtent)
    if start is not None and _kind(start) == "OffsetStartDefinition":
        out["start_offset"] = _param(start.offset)
    elif start is not None and _kind(start) != "ProfilePlaneStartDefinition":
        raise ValueError("start of kind " + _kind(start))
    return out


def _revolve(f):
    out = {"profiles": _profiles(f.profile), "op": _operation(f), "axis": _axis(f.axis)}
    ext = f.extentDefinition
    kind = _kind(ext)
    if kind == "FullRevolveExtentDefinition":
        out["angle"] = None
    elif kind == "AngleExtentDefinition":
        out["angle"] = _param(ext.angle)
    else:
        raise ValueError("revolve extent of kind " + kind)
    return out


def _fillet(f):
    sets = []
    for s in _list(f.edgeSets):
        kind = _kind(s)
        if kind != "ConstantRadiusFilletEdgeSet":
            raise ValueError("fillet set of kind " + kind)
        sets.append(dict(_param(s.radius), edges=[_edge(e) for e in _list(s.edges)]))
    return {"sets": sets}


def _chamfer(f):
    sets = []
    for s in _list(f.edgeSets):
        kind = _kind(s)
        row = {"edges": [_edge(e) for e in _list(s.edges)]}
        if kind == "EqualDistanceChamferEdgeSet":
            row.update(_param(s.distance))
        elif kind == "TwoDistancesChamferEdgeSet":
            row.update(_param(s.distanceOne))
            row["distance2"] = _param(s.distanceTwo)
        else:
            raise ValueError("chamfer set of kind " + kind)
        sets.append(row)
    return {"sets": sets}


def _shell(f):
    faces = []
    bodies = []
    for e in _list(f.inputEntities):
        if _kind(e) == "BRepFace":
            faces.append(_face(e))
        else:
            bodies.append(e.name)
    inside = _try(lambda: f.insideThickness)
    outside = _try(lambda: f.outsideThickness)
    use = inside if inside is not None and abs(inside.value) > 0 else outside
    return {"faces": faces, "bodies": bodies, "thickness": _param(use), "direction": "inside" if use is inside else "outside"}


def _combine(f):
    return {"target": f.targetBody.name, "tools": [b.name for b in _list(f.toolBodies)], "keep_tools": bool(f.isKeepToolBodies),
            "op": {adsk.fusion.FeatureOperations.JoinFeatureOperation: "join", adsk.fusion.FeatureOperations.CutFeatureOperation: "cut",
                   adsk.fusion.FeatureOperations.IntersectFeatureOperation: "intersect"}[f.operation]}


def _plane(f):
    d = f.definition
    kind = _kind(d)
    if kind == "ConstructionPlaneOffsetDefinition":
        base = d.planarEntity
        out = {"how": "offset", "offset": _param(d.offset)}
        if _kind(base) == "BRepFace":
            out["face"] = _face(base)
        else:
            out["base"] = base.name
        return out
    # Any other plane: where it is. It no longer follows what made it; the report says which those are.
    g = f.geometry
    return {"how": "fixed", "origin": _xyz(g.origin), "normal": _dir(g.normal), "x": _dir(g.uDirection)}


def _pattern_inputs(f):
    bodies, features = [], []
    for e in _list(f.inputEntities):
        kind = _kind(e)
        if kind == "BRepBody":
            bodies.append(e.name)
        elif kind.endswith("Feature"):
            features.append(e.name)
        else:
            raise ValueError("a pattern of " + kind)
    return {"bodies": bodies, "features": features}


def _rectangular(f):
    out = _pattern_inputs(f)
    out.update(count=int(f.quantityOne.value), spacing=_param(f.distanceOne), direction=_axis(f.directionOneEntity))
    if int(f.quantityTwo.value) > 1:
        out.update(count2=int(f.quantityTwo.value), spacing2=_param(f.distanceTwo), direction2=_axis(f.directionTwoEntity))
    return out


def _circular(f):
    out = _pattern_inputs(f)
    out.update(count=int(f.quantity.value), angle=_param(f.totalAngle), axis=_axis(f.axis), symmetric=bool(_try(lambda: f.isSymmetric, False)))
    return out


def _mirror(f):
    out = _pattern_inputs(f)
    plane = f.mirrorPlane
    out["plane"] = plane.name if _kind(plane) != "BRepFace" else {"face": _face(plane)}
    return out


def _hole(f):
    ok_types = {adsk.fusion.HoleTypes.SimpleHoleType: "simple"}
    if f.holeType not in ok_types:
        raise ValueError("a hole that isn't simple")
    ext = _extent(f.extentDefinition)
    out = {"diameter": _param(f.holeDiameter), "extent": ext}
    positions = [_xyz(p) for p in _try(lambda: [f.position], [])]
    pts = _try(lambda: _list(f.sketchPoints))
    if pts:
        positions = [_xyz(p.worldGeometry) for p in pts]
    if not positions:
        raise ValueError("a hole with no positions")
    out["positions"] = positions
    return out


_READERS = {"ExtrudeFeature": ("extrude", _extrude), "RevolveFeature": ("revolve", _revolve), "FilletFeature": ("fillet", _fillet),
            "ChamferFeature": ("chamfer", _chamfer), "ShellFeature": ("shell", _shell), "CombineFeature": ("combine", _combine),
            "ConstructionPlane": ("plane", _plane), "RectangularPatternFeature": ("rectangular_pattern", _rectangular),
            "CircularPatternFeature": ("circular_pattern", _circular), "MirrorFeature": ("mirror", _mirror), "HoleFeature": ("hole", _hole)}


# ---- Assemblies

_JOINT_TYPES = {"RigidJointMotion": "rigid", "RevoluteJointMotion": "revolute", "SliderJointMotion": "slider", "CylindricalJointMotion": "cylindrical",
                "PinSlotJointMotion": "pin_slot", "PlanarJointMotion": "planar", "BallJointMotion": "ball"}


# Timeline rows that place parts and make no geometry: one that can't be read comes across unread, never as a STEP snapshot.
_ASSEMBLY_KINDS = {"Occurrence", "Joint", "AsBuiltJoint", "RigidGroup", "JointOrigin", "MotionLink", "Snapshot", "ContactSet"}


def _transform(t):
    m = t.asArray()
    # Row-major 4x4, cm in its last column: as the importer wants, 3x4 in mm.
    return [float(m[0]), float(m[1]), float(m[2]), _mm(m[3]), float(m[4]), float(m[5]), float(m[6]), _mm(m[7]), float(m[8]), float(m[9]), float(m[10]), _mm(m[11])]


def _source(o):
    'CleanCAD  source.'
    if not _try(lambda: o.isReferencedComponent, False):
        return None
    df = _try(lambda: o.component.parentDesign.parentDocument.dataFile)
    if df is None:
        return None
    return {"name": _try(lambda: df.name), "id": _try(lambda: df.id), "version": _try(lambda: df.versionNumber),
            "project": _try(lambda: df.parentProject.name), "folder": _try(lambda: df.parentFolder.name)}


def _occurrence(o):
    return {"component": o.component.name, "name": o.name, "transform": _transform(o.transform2 if _try(lambda: o.transform2) else o.transform),
            "grounded": bool(_try(lambda: o.isGrounded, False)), "parent": _try(lambda: o.assemblyContext.fullPathName),
            "path": _try(lambda: o.fullPathName, o.name), "referenced": bool(_try(lambda: o.isReferencedComponent, False)),
            "source": _source(o)}


def _compose(a, b):
    """Two 3x4 row-major transforms (mm): a after b."""
    out = []
    for r in range(3):
        row = [sum(a[r * 4 + k] * b[k * 4 + c] for k in range(3)) for c in range(3)]
        row.append(sum(a[r * 4 + k] * b[k * 4 + 3] for k in range(3)) + a[r * 4 + 3])
        out += row
    return out


_IDENTITY = [1.0, 0, 0, 0, 0, 1.0, 0, 0, 0, 0, 1.0, 0]


class _OwnDocuments:
    'CleanCAD  OwnDocuments.'

    def __init__(self):
        self.locals = {}     # dataFile id -> {occurrence name: transform in its design's root} (None: couldn't)
        self.opened = []

    def children(self, o):
        df = _try(lambda: o.component.parentDesign.parentDocument.dataFile)
        key = _try(lambda: df.id)
        if df is None or key is None:
            return None
        if key not in self.locals:
            self.locals[key] = _try(lambda: self._read(df))
        return self.locals[key]

    def _read(self, df):
        app = adsk.core.Application.get()
        doc = None
        for d in _list(app.documents):
            if _try(lambda: d.dataFile.id) == df.id and _try(lambda: d.isVisible, False):
                doc = d   # (a tab of its own: as the user has it)
                break
        if doc is None:
            doc = app.documents.open(df, False)
            if doc is None:
                return None
            self.opened.append(doc)
        design = adsk.fusion.Design.cast(doc.products.itemByProductType("DesignProductType"))
        if design is None:
            return None
        if doc in self.opened:
            _try(lambda: design.computeAll())
        return {c.name: _transform(c.transform2) for c in _list(design.rootComponent.occurrences)}

    def close(self):
        for doc in self.opened:
            _try(lambda: doc.close(False))
        self.opened = []


def _occurrence_rows(root, own=True):
    """Every occurrence under the root, nested ones too (by full path "A:1+B:2"): "transform" where it is in the world (mm, 3x4),
    "local" in its parent, "fusion_transform" what the assembly's transform2 says, "placement" "own document" (a referenced
    design's occurrence, from its design opened on its own: _OwnDocuments) | "context" (as the assembly reads it)."""
    docs = _OwnDocuments() if own else None
    rows = []

    def walk(occurrences, parent_world, own_locals, prefix):
        for o in _list(occurrences):
            row = _occurrence(o)
            path = prefix + "+" + o.name if prefix else o.name
            row["path"] = path
            row["fusion_transform"] = row["transform"]
            local = own_locals.get(o.name) if own_locals else None
            if local is not None:
                row["local"] = local
                row["transform"] = _compose(parent_world, local)
                row["placement"] = "own document"
            else:
                row["placement"] = "context"
            row["children"] = _try(lambda: o.childOccurrences.count, 0)
            rows.append(row)
            if row["children"]:
                inner = docs.children(o) if docs is not None and row["referenced"] else None
                walk(o.childOccurrences, row["transform"], inner, path)

    try:
        walk(root.occurrences, _IDENTITY, None, "")
    finally:
        if docs is not None:
            docs.close()
    return rows


def _joint_geometry(j):
    'CleanCAD  joint geometry.'
    for get in (lambda: j.geometryOrOriginOne, lambda: j.geometry):
        g = _try(get)
        if g is not None and _kind(g) == "JointOrigin":
            g = _try(lambda: g.geometry)
        if g is not None and _try(lambda: g.origin) is not None:
            return g
    return None


def _joint(j):
    out = {"joint_type": _JOINT_TYPES[_kind(j.jointMotion)], "a": j.occurrenceOne.fullPathName if j.occurrenceOne else None,
           "b": j.occurrenceTwo.fullPathName if j.occurrenceTwo else None}
    g = _joint_geometry(j)
    out["origin"] = None if g is None else {"point": _xyz(g.origin), "z": _dir(g.primaryAxisVector), "x": _dir(g.secondaryAxisVector)}
    return out


def _rigid_group(g):
    return {"occurrences": [o.fullPathName for o in _list(g.occurrences)]}


# ---- The whole design

def _safe_name(text):
    return re.sub(r"[^A-Za-z0-9_.-]+", "_", text)[:60]


def _volume(b):
    """A body's volume in cm3: its physical properties at high accuracy where the API has them, else the plain property."""
    accuracy = _try(lambda: adsk.fusion.CalculationAccuracy.HighCalculationAccuracy)
    if accuracy is not None:
        v = _try(lambda: b.getPhysicalProperties(accuracy).volume)
        if v is not None:
            return float(v)
    v = _try(lambda: b.physicalProperties.volume)
    return float(v) if v is not None else float(b.volume)


def _body_stats(root):
    out = []
    for b in _list(root.bRepBodies) + [b for o in _list(root.allOccurrences) for b in _list(o.bRepBodies)]:
        out.append({"name": b.name, "volume": _volume(b) * 1000.0, "area": float(b.area) * 100.0, "component": b.parentComponent.name})
    return out


def _step(design, folder, name):
    path = os.path.join(folder, name + ".step")
    manager = design.exportManager
    options = manager.createSTEPExportOptions(path, design.rootComponent)
    if not manager.execute(options):
        raise RuntimeError("Fusion wouldn't export " + path)
    return os.path.basename(path)


def _items(timeline):
    out = []
    for i in range(timeline.count):
        it = timeline.item(i)
        if it.isGroup:
            group = adsk.fusion.TimelineGroup.cast(it)
            out.extend(_list(group))
        else:
            out.append(it)
    return out


def export(folder, design=None, open_references=True):
    """Writes export.json and its STEP files to `folder` (made if need be). The timeline's marker goes back where it was. Returns a summary.
    open_references: where an occurrence of a referenced design is placed inside it is read from that design opened as a document of its
    own (_OwnDocuments: the assembly's own transform2 can be stale there), closed again after; False: as the assembly reads it."""
    if design is None:
        design = adsk.fusion.Design.cast(adsk.core.Application.get().activeProduct)
    if design is None:
        raise RuntimeError("the active document isn't a design")
    os.makedirs(folder, exist_ok=True)
    root = design.rootComponent
    out = {"format": FORMAT, "version": VERSION, "name": root.name, "units": "mm", "parameters": [], "timeline": [], "occurrences": []}
    for p in _list(design.userParameters):
        row = _param(p)
        row.update(name=row.pop("param"), comment=_try(lambda: p.comment, ""), favorite=bool(_try(lambda: p.isFavorite, False)))
        out["parameters"].append(row)
    parametric = _try(lambda: design.designType == adsk.fusion.DesignTypes.ParametricDesignType, True)
    if parametric:
        timeline = design.timeline
        marker = timeline.markerPosition
        try:
            for index, it in enumerate(_items(timeline)):
                out["timeline"].append(_item(design, it, index, folder))
        finally:
            timeline.markerPosition = marker
    else:
        out["direct"] = True
    out["occurrences"] = _occurrence_rows(root, own=open_references)
    out["final"] = {"bodies": _body_stats(root), "step": _step(design, folder, "final")}
    with open(os.path.join(folder, "export.json"), "w", encoding="utf-8") as f:
        json.dump(out, f, indent=1)
    kinds = {}
    for row in out["timeline"]:
        kinds[row["type"]] = kinds.get(row["type"], 0) + 1
    return {"path": os.path.join(folder, "export.json"), "items": len(out["timeline"]), "kinds": kinds}


def _item(design, it, index, folder):
    entity = it.entity
    name = it.name
    row = {"index": index, "name": name, "suppressed": bool(_try(lambda: it.isSuppressed, False))}
    kind = _kind(entity) if entity is not None else "Unknown"
    row["fusion_type"] = kind
    row["component"] = _try(lambda: entity.parentComponent.name)
    if row["suppressed"]:
        row["type"] = "suppressed"
        return row
    try:
        if kind == "Sketch":
            it.rollTo(False)
            row["type"] = "sketch"
            row["sketch"] = _sketch(entity)
        elif kind == "Occurrence":
            it.rollTo(False)
            row["type"] = "component"
            row["occurrence"] = _occurrence(entity)
        elif kind in ("Joint", "AsBuiltJoint"):
            it.rollTo(False)
            row["type"] = "joint"
            row["joint"] = _joint(entity)
            row["as_built"] = kind == "AsBuiltJoint"
        elif kind == "RigidGroup":
            it.rollTo(False)
            row["type"] = "rigid_group"
            row["rigid_group"] = _rigid_group(entity)
        elif kind in _READERS:
            # (A feature's inputs are only sure to be there with the marker just before it.)
            it.rollTo(True)
            row["type"], reader = _READERS[kind]
            row["data"] = reader(entity)
            it.rollTo(False)
            row["bodies"] = _try(lambda: _bodies(entity), [])
        else:
            raise ValueError("no reader for " + kind)
    except Exception as e:
        it.rollTo(False)
        row.pop("data", None)
        row.pop("sketch", None)
        if kind in _ASSEMBLY_KINDS:
            # It places parts and makes no geometry: a STEP of the model would stand in for everything before it, wrongly.
            row.pop("joint", None)
            row.pop("rigid_group", None)
            row.pop("occurrence", None)
            row["type"] = "unread"
            row["why"] = "%s: %s" % (type(e).__name__, e)
            row["trace"] = traceback.format_exc()[-800:]
            if kind in ("Joint", "AsBuiltJoint"):
                row["joint"] = {"why": row["why"], "a": _try(lambda: entity.occurrenceOne.fullPathName),
                                "b": _try(lambda: entity.occurrenceTwo.fullPathName)}
                row["type"] = "joint"
            row["after"] = _try(lambda: _body_stats(design.rootComponent), [])
            row["volume"] = sum(b["volume"] for b in row["after"])
            return row
        row["type"] = "snapshot"
        row["why"] = "%s: %s" % (type(e).__name__, e)
        row["trace"] = traceback.format_exc()[-800:]
        row["step"] = _step(design, folder, "%03d_%s" % (index, _safe_name(name)))
    # With the marker just after it (every branch above leaves it there): the model's bodies, and their volume in all, for
    # cc.fusion.load to compare step by step.
    row["after"] = _try(lambda: _body_stats(design.rootComponent), [])
    row["volume"] = sum(b["volume"] for b in row["after"])
    return row

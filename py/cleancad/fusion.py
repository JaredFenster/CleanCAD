"""Bringing a Fusion design across with its history (cc.fusion).

    cc.fusion.pull("C:/some/folder")          # with Fusion open and the Fusion bridge add-in running: export the open design there
    d, report = cc.fusion.load("C:/some/folder")   # rebuild it here

The exporter (cleancad/fusion_exporter.py) runs inside Fusion. It has only been run against a stand-in for Fusion's API, written from its
documentation (tests/python/fake_adsk.py), not against Fusion itself; anything it reads wrongly falls back to a STEP file of the model at
that point, and load's report says feature by feature how each came across.
"""
import json
import math
import os
from pathlib import Path
import re
import socket

from .design import Design, OpError, Sketch, _Batch

FORMAT = "cleancad-fusion-export"


# ---- Fetching it

def exporter_path():
    """The script to run inside Fusion: export(folder) writes the open design there."""
    return os.path.join(os.path.dirname(os.path.abspath(__file__)), "fusion_exporter.py")


def bridge_state():
    """Read CLEANCAD_FUSION_BRIDGE or APPDATA/fusion/bridge.json, if valid."""
    explicit = os.environ.get("CLEANCAD_FUSION_BRIDGE")
    base = os.environ.get("APPDATA")
    if not explicit and not base:
        return None
    path = Path(explicit) if explicit else Path(base) / "fusion/bridge.json"
    try:
        state = json.loads(path.read_text(encoding="utf-8"))
        if isinstance(state, dict) and isinstance(state.get("token"), str) and 1 <= int(state.get("port", 0)) <= 65535:
            return state
    except (OSError, ValueError, TypeError):
        pass
    return None


def pull(folder, state=None, budget=600):
    """Has Fusion export its open design to `folder`, through the Fusion bridge add-in. state: {"port", "token"} (default: from the add-in's own
    file). Returns the exporter's summary. Raises if the add-in isn't there, or says why the export failed."""
    state = state or bridge_state()
    if not state:
        raise ConnectionError("the Fusion bridge add-in isn't running: start Fusion, or run it from Utilities > Add-Ins")
    with open(exporter_path(), encoding="utf-8") as f:
        script = f.read()
    code = script + "\nexport(%r)\n" % os.path.abspath(str(folder))
    request = {"op": "exec", "token": state["token"], "client": "cleancad", "label": "Export the timeline for CleanCAD", "budget": float(budget), "code": code}
    with socket.create_connection(("127.0.0.1", int(state["port"])), timeout=5) as sock:
        sock.settimeout(float(budget) + 30)
        sock.sendall(json.dumps(request).encode("utf-8") + b"\n")
        reader = sock.makefile("rb")
        line = reader.readline()
    if not line:
        raise ConnectionError("the add-in closed the connection without answering")
    reply = json.loads(line)
    if not reply.get("ok"):
        raise RuntimeError("Fusion: " + str(reply.get("error") or reply))
    with open(os.path.join(str(folder), "export.json"), encoding="utf-8") as f:
        exported = json.load(f)
    return {"path": os.path.join(str(folder), "export.json"), "items": len(exported["timeline"]), "output": reply.get("output", "")}


# ---- Rebuilding it

_FUSION_UNITS_OK = {"", "mm", "cm", "m", "in", "ft", "um", "deg", "rad", "No Units"}


def _unit_kind(unit):
    if unit in ("deg", "rad"):
        return "angle"
    if unit in ("", "No Units"):
        return "unitless"
    return "length"


class _Importer:
    def __init__(self, data, folder, name, designs=None):
        self.data = data
        self.folder = folder
        self.d = Design(name or data.get("name") or "Imported", show=True)
        self.sketches = {}       # Fusion's name: (Sketch, {its ids: ours})
        self.names = {}          # Fusion's feature name: ours (as given)
        self.bindings = []       # (our parameter, Fusion's name, Fusion's expression, Fusion's value)
        self.rows = []
        self.occurrences = {}    # Fusion's path: ours
        self.components = {}     # component name: our path
        self._final_shape = None  # Fusion's final model, read when it's first wanted (_final)
        self.designs = designs    # referenced designs: {Fusion's name: our file} or a function of the occurrence
        self._tree_cache = None

    # ---- References

    def _bind(self, ours, value):
        """A dimension of ours stands for a parameter of Fusion's: renamed, and given its expression, when all are made."""
        if ours and value and value.get("param"):
            self.bindings.append((str(ours), value["param"], value.get("expression", ""), value.get("value")))

    def _feature_param(self, feature, key, value):
        data = self.d._feature(feature)["data"]
        text = data.get(key)
        if isinstance(text, str) and value:
            self._bind(text, value)

    @staticmethod
    def _number(value, unit="mm"):
        return "%.12g %s" % (abs(value["value"]) if isinstance(value, dict) else abs(value), unit)

    def _find_edge(self, spec):
        best, score = None, math.inf
        for e in self.d.edges():
            if spec.get("kind") == "circle":
                if e.get("type") != "circle":
                    continue
                s = math.dist(e["c"], spec["center"]) + abs(e.get("r", 0) - spec["radius"])
            else:
                ends = e.get("ends")
                if not ends or "ends" not in spec:
                    continue
                a, b = spec["ends"]
                s = min(math.dist(ends[0], a) + math.dist(ends[1], b), math.dist(ends[0], b) + math.dist(ends[1], a))
                s += abs(e.get("size", 0) - spec.get("length", e.get("size", 0))) * 0.1
            if s < score:
                best, score = e, s
        if best is None or score > 0.05:
            raise ValueError("no edge here where Fusion had it (%s)" % (spec.get("center") or spec.get("mid"),))
        return best

    def _find_face(self, spec):
        best, score = None, math.inf
        for f in self.d.faces():
            s = math.dist(f["c"], spec["centroid"]) + abs(f.get("size", 0) - spec["area"]) / max(math.sqrt(spec["area"]), 1e-9)
            if s < score:
                best, score = f, s
        if best is None or score > 0.5:
            raise ValueError("no face here where Fusion had it (%s)" % (spec["centroid"],))
        return best

    def _regions(self, profiles):
        """Our points inside the regions Fusion's profiles were: by area first, then by where."""
        by_sketch = {}
        for p in profiles:
            by_sketch.setdefault(p["sketch"], []).append(p)
        if len(by_sketch) != 1:
            raise ValueError("profiles from several sketches")
        name, wanted = next(iter(by_sketch.items()))
        sketch = self.sketches[name][0]
        found = sketch.profiles()
        points = []
        for p in wanted:
            best, score = None, math.inf
            for q in found:
                s = abs(q["area"] - p["area"]) / max(p["area"], 1e-9) * 100 + math.dist(q["at"], p["centroid"]) * 1e-3
                if s < score:
                    best, score = q, s
            if best is None or abs(best["area"] - p["area"]) > 0.02 * p["area"] + 1e-3:
                raise ValueError("no region of %.3f mm2 in sketch %s" % (p["area"], name))
            points.append(tuple(best["at"]))
        return sketch, points

    def _axis(self, spec):
        if "name" in spec:
            names = {"X": "X", "Y": "Y", "Z": "Z"}
            short = spec["name"].split()[0] if spec["name"] else ""
            return names.get(short, spec["name"])
        if "sketch" in spec:
            sketch, ids = self.sketches[spec["sketch"]]
            for c in sketch.curves:
                if c["type"] != "line":
                    continue
                pts = sketch.points
                a, b = pts[c["p0"]], pts[c["p1"]]
                if (math.dist(a, spec["p0"]) < 1e-3 and math.dist(b, spec["p1"]) < 1e-3) or (math.dist(a, spec["p1"]) < 1e-3 and math.dist(b, spec["p0"]) < 1e-3):
                    return sketch.ref(c["id"])
            raise ValueError("no such line in sketch %s" % spec["sketch"])
        if "edge" in spec:
            return self._find_edge(spec["edge"])
        raise ValueError("an axis: %s" % (spec,))

    # ---- Items

    def sketch(self, item):
        spec = item["sketch"]
        f = spec["frame"]
        plane = {"frame": {"origin": f["origin"], "x": f["x"], "normal": f["normal"]}}
        for name, x, n in (("XY", (1, 0, 0), (0, 0, 1)), ("XZ", (1, 0, 0), (0, -1, 0)), ("YZ", (0, 1, 0), (1, 0, 0))):
            if max(abs(v) for v in f["origin"]) < 1e-9 and math.dist(f["x"], x) < 1e-9 and math.dist(f["normal"], n) < 1e-9:
                plane = name
                break
        made = self.d._add_feature("sketch", item["name"], {"plane": plane, "points": {}, "curves": [], "constraints": [], "dimensions": []})
        s = Sketch(self.d, made["id"])
        ids = {}
        pts = spec["points"]

        def at(pid):
            """Where a point goes: ours if it's made, else its coordinates."""
            return ids[pid] if pid in ids else tuple(pts[pid]["at"])

        # Two ops (s.batch): every point and curve, then every fix, constraint and dimension. One op each took ~0.1 s apiece on a
        # big sketch (Rear Pulley's 7 sketches 92 s, 754 of them fixes); batched, a few seconds.
        fixed = set()
        joins = []     # (an arc's centre, the point it's on)
        with s.batch(label="Sketch from Fusion") as geometry:
            for c in spec["curves"]:
                construction = bool(c.get("construction"))
                kind = c["type"]
                if kind == "line":
                    made = s.line(at(c["p0"]), at(c["p1"]), construction=construction)
                    ids[c["p0"]], ids[c["p1"]], ids[c["id"]] = str(made.p0), str(made.p1), str(made)
                elif kind == "circle":
                    b = _Batch(s)
                    centre, _ = b.point(at(c["center"]))
                    cid = b.curve("circle", construction, center=centre, radius=c["radius"])
                    got = b.send("Circle")["ids"]
                    ids[c["center"]] = got.get(centre, centre)
                    ids[c["id"]] = got[cid]
                elif kind == "arc":
                    start, end = at(c["start"]), at(c["end"])
                    made = s.arc3(start, tuple(c["mid"]), end, construction=construction)
                    # (arc3 runs counter-clockwise, swapping its ends if it must: as it does, from where they are.)
                    (ax, ay), (mx, my), (bx, by) = s._xy(start), c["mid"], s._xy(end)
                    ccw = (mx - ax) * (by - ay) - (my - ay) * (bx - ax) > 0
                    first, second = (str(made.start), str(made.end)) if ccw else (str(made.end), str(made.start))
                    ids[c["start"]], ids[c["end"]], ids[c["id"]] = first, second, str(made)
                    if c["center"] in ids:
                        joins.append((str(made.center), ids[c["center"]]))
                    else:
                        ids[c["center"]] = str(made.center)
                elif kind == "ellipse":
                    made = s.ellipse(at(c["center"]), tuple(c["major_end"]), minor=c["minor"])
                    ids[c["center"]], ids[c["id"]] = str(made.center), str(made)
                elif kind == "fit_spline":
                    through = c.get("at") or [at(p) for p in c["points"]]
                    made = s.fit_spline(*[tuple(p) if not isinstance(p, str) else p for p in through])
                    ids[c["id"]] = str(made)
                    for p, q in zip(c.get("points", []), getattr(made, "points", [])):
                        ids[p] = str(q)
                elif kind == "conic":
                    made = s.conic(at(c["start"]), at(c["end"]), at(c["apex"]), rho=c.get("rho", 0.5))
                    ids[c["id"]] = str(made)
                else:
                    raise ValueError("a curve of type " + kind)
                if c.get("projected"):
                    fixed.update(p for p in (c.get("p0"), c.get("p1"), c.get("start"), c.get("end"), c.get("center")) if p)
            for pid in spec.get("loose", []):
                if pid not in ids:
                    ids[pid] = str(s.point(tuple(pts[pid]["at"])))
            for t in spec.get("texts", []):
                if t.get("at"):
                    s.text(t["text"], tuple(t["at"]), height="%g mm" % t["height"], font=t.get("font") or "Arial")
        ids = {k: geometry.id(v) for k, v in ids.items()}
        joins = [(geometry.id(a), geometry.id(b)) for a, b in joins]
        self.sketches[item["name"]] = (s, ids)
        dropped = list(spec.get("dropped", []))
        methods = {"coincident": s.coincident, "horizontal": s.horizontal, "vertical": s.vertical, "horizontalpoints": s.horizontal, "verticalpoints": s.vertical,
                   "parallel": s.parallel, "perpendicular": s.perpendicular, "collinear": s.collinear, "tangent": s.tangent, "equal": s.equal,
                   "concentric": s.concentric, "midpoint": s.midpoint, "symmetry": s.symmetric, "smooth": s.curvature}

        def mine(ref):
            if ref in ids:
                return ids[ref]
            if ref in pts and math.hypot(*pts[ref]["at"]) < 1e-9:
                return "O"
            raise KeyError(ref)

        # Where Fusion has the origin: ours. (A reference to it comes across as a point at (0, 0), which never moves.)
        fixed.update(pid for pid, p in pts.items() if p.get("fixed"))
        dimensions = []
        with s.batch(drop=True, label="Constraints from Fusion") as held:
            for a, b in joins:
                s.coincident(a, b)
            for pid in fixed:
                if pid in ids and math.hypot(*pts[pid]["at"]) > 1e-9:
                    s.fix(ids[pid])
            for c in spec.get("constraints", []):
                try:
                    if c["type"] == "coincident" and len(set(mine(r) for r in c["refs"])) == 1:
                        continue    # already joined when it was drawn
                    methods[c["type"]](*[mine(r) for r in c["refs"]])
                except (KeyError, ValueError) as e:
                    dropped.append("%s: %s" % (c["type"], e))
            for k in spec.get("dimensions", []):
                try:
                    refs = [mine(r) for r in k["refs"] if r is not None]
                    value = "%.12g %s" % (k["value"], "deg" if k["type"] == "angle" else "mm")
                    if k.get("driven"):
                        if k["type"] == "distance":
                            s.distance(*refs[:2], orient=k.get("orient", "aligned"), driven=True) if len(refs) > 1 else s.distance(refs[0], driven=True)
                        continue
                    if k["type"] == "distance":
                        if len(refs) > 1:
                            param = s.distance(refs[0], refs[1], value, orient=k.get("orient", "aligned"))
                        else:
                            param = s.distance(refs[0], None, value)
                    elif k["type"] == "angle":
                        param = s.angle(refs[0], refs[1], value)
                    elif k["type"] == "diameter":
                        param = s.diameter(refs[0], value)
                    elif k["type"] == "radius":
                        param = s.radius(refs[0], value)
                    elif k["type"] == "major_radius":
                        param = s.major_radius(refs[0], value)
                    elif k["type"] == "minor_radius":
                        param = s.minor_radius(refs[0], value)
                    else:
                        raise ValueError("a dimension of type " + k["type"])
                    dimensions.append((param, k))
                except (KeyError, ValueError) as e:
                    dropped.append("%s dimension: %s" % (k["type"], e))
        for param, k in dimensions:
            self._bind(held.id(param), k)
        dropped += ["%s: %s" % (x["call"], x["error"]) for x in held.dropped]
        status = s.status()
        detail = {"dof": status["dof"], "curves": len(spec["curves"])}
        if dropped:
            detail["dropped"] = dropped
        return detail

    def extrude(self, item):
        data = item["data"]
        args = {}
        if "face" in data["profiles"][0]:
            args["faces"] = [self._find_face(p["face"]) for p in data["profiles"]]
            sketch = None
        else:
            sketch, points = self._regions(data["profiles"])
            args["profiles"] = points
        side = data["side1"]
        args["op"] = data["op"] if data["op"] != "component" else "new"
        args["direction"] = data["direction"]
        if data["direction"] == "symmetric":
            args["measure"] = "whole" if data.get("whole") else "half"
        if side["kind"] == "all":
            args["extent"] = "all"
            distance = None
            args["flip"] = bool(side.get("flip"))
        else:
            distance = "%.12g mm" % abs(side["value"])
            args["flip"] = side["value"] < 0
        if data["direction"] == "two":
            other = data["side2"]
            if other["kind"] == "all":
                args["extent2"] = "all"
            else:
                args["distance2"] = "%.12g mm" % abs(other["value"])
        if data.get("taper"):
            args["taper"] = "%.12g deg" % data["taper"]["value"]
        if data.get("start_offset"):
            args["start_offset"] = "%.12g mm" % data["start_offset"]["value"]
        name = item["name"]
        before = self._volume() if not item.get("after") else 0.0
        probes = None
        if not item.get("after") and data["direction"] == "one" and sketch is not None and distance is not None and not data.get("start_offset"):
            probes = self._probes(sketch, points, abs(side["value"]))
        self.d.extrude(name, sketch, distance, **args)
        if distance is not None:
            self._feature_param(name, "distance", side)
        if data["direction"] == "two" and data["side2"].get("kind") == "distance":
            self._feature_param(name, "distance2", data["side2"])
        detail = {}
        # Which way Fusion's positive points depends on how the sketch's plane was made; the volume after it says which is right.
        if item.get("after"):
            if not self._volume_ok(item) and data["direction"] != "symmetric":
                self.d.edit(name, flip=not args["flip"])
                detail["flipped"] = True
                if not self._volume_ok(item):
                    self.d.edit(name, flip=args["flip"])
                    del detail["flipped"]
            return detail
        # No volume after it in the export (the marker was never rolled): Fusion's final shape says, where it can.
        if probes is not None:
            way = self._side_from_final(probes, data["op"])
            if way:
                self.d.edit(name, toward=way[1])
                detail["side"] = "%s, from Fusion's final model" % way[0]
        if data["op"] == "cut" and data["direction"] != "symmetric" and abs(self._volume() - before) <= 1e-9 * max(before, 1.0):
            # A cut that removed nothing went the wrong way (Fusion's model isn't one with a cut into air).
            self.d.edit(name, flip=not self.d._feature(name)["data"].get("flip", False))
            if abs(self._volume() - before) > 1e-9 * max(before, 1.0):
                detail["flipped"] = "the cut removed nothing the other way"
            else:
                self.d.edit(name, flip=not self.d._feature(name)["data"].get("flip", False))
        return detail

    def _volume(self):
        return sum(b["volume"] for b in self.d.bodies if b.get("volume"))

    def _final(self):
        """Fusion's final model (the export's final STEP) in a design of its own, its solid bodies' ids: once, None if none."""
        if self._final_shape is None:
            self._final_shape = False
            step = (self.data.get("final") or {}).get("step")
            path = os.path.join(self.folder, step) if step else None
            if path and os.path.exists(path):
                ref = Design("Fusion's final model", show=False)
                ref.import_file(path, name="Fusion")
                solids = [b["id"] for b in ref.bodies if b.get("kind", "solid") == "solid"]
                if solids:
                    self._final_shape = (ref, solids)
        return self._final_shape or None

    @staticmethod
    def _inside_any(design, bodies, points):
        import numpy as np
        inside = np.zeros(len(points), bool)
        for b in bodies:
            inside |= design.inside(b, points, tol=1e-6, boundary=False)
        return inside

    def _probes(self, sketch, points, distance):
        """Points a quarter, a half and three quarters of the distance either side of the sketch's plane over each region (+n,
        -n alternately), with which of them our model has material at before the extrude; None without Fusion's final model."""
        if not self._final():
            return None
        import numpy as np
        n = np.asarray(sketch.frame["normal"], float)
        probes = []
        for at in points:
            p0 = np.asarray(sketch.to_world(tuple(at)), float)
            for k in (0.25, 0.5, 0.75):
                probes += [p0 + n * distance * k, p0 - n * distance * k]
        probes = np.asarray(probes)
        ours = [b["id"] for b in self.d.bodies if b.get("kind", "solid") == "solid"]
        return {"n": n, "points": probes, "before": self._inside_any(self.d, ours, probes)}

    def _side_from_final(self, probes, op):
        """Which way a one-sided extrude goes, from Fusion's final model (d.inside): the side whose probes it changes there, air
        before and material in Fusion's model (a join, a new body), or material before and air in Fusion's (a cut). ("+n" | "-n",
        the direction), or None if it can't tell (both sides alike: a later feature took it away, say)."""
        ref, solids = self._final()
        final = self._inside_any(ref, solids, probes["points"])
        before = probes["before"]
        changed = (final & ~before) if op != "cut" else (before & ~final)
        plus, minus = int(changed[0::2].sum()), int(changed[1::2].sum())
        if plus == minus:
            return None
        n = probes["n"]
        return ("+n", tuple(float(v) for v in n)) if plus > minus else ("-n", tuple(float(-v) for v in n))

    def _volume_ok(self, item):
        want = item.get("after")
        if not want:
            return True
        return abs(sum(b["volume"] for b in self.d.bodies if b.get("volume")) - sum(b["volume"] for b in want)) <= 0.005 * max(sum(b["volume"] for b in want), 1e-3)

    def revolve(self, item):
        data = item["data"]
        sketch, points = self._regions(data["profiles"])
        angle = None if data["angle"] is None else "%.12g deg" % abs(data["angle"]["value"])
        self.d.revolve(item["name"], sketch, self._axis(data["axis"]), angle=angle, op=data["op"] if data["op"] != "component" else "new", profiles=points)
        if data["angle"] is not None:
            self._feature_param(item["name"], "angle", data["angle"])
        return {}

    def fillet(self, item):
        sets = item["data"]["sets"]
        if len(sets) == 1:
            s = sets[0]
            self.d.fillet(item["name"], [self._find_edge(e) for e in s["edges"]], "%.12g mm" % s["value"])
            self._feature_param(item["name"], "radius", s)
            return {}
        for i, s in enumerate(sets):
            name = "%s %d" % (item["name"], i + 1)
            self.d.fillet(name, [self._find_edge(e) for e in s["edges"]], "%.12g mm" % s["value"])
            self._feature_param(name, "radius", s)
        return {"split into": len(sets)}

    def chamfer(self, item):
        sets = item["data"]["sets"]
        for i, s in enumerate(sets):
            name = item["name"] if len(sets) == 1 else "%s %d" % (item["name"], i + 1)
            args = {}
            if s.get("distance2"):
                args = {"type": "two_distances", "distance2": "%.12g mm" % s["distance2"]["value"]}
            self.d.chamfer(name, [self._find_edge(e) for e in s["edges"]], "%.12g mm" % s["value"], **args)
            self._feature_param(name, "distance", s)
        return {"split into": len(sets)} if len(sets) > 1 else {}

    def shell(self, item):
        data = item["data"]
        faces = [self._find_face(f) for f in data["faces"]]
        args = {"bodies": data["bodies"]} if data["bodies"] and not faces else {"faces": faces}
        self.d.shell(item["name"], thickness="%.12g mm" % data["thickness"]["value"], direction=data["direction"], **args)
        self._feature_param(item["name"], "thickness", data["thickness"])
        return {}

    def combine(self, item):
        data = item["data"]
        self.d.combine(item["name"], data["target"], data["tools"], op=data["op"], keep_tools=data["keep_tools"])
        return {}

    def plane(self, item):
        data = item["data"]
        if data["how"] == "offset":
            base = self._find_face(data["face"]) if "face" in data else self._plane_name(data["base"])
            self.d.plane(item["name"], base=base, offset="%.12g mm" % data["offset"]["value"])
            self._feature_param(item["name"], "offset", data["offset"])
            return {}
        self.d.plane(item["name"], type="three_points", points=_three_points(data))
        return {"fixed": "it stays where it is; what made it isn't carried across"}

    @staticmethod
    def _plane_name(name):
        return {"XY Plane": "XY", "XZ Plane": "XZ", "YZ Plane": "YZ"}.get(name, name)

    def _direction(self, spec):
        axis = self._axis(spec)
        return axis

    def rectangular_pattern(self, item):
        data = item["data"]
        args = {}
        if data.get("count2"):
            args = {"direction2": self._direction(data["direction2"]), "count2": data["count2"], "spacing2": "%.12g mm" % data["spacing2"]["value"]}
        if data["features"]:
            args["features"] = data["features"]
        else:
            args["bodies"] = data["bodies"]
        self.d.rectangular_pattern(item["name"], self._direction(data["direction"]), data["count"], "%.12g mm" % data["spacing"]["value"], **args)
        self._feature_param(item["name"], "spacing", data["spacing"])
        return {}

    def circular_pattern(self, item):
        data = item["data"]
        args = {"features": data["features"]} if data["features"] else {"bodies": data["bodies"]}
        if data.get("symmetric"):
            args["symmetric"] = True   # (the Quantity in all, as here)
        self.d.circular_pattern(item["name"], self._axis(data["axis"]), data["count"], angle="%.12g deg" % data["angle"]["value"], **args)
        return {}

    def mirror(self, item):
        data = item["data"]
        plane = data["plane"]
        plane = self._find_face(plane["face"]) if isinstance(plane, dict) else self._plane_name(plane)
        args = {"features": data["features"]} if data["features"] else {"bodies": data["bodies"]}
        self.d.mirror(item["name"], plane, **args)
        return {}

    def hole(self, item):
        data = item["data"]
        args = {"diameter": "%.12g mm" % data["diameter"]["value"]}
        if data["extent"]["kind"] == "all":
            args["extent"] = "all"
        else:
            args["depth"] = "%.12g mm" % abs(data["extent"]["value"])
        at = data["positions"]
        faces = [f for f in self.d.faces() if f.get("type") == "plane" and abs(_plane_distance(f, at[0])) < 1e-3]
        if not faces:
            raise ValueError("no flat face under the hole at %s" % (at[0],))
        self.d.hole(item["name"], face=faces[0], at=[tuple(p) for p in at], **args)
        self._feature_param(item["name"], "diameter", data["diameter"])
        return {}

    def _design_file(self, o):
        """The CleanCAD file standing for a referenced Fusion design (load's designs=), or None."""
        given = self.designs
        if not given or (o.get("referenced") is False):
            return None
        if callable(given):
            return given(o)
        for key in ((o.get("source") or {}).get("name"), o.get("component")):
            if key and key in given:
                return given[key]
        return None

    def component(self, item):
        o = item["occurrence"]
        transform = self._world_of(o)
        source = self._design_file(o)
        if source:
            # Another design, inserted: an assembly flexible, so what's inside it is this design's own (its occurrences have paths
            # here, and joints reach them); a part as one snapshot.
            flexible = str(source).lower().endswith(".cca")
            q = self.d.insert_design(source, transform=transform, name=o["name"], grounded=o.get("grounded", False), flexible=flexible)
            self.occurrences[o["name"]] = q
            self._tree_cache = None
            return {"inserted": os.path.basename(str(source)) + (" (flexible)" if flexible else "")}
        if o["component"] in self.components:
            q = self.d.occurrence(self.components[o["component"]], transform=transform, name=o["name"], grounded=o.get("grounded", False))
        else:
            q = self.d.component(o["component"], transform=transform, activate=False)
            self.components[o["component"]] = q
        self.occurrences[o["name"]] = q
        self._tree_cache = None
        return {}

    def _world_of(self, o):
        """Where an occurrence is: the export's list of every occurrence has the placement read from its own document where the
        exporter could (a referenced sub-assembly's transform2 can be stale); else the timeline row's."""
        for row in self.data.get("occurrences", []):
            if row.get("path") == o.get("path", o["name"]) and row.get("transform"):
                return row["transform"]
        return o["transform"]

    def _tree(self):
        """{our parent occurrence path: {occurrence name: our path}}, from the design's occurrences (all, nested included)."""
        if self._tree_cache is None:
            tree = {}
            for o in self.d.occurrences:
                tree.setdefault(o.get("parent") or "", {})[o["name"]] = o["path"]
            self._tree_cache = tree
        return self._tree_cache

    def _path(self, fusion_path):
        'CleanCAD  path.'
        if not fusion_path:
            return "", None
        steps = fusion_path.split("+")
        top = self.occurrences.get(steps[0])
        if top is None:
            raise ValueError("%s: %s wasn't carried across" % (fusion_path, steps[0]))
        here = str(top)
        tree = self._tree()
        for i, name in enumerate(steps[1:]):
            inside = tree.get(here, {})
            child = inside.get(name)
            if child is None:
                if not inside:
                    return here, "%s: on %s, which holds it as one" % (fusion_path, "+".join(steps[:i + 1]))
                raise ValueError("%s: no %s in %s here" % (fusion_path, name, "+".join(steps[:i + 1])))
            here = child
        return here, None

    def joint(self, item):
        j = item["joint"]
        if "joint_type" not in j:
            raise ValueError("the exporter couldn't read it: %s" % j.get("why", "no type"))
        (a, note_a), (b, note_b) = self._path(j.get("a")), self._path(j.get("b"))
        if a == b:
            raise ValueError("both sides are %s here (one insert holds them both)" % (a or "the root"))
        origin = j.get("origin")
        on = "a" if a or not b else "b"
        if origin is None:
            if j["joint_type"] != "rigid":
                raise ValueError("a %s joint with no geometry" % j["joint_type"])
            # (An as-built rigid joint has none: anywhere holds them.)
            origin = {"point": [0.0, 0.0, 0.0], "z": [0.0, 0.0, 1.0], "x": [1.0, 0.0, 0.0]}
        # (A numeric origin is in the joint's component's coordinates: the root's, the world, as Fusion gives it.)
        point, z, x = origin["point"], origin["z"], origin["x"]
        self.d.as_built_joint(item["name"], j["joint_type"], a, b, on=on, origin=self.d.origin(point=point, z=z, x=x))
        detail = {"as built": "at its pose in Fusion"}
        notes = [n for n in (note_a, note_b) if n]
        if notes:
            detail["held"] = notes
        return detail

    def rigid_group(self, item):
        paths, notes = [], []
        for p in item["rigid_group"]["occurrences"]:
            ours, note = self._path(p)
            if note:
                notes.append(note)
            if ours not in paths:
                paths.append(ours)
        if len(paths) < 2:
            return {"skipped": "all of it is one insert here"}
        self.d.rigid_group(item["name"], paths)
        return {"held": notes} if notes else {}

    def unread(self, item):
        """A row the exporter couldn't read that makes no geometry (a captured position, a motion link, a joint origin): left out."""
        return {"skipped": item.get("why") or "the exporter couldn't read it"}

    def snapshot(self, item):
        """What couldn't come across parametrically: everything so far gives way to Fusion's model at this point."""
        path = os.path.join(self.folder, item["step"])
        old = [b["id"] for b in self.d.bodies]
        if old:
            self.d.remove(item["name"] + " (replaces what's before)", old)
        self.d.import_file(path, name=item["name"])
        return {"why": item.get("why", "")}

    def activate_for(self, item):
        component = item.get("component")
        path = self.components.get(component)
        self.d.activate(path) if path else self.d.activate()

    # ---- All of it

    def run(self):
        d = self.d
        if self.data.get("direct") or not self.data["timeline"]:
            final = self.data.get("final", {})
            if final.get("step"):
                d.import_file(os.path.join(self.folder, final["step"]), name=self.data.get("name") or "Imported")
            self.rows.append({"name": "(a direct design: no timeline)", "type": "snapshot", "status": "snapshot"})
        for p in self.data.get("parameters", []):
            try:
                d.param(p["name"], p["expression"], p.get("comment", ""), unit=_unit_kind(p.get("unit", "")))
                if p.get("favorite"):
                    d.favorite_param(p["name"])
            except OpError as e:
                self.rows.append({"name": p["name"], "type": "parameter", "status": "failed", "detail": str(e)})
        for item in self.data["timeline"]:
            kind = item.get("type")
            row = {"name": item["name"], "type": kind, "fusion_type": item.get("fusion_type"), "status": "rebuilt"}
            self.rows.append(row)
            if kind == "suppressed":
                row["status"] = "skipped"
                continue
            handler = getattr(self, kind, None) if kind else None
            if handler is None:
                row["status"] = "failed"
                row["detail"] = "nothing here reads a %s" % kind
                continue
            try:
                self.activate_for(item)
                detail = handler(item)
                if detail:
                    row["detail"] = detail
                    if isinstance(detail, dict) and "skipped" in detail:
                        row["status"] = "skipped"
                if kind == "snapshot":
                    row["status"] = "snapshot"
                errors = d.errors
                if item["name"] in errors:
                    row["status"] = "failed"
                    row["detail"] = errors[item["name"]]
                    if d._doc.can_undo:
                        d.undo()
            except (OpError, ValueError, KeyError) as e:
                row["status"] = "failed"
                row["detail"] = "%s: %s" % (type(e).__name__, e)
        d.activate()
        self.parameters()
        return self.check()

    def parameters(self):
        """Dimensions take Fusion's names and expressions, by way of names nothing else has, so no two collide on the way.

        Fusion keeps a reversed side in its distance's sign ("-5.00 mm"); here the side is the feature's own (its flip) and the
        dimension holds the size. So where Fusion's value is negative and ours isn't, the expression comes across as its size: a
        plain number without its sign, anything else as abs(...). (Given as it was, the negative flipped the extrude back: every
        reversed cut of Rear Pulley cut air, +15 % volume.)"""
        renamed = []
        values = self.d.params
        for binding in self.bindings:
            ours, theirs, expression = binding[:3]
            value = binding[3] if len(binding) > 3 else None
            mine = values.get(ours)
            if expression and isinstance(value, (int, float)) and value < 0 and (mine is None or mine >= 0):
                expression = _magnitude(expression)
            temp = "fusion__" + theirs
            try:
                self.d.rename_param(ours, temp)
                renamed.append((temp, theirs, expression))
            except OpError:
                pass
        for temp, theirs, expression in renamed:
            try:
                self.d.rename_param(temp, theirs)
            except OpError:
                self.rows.append({"name": theirs, "type": "parameter", "status": "kept under another name", "detail": temp})
                continue
        for temp, theirs, expression in renamed:
            if expression:
                try:
                    self.d.set(**{theirs: expression})
                except (OpError, ValueError):
                    self.rows.append({"name": theirs, "type": "parameter", "status": "value only", "detail": expression})

    def check(self):
        d = self.d
        want = self.data.get("final", {}).get("bodies", [])
        got = sum(b["volume"] for b in d.bodies if b.get("volume"))
        expected = sum(b["volume"] for b in want)
        counts = {}
        for r in self.rows:
            counts[r["status"]] = counts.get(r["status"], 0) + 1
        steps = self.steps()
        return {"items": self.rows, "counts": counts, "volume": {"fusion": expected, "here": got, "ok": abs(got - expected) <= 0.005 * max(expected, 1e-3)}, "errors": d.errors,
                "steps": steps["steps"], "first_divergence": steps["first_divergence"], "step_table": steps}

    def steps(self):
        """Step by step: the volume after each item in Fusion (the exporter's, its marker rolled to it) against ours after the feature of that
        name (d.compare_volumes). An item that failed here counts as diverging (it isn't in our timeline); one that made no feature (an
        occurrence, a joint) is left out."""
        names = {f[0] for f in self.d.timeline()}
        status = {r["name"]: r["status"] for r in self.rows}
        expected = []
        for item in self.data.get("timeline", []):
            if "volume" not in item and "after" not in item:
                continue
            if item["name"] not in names and status.get(item["name"]) != "failed":
                continue
            v = item.get("volume")
            expected.append((item["name"], v if v is not None else sum(b["volume"] for b in item["after"])))
        return self.d.compare_volumes(expected)


_PLAIN_NEGATIVE = re.compile(r"^\s*-\s*([0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*([A-Za-z]*)\s*$")


def _magnitude(expression):
    """Fusion's expression for a value whose sign is kept elsewhere: "-5.00 mm" -> "5.00 mm"; anything else -> "abs(...)"."""
    m = _PLAIN_NEGATIVE.match(expression)
    if m:
        return (m.group(1) + " " + m.group(2)).strip()
    return "abs(%s)" % expression


def _plane_distance(face, point):
    n = face["dir"]
    return sum((p - c) * k for p, c, k in zip(point, face["c"], n))


def _three_points(data):
    o, n, x = data["origin"], data["normal"], data["x"]
    y = (n[1] * x[2] - n[2] * x[1], n[2] * x[0] - n[0] * x[2], n[0] * x[1] - n[1] * x[0])
    return [tuple(o), tuple(a + b * 10 for a, b in zip(o, x)), tuple(a + b * 10 for a, b in zip(o, y))]


def import_folder(folder):
    """What Utilities > Import from Fusion runs: the export in that folder, or if there's none, one fetched from Fusion through the add-in; rebuilt, and how it went said in the status
    bar and the Agent Activity panel. Returns (design, report), or None if it couldn't."""
    from . import app
    try:
        if not os.path.exists(os.path.join(str(folder), "export.json")):
            pull(folder)
        d, report = load(folder)
    except (OSError, ValueError, ConnectionError, RuntimeError) as e:
        app.status("Import from Fusion: %s" % e)
        return None
    said = ", ".join("%d %s" % (n, s) for s, n in sorted(report["counts"].items()))
    if not report["volume"]["ok"]:
        said += "; the volume is %.1f here, %.1f in Fusion" % (report["volume"]["here"], report["volume"]["fusion"])
    app.status("Imported from Fusion: " + said)
    app.note("Imported from Fusion: " + said)
    for row in report["items"]:
        if row["status"] not in ("rebuilt", "skipped"):
            app.note("%s (%s): %s %s" % (row["name"], row.get("fusion_type") or row["type"], row["status"], row.get("detail", "")))
    return d, report


def load(folder, name=None, designs=None):
    """Rebuilds what the exporter wrote to `folder` (or the export.json given) as a new design. Returns (design, report): report["items"] has each
    timeline item's name, type and status ("rebuilt", "snapshot": it came across as a STEP file, "skipped": it was suppressed, "failed"), report["counts"] the
    totals, and report["volume"] the whole design's against Fusion's. report["steps"]: step by step, the volume after each item there against here
    ([{"feature", "expected", "got", "diff", "ok"}], d.compare_volumes), report["first_divergence"] the first that's off (None: none),
    report["step_table"] the same printed as a table.
    designs: the CleanCAD files for the designs an assembly references ({Fusion's document or component name: path}, or a function of
    the occurrence's row giving a path or None): each such occurrence is inserted (a .cca flexible, so its own occurrences are this design's and
    Fusion's joints into them, "Sub:1+Part:2", reach them; a .ccd as one). Joints come across as built (as_built_joint, where Fusion has them),
    rigid groups as rigid groups; a joint to a part inside an insert held as one goes to that insert."""
    path = str(folder)
    if os.path.isdir(path):
        path = os.path.join(path, "export.json")
    with open(path, encoding="utf-8") as f:
        data = json.load(f)
    if data.get("format") != FORMAT:
        raise ValueError("%s isn't an export from Fusion's exporter" % path)
    if data.get("version", 0) > 1:
        raise ValueError("%s is from a newer exporter (version %s)" % (path, data.get("version")))
    importer = _Importer(data, os.path.dirname(path), name, designs)
    report = importer.run()
    return importer.d, report

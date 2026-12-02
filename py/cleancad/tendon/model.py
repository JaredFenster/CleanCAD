"""Saved tendon routes using CleanCAD's journaled design.extra operation."""
import copy
import csv
import json
import math
from pathlib import Path
import uuid

from .geometry import solve, positive, vector, unit
from .materials import material as get_material

KEY = "cleancad.tendon"


def _state(design):
    value = json.loads(design._doc.tendon_state_json())
    value.pop("features", None)
    if value.get("version") != 1:
        raise ValueError("unsupported tendon data version: %r" % value.get("version"))
    return value


def _features(design):
    return json.loads(design._doc.tendon_state_json())["features"]


def _save(design, state, label):
    # Check JSON before opening an undo step (also rejects NaN / infinity).
    json.dumps(state, allow_nan=False)
    features = {f["data"]["route"]["id"]: f for f in _features(design)}
    with design.transaction(label):
        for row in state["tendons"]:
            old = features.pop(row["id"], None)
            if old is None:
                if design.active_component:
                    raise ValueError("activate the root component before creating a tendon")
                result = design.feature("tendon", "Tendon " + row["name"], route=row)
                if result.status == "error":
                    raise ValueError(row["name"] + ": " + "; ".join(result.messages))
            elif old["data"]["route"] != row:
                result = design.edit(old["id"], route=row)
                if result.status == "error":
                    raise ValueError("; ".join(result.messages))
        for f in features.values():
            design.delete(f["id"])
        metadata = {k: v for k, v in state.items() if k != "tendons"}
        design._op("design.extra", key=KEY, value=metadata, label=label)
        tendon_features = _features(design)
        if tendon_features:
            folders = design.folders
            roots = [f for f in folders if f["name"] == "Tendons" and f["kind"] == "bodies" and not f.get("parent")]
            root = roots[0]["id"] if roots else design.folder("bodies", "Tendons")
            for group in {f["data"]["route"].get("group") for f in tendon_features}:
                matches = [f for f in folders if (f["id"] == root if group is None else f["name"] == group and f.get("parent") == root)]
                folder = matches[0]["id"] if matches else design.folder("bodies", group, parent=root) if group is not None else root
                existing = set(matches[0]["items"]) if matches else set()
                missing = [f["id"] + ".b0" for f in tendon_features if f["data"]["route"].get("group") == group and "body:" + f["id"] + ".b0" not in existing]
                if missing:
                    design.move_to_folder(missing, folder)


def _attachment(occurrence):
    return {"occurrence": str(occurrence)} if occurrence is not None else {}


def anchor(point=(0, 0, 0), *, occurrence=None, kind="crimp", allowance=0, name="Anchor"):
    return dict(kind="anchor", point=vector(point).tolist(), termination=kind, name=str(name),
                allowance=positive(allowance, "termination allowance (mm)", zero=True), **_attachment(occurrence))


def free(point, *, occurrence=None, name="Free point"):
    return dict(kind="free", point=vector(point).tolist(), name=str(name), **_attachment(occurrence))


def eyelet(point, *, occurrence=None, name="Eyelet"):
    return dict(free(point, occurrence=occurrence, name=name), kind="eyelet")


def wrap(center, radius, *, axis=(0, 0, 1), side="ccw", groove=1, occurrence=None,
         kind="pulley", counterface="POM", name="Guide", contact_body=None):
    """A circular guide; radius is the tendon centreline radius in mm.

    Use surface radius + half tendon diameter when measuring a bearing/post.
    Groove is a one-based label; center locates that groove's plane explicitly.
    """
    if kind not in ("pulley", "roller", "bearing", "post"):
        raise ValueError("wrap kind: pulley, roller, bearing or post")
    if int(groove) != groove or groove < 1:
        raise ValueError("groove must be a positive integer")
    if side not in ("cw", "ccw"):
        raise ValueError("side must be cw or ccw, viewed from the positive axis")
    return dict(kind=kind, center=vector(center).tolist(), radius=positive(radius, "centreline radius (mm)"),
                axis=unit(axis).tolist(), side=side, groove=int(groove), counterface=counterface,
                name=str(name), **({"contact_body": str(contact_body)} if contact_body is not None else {}), **_attachment(occurrence))


def capstan(center, radius, turns, *, pitch=0, start_angle=0, axis=(0, 0, 1), x=(1, 0, 0),
            side="ccw", occurrence=None, zone="bottom", counterface="aluminium", name="Capstan", contact_body=None):
    e = wrap(center, radius, axis=axis, side=side, occurrence=occurrence, counterface=counterface, name=name, contact_body=contact_body)
    return dict(e, kind="capstan", turns=positive(turns, "turns"), pitch=float(pitch),
                start_angle=float(start_angle), x=unit(x).tolist(), zone=zone)


def all_tendons(design):
    return [Tendon(design, row["id"]) for row in _state(design)["tendons"]]


def get(design, name):
    for row in _state(design)["tendons"]:
        if name in (row["id"], row["name"]):
            return Tendon(design, row["id"])
    raise KeyError("no tendon %r" % name)


def create(design, name, *, path, material="Dyneema 0.8", group=None, color="#e27a30", closed=False, visible=True):
    state = _state(design)
    if not str(name).strip() or any(t["name"] == name for t in state["tendons"]):
        raise ValueError("tendon name must be nonempty and unique")
    row = dict(id=str(uuid.uuid4()), name=str(name), path=copy.deepcopy(list(path)),
               material=get_material(material).to_dict(), group=group, color=color, closed=bool(closed), visible=visible)
    _validate(design, row)
    state["tendons"].append(row)
    if group is not None:
        state["groups"].setdefault(str(group), {"color": color, "visible": True})
    _save(design, state, "New tendon " + name)
    return Tendon(design, row["id"])


def transforms(design):
    return {o["path"]: o["transform"] for o in design.occurrences}


def _validate(design, row):
    get_material(row["material"])
    if row.get("group") is not None and (not isinstance(row["group"], str) or not row["group"].strip()):
        raise ValueError("group must be a nonempty name or None")
    if not isinstance(row["visible"], bool):
        raise ValueError("visible must be True or False")
    color = row["color"]
    if not isinstance(color, str) or len(color) != 7 or not color.startswith("#"):
        raise ValueError("colour must be #rrggbb")
    int(color[1:], 16)
    solve(row["path"], transforms(design), row["closed"])


class Tendon:
    """A handle by saved ID. Reads observe undo, redo and current joint transforms."""

    def __init__(self, design, id):
        self.design, self.id = design, id

    @property
    def data(self):
        for row in _state(self.design)["tendons"]:
            if row["id"] == self.id:
                return row
        raise KeyError("tendon was deleted or undone: " + self.id)

    @property
    def name(self):
        return self.data["name"]

    @property
    def material(self):
        return get_material(self.data["material"])

    def solve(self, poses=None):
        row = self.data
        return solve(row["path"], transforms(self.design) if poses is None else poses, row["closed"])

    def length(self):
        """Analytic centreline length, mm, at the assembly's current pose."""
        return self.solve().length

    def wraps(self):
        return [{k: v for k, v in c.items() if k != "segment"} for c in self.solve().contacts]

    def edit(self, **changes):
        if set(changes) - {"name", "path", "material", "group", "color", "closed", "visible"}:
            raise ValueError("unknown tendon field")
        state = _state(self.design)
        row = next(r for r in state["tendons"] if r["id"] == self.id)
        if "material" in changes:
            changes["material"] = get_material(changes["material"]).to_dict()
        row.update(copy.deepcopy(changes))
        if not row["name"].strip() or any(r["name"] == row["name"] and r["id"] != self.id for r in state["tendons"]):
            raise ValueError("tendon name must be nonempty and unique")
        _validate(self.design, row)
        if row["group"] is not None:
            state["groups"].setdefault(row["group"], {"color": row["color"], "visible": True})
        _save(self.design, state, "Edit tendon " + row["name"])
        return self

    def delete(self):
        state = _state(self.design)
        state["tendons"] = [r for r in state["tendons"] if r["id"] != self.id]
        state["pairs"] = [p for p in state["pairs"] if self.id not in (p["a"], p["b"])]
        _save(self.design, state, "Delete tendon " + self.name)

    def clearance(self, margin=1.5, **options):
        from .analysis import clearance
        return clearance(self.design, tendons=[self.id], margin=margin, **options)

    def __repr__(self):
        return "<Tendon %s: %.3f mm>" % (self.name, self.length())


def group(design, name, *, color=None, visible=None):
    state = _state(design)
    row = state["groups"].setdefault(name, {})
    for key, value in (("color", color), ("visible", visible)):
        if value is not None:
            row[key] = value
            for t in state["tendons"]:
                if t["group"] == name:
                    t[key] = value
                    _validate(design, t)
    _save(design, state, "Tendon group " + name)


def pair(design, name, a, b, pretension=5):
    a, b = get(design, getattr(a, "id", a)), get(design, getattr(b, "id", b))
    if a.id == b.id:
        raise ValueError("an antagonist pair needs two different tendons")
    state = _state(design)
    row = dict(name=name, a=a.id, b=b.id, pretension=positive(pretension, "pretension (N)", zero=True),
               reference_mm={a.id: a.length(), b.id: b.length()})
    state["pairs"] = [p for p in state["pairs"] if p["name"] != name] + [row]
    _save(design, state, "Antagonist pair " + name)
    return row


def import_routes(design, source, *, material="Dyneema 0.8"):
    """Import {'routes': [{'name', 'path' or 'points', ...}]} or {name: points}.

    Polyline import preserves each vertex and its length. Interior vertices are
    free points, not inferred pulleys; assign physical contacts before statics.
    """
    if isinstance(source, (str, Path)):
        with open(source, encoding="utf-8") as stream:
            if Path(source).suffix.lower() == ".csv":
                routes = {}
                metadata = {}
                for row in csv.DictReader(stream):
                    name = row["tendon"]
                    saved = json.loads(row.get("route_json") or "{}")
                    if name in metadata and metadata[name] != saved:
                        raise ValueError("inconsistent CSV metadata for " + name)
                    metadata[name] = saved
                    if row.get("element_json"):
                        element = json.loads(row["element_json"])
                    else:
                        element = free([float(row[k]) for k in ("x_mm", "y_mm", "z_mm")])
                    routes.setdefault(name, []).append((int(row["order"]), element))
                source = {"routes": [dict(metadata[name], name=name, path=[e for _, e in sorted(elements, key=lambda p: p[0])]) for name, elements in routes.items()]}
            else:
                source = json.load(stream)
    if isinstance(source, dict):
        rows = source.get("routes", source.get("tendons", source))
        if isinstance(rows, dict):
            rows = [dict(name=k, points=v) for k, v in rows.items()]
    else:
        rows = source
    made = []
    with design.transaction("Import tendon routes"):
        for row in rows:
            path = row.get("path")
            if path is None:
                points = row.get("points", row.get("pts"))
                if points is None:
                    raise ValueError("a route needs path, points or pts")
                # Unknown terminations stay unknown; pre-build checks flag them.
                path = [free(p) for p in points]
            made.append(create(design, row["name"], path=path, material=row.get("material", material),
                               group=row.get("group"), color=row.get("color", "#e27a30"), closed=row.get("closed", False),
                               visible=row.get("visible", True)))
    return made


def export_routes(design, path):
    rows = [{k: v for k, v in t.data.items() if k != "id"} for t in all_tendons(design)]
    if Path(path).suffix.lower() == ".csv":
        with open(path, "w", encoding="utf-8", newline="") as stream:
            writer = csv.DictWriter(stream, fieldnames=["tendon", "order", "element_json", "route_json"])
            writer.writeheader()
            for row in rows:
                for i, element in enumerate(row["path"]):
                    writer.writerow(dict(tendon=row["name"], order=i + 1, element_json=json.dumps(element),
                                         route_json=json.dumps({k:v for k,v in row.items() if k not in ("name", "path")})))
        return str(path)
    Path(path).write_text(json.dumps({"version": 1, "units": "mm, deg", "routes": rows}, indent=2), encoding="utf-8")
    return str(path)

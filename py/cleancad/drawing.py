"""Drawings (d.drawing): sheets of views worked out from the model, so they follow it. The schema is in core/doc/include/cc/doc/Sheet.h.

    dr = d.drawing("Sheet1", size="A3")
    front = dr.view("front")
    right = dr.projected(front, "right")
    dr.section(front, ((-50, 0), (50, 0)), label="A")
    dr.dimension(front, d.edges().parallel("X").first)
    dr.overall(front)
    dr.title(title="Bracket", number="B-100", author="Example Author")
    dr.export("bracket.pdf")
"""
import json
import os


class Drawing:
    """A sheet in a design. Every change is an op on the document: undoable, journaled, saved with it."""

    def __init__(self, design, id):
        self.design = design
        self.id = id

    def __repr__(self):
        return "<Drawing %s: %s>" % (self.id, self.name)

    # ---- Its data
    def _row(self):
        for s in self.design._definition().get("drawings", []):
            if s["id"] == self.id:
                return s
        raise KeyError("no drawing %r" % self.id)

    @property
    def name(self):
        return self._row()["name"]

    @property
    def data(self):
        return self._row()["data"]

    def _set(self, data, label=None):
        args = {"drawing": self.id, "data": data}
        if label:
            args["label"] = label
        self.design._op("drawing.set", **args)

    def _change(self, key, item, label):
        data = self.data
        data.setdefault(key, []).append(item)
        self._set(data, label)
        return len(data[key]) - 1

    def _new_view(self, data, spec, at, scale, **options):
        n = data.get("counter", 0) + 1
        data["counter"] = n
        spec["id"] = "v%d" % n
        if at is not None:
            spec["at"] = [float(at[0]), float(at[1])]
        if scale is not None:
            spec["scale"] = float(scale)
        for k, v in options.items():
            if v is not None:
                spec[k] = v
        data.setdefault("views", []).append(spec)
        self._set(data, "Add view")
        return spec["id"]

    def set(self, **fields):
        """The sheet's own settings: size, orientation, scale, projection."""
        data = self.data
        data.update({k: v for k, v in fields.items()})
        self._set(data, "Change drawing")

    def title(self, **fields):
        """The title block: title, number, author, date, revision, company, material."""
        data = self.data
        data.setdefault("title", {}).update({k: str(v) for k, v in fields.items()})
        self._set(data, "Change title block")

    def rename(self, name):
        self.design._op("drawing.rename", drawing=self.id, name=name)

    def delete(self):
        self.design._op("drawing.delete", drawing=self.id)

    # ---- Views: each returns its id
    def view(self, direction="front", at=None, scale=None, bodies=None, hidden=None, tangent=None, center_marks=None):
        """A base view. direction: front, back, left, right, top, bottom, iso, or {"view": (x, y, z), "up": (x, y, z)}."""
        if isinstance(direction, dict):
            direction = {"view": [float(v) for v in direction["view"]], "up": [float(v) for v in direction.get("up", (0, 0, 1))]}
        ids = None if bodies is None else [self.design.body(b if isinstance(b, str) else b["id"])["id"] for b in bodies]
        return self._new_view(self.data, {"type": "base", "direction": direction}, at, scale, bodies=ids, hidden=hidden, tangent=tangent, center_marks=center_marks)

    def projected(self, parent, side="right", at=None, scale=None, hidden=None, tangent=None, center_marks=None):
        """A view projected from another, placed to its right, left, top or bottom, in line with it."""
        return self._new_view(self.data, {"type": "projected", "parent": parent, "side": side}, at, scale, hidden=hidden, tangent=tangent, center_marks=center_marks)

    def section(self, parent, line, label=None, flip=False, at=None, scale=None):
        """A section along a line in the parent view: ((u, v), (u, v)) in model mm, where dr.bounds(parent) says the view is. Looks at what's left of the cut."""
        data = self.data
        if label is None:
            used = [v.get("label") for v in data.get("views", []) if v.get("label")]
            label = next(c for c in "ABCDEFGHJKLMNPRSTUVWYZ" if c not in used)
        spec = {"type": "section", "parent": parent, "line": [[float(x) for x in p] for p in line], "label": label, "flip": bool(flip)}
        return self._new_view(data, spec, at, scale)

    def detail(self, parent, center, radius, label=None, at=None, scale=None):
        """A circle of the parent view, larger (by default twice its scale)."""
        data = self.data
        if label is None:
            used = [v.get("label") for v in data.get("views", []) if v.get("label")]
            label = next(c for c in "ABCDEFGHJKLMNPRSTUVWYZ" if c not in used)
        spec = {"type": "detail", "parent": parent, "center": [float(x) for x in center], "radius": float(radius), "label": label}
        return self._new_view(data, spec, at, scale)

    def move_view(self, view, at):
        data = self.data
        for v in data.get("views", []):
            if v["id"] == view:
                v["at"] = [float(at[0]), float(at[1])]
                self._set(data, "Move view")
                return
        raise KeyError("no view %r" % view)

    def delete_view(self, view):
        """A view, the views taken from it, and what's on them."""
        data = self.data
        gone = {view}
        grew = True
        while grew:
            grew = False
            for v in data.get("views", []):
                if v.get("parent") in gone and v["id"] not in gone:
                    gone.add(v["id"])
                    grew = True
        if not any(v["id"] == view for v in data.get("views", [])):
            raise KeyError("no view %r" % view)
        data["views"] = [v for v in data["views"] if v["id"] not in gone]
        data["dimensions"] = [x for x in data.get("dimensions", []) if x.get("view") not in gone]
        data["balloons"] = [x for x in data.get("balloons", []) if x.get("view") not in gone]
        self._set(data, "Delete view")

    # ---- Dimensions, notes
    def _anchor(self, item):
        """A place on a view: an Element (it follows the model), (u, v) in the view, or (x, y, z)."""
        if hasattr(item, "get") and (item.get("body") or item.get("ref")):
            out = {"ref": self.design.ref(item)}
            where = item.get("c") or item.get("point")
            if where is not None:
                out["p"] = [float(v) for v in where]
            return out
        if len(item) == 2:
            return {"uv": [float(v) for v in item]}
        return {"p": [float(v) for v in item]}

    def dimension(self, view, a, b=None, orient="aligned", offset=10.0, text=None, decimals=None, tolerance=None, kind=None, angle=None, vertex=None, through=None):
        """A dimension on a view. a alone: an edge's length, or a circular edge's diameter (kind="radius" for its radius). a, b: between two places, each an Element, (u, v) or
        (x, y, z). With vertex=: the angle at it; kind="angle" with two straight edges and no vertex: the angle where they meet, on the side of through= (a sheet point,
        its distance the arc's radius). orient: aligned, horizontal, vertical. offset: how far off, sheet mm. Returns its index."""
        if kind is None:
            kind = "angle" if vertex is not None else "linear"
            if b is None and hasattr(a, "get") and a.get("type") == "circle":
                kind = "diameter"
        row = {"view": view, "type": kind, "a": self._anchor(a), "offset": float(offset)}
        if b is not None:
            row["b"] = self._anchor(b)
        if vertex is not None:
            row["vertex"] = self._anchor(vertex)
        if kind == "linear":
            row["orient"] = orient
        if text is not None:
            row["text"] = str(text)
        if decimals is not None:
            row["decimals"] = int(decimals)
        if tolerance is not None:
            row["tolerance"] = str(tolerance)
        if angle is not None:
            row["angle"] = float(angle)
        if through is not None:
            row["through"] = [float(through[0]), float(through[1])]
        return self._change("dimensions", row, "Add dimension")

    def overall(self, view, offset=10.0):
        """The view's overall width and height, as dimensions that follow it. Returns their indices."""
        return (self._change("dimensions", {"view": view, "type": "overall", "orient": "horizontal", "offset": float(offset)}, "Add dimension"),
                self._change("dimensions", {"view": view, "type": "overall", "orient": "vertical", "offset": float(offset)}, "Add dimension"))

    def delete_dimension(self, index):
        data = self.data
        del data.get("dimensions", [])[int(index)]
        self._set(data, "Delete dimension")

    def note(self, text, at, height=3.5):
        return self._change("notes", {"text": str(text), "at": [float(at[0]), float(at[1])], "height": float(height)}, "Add note")

    def balloon(self, view, a, at, text=None):
        """A balloon at `at` (sheet mm) with a leader to a. No text: the bill of materials' item number of the part a is on."""
        row = {"view": view, "a": self._anchor(a), "at": [float(at[0]), float(at[1])]}
        if text is not None:
            row["text"] = str(text)
        return self._change("balloons", row, "Add balloon")

    def bom(self, at=None):
        """A bill of materials table (its top left at `at`; by default the sheet's top right)."""
        data = self.data
        data["bom"] = {} if at is None else {"at": [float(at[0]), float(at[1])]}
        self._set(data, "Add bill of materials")

    # ---- What it comes to
    def geometry(self):
        """{"width", "height", "scale", "views": [{"id", "bounds", "scale", "r", "u", "v", "center", "at", "lines"}], "dimensions": [{"index", "value", "text", "type"}],
        "warnings", "strokes", "texts": [{"at", "height", "angle", "text", ...}]}."""
        return json.loads(self.design._doc.drawing_json(self.id))

    def bounds(self, view):
        """Where a view reaches in its own coordinates, what section lines and details are given in: (u0, v0, u1, v1), model mm."""
        for v in self.geometry()["views"]:
            if v["id"] == view:
                x0, y0, x1, y1 = v["bounds"]
                cu, cv = v["center"]
                ax, ay = v["at"]
                s = v["scale"]
                return (cu + (x0 - ax) / s, cv + (y0 - ay) / s, cu + (x1 - ax) / s, cv + (y1 - ay) / s)
        raise KeyError("no view %r" % view)

    @property
    def warnings(self):
        return self.geometry()["warnings"]

    def export(self, path):
        """Writes it out, by extension: .pdf, .dxf, .svg or .png."""
        path = os.fspath(path)
        ext = os.path.splitext(path)[1].lower()
        if ext == ".png":
            with open(path, "wb") as out:
                out.write(self.png())
            return path
        if ext not in (".pdf", ".dxf", ".svg"):
            raise ValueError("a drawing goes out as .pdf, .dxf, .svg or .png, not %r" % ext)
        self.design._doc.drawing_export(self.id, path)
        return path

    def png(self, pixels_per_mm=3.0):
        return self.design._doc.drawing_png(self.id, float(pixels_per_mm))

"""Design and Sketch: the ergonomic layer over the native document's ops."""

import base64
import contextlib
import json
import math
import numbers
import os
import re

from . import _native

OpError = _native.OpError

_LENGTH_UNITS = r"(mm|cm|m|um|micron|in|inch|ft|foot)"
_ANGLE_UNITS = r"(deg|rad)"
_IDENT = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")


def _ex(v):
    """An expression for a value: numbers as written, strings as given."""
    if isinstance(v, bool):
        raise TypeError("expected a number or an expression, got a bool")
    if isinstance(v, numbers.Real):
        f = float(v)
        return str(int(f)) if f == int(f) else repr(f)
    if isinstance(v, str):
        return v.strip()
    raise TypeError("expected a number or an expression, got %r" % (v,))


def _atom(e):
    """e, parenthesised unless it is a plain number or name."""
    if _IDENT.match(e) or re.match(r"^-?[0-9.]+(e-?[0-9]+)?$", e):
        return e
    return "(%s)" % e


def _is_zero(e):
    try:
        return float(e) == 0.0
    except ValueError:
        return False


def _num(e):
    try:
        return float(e)
    except ValueError:
        return None


def _add(a, b, sign="+"):
    """a + b (or a - b) as an expression, folding numbers and zeros."""
    a, b = _ex(a), _ex(b)
    na, nb = _num(a), _num(b)
    if na is not None and nb is not None:
        return _ex(na + nb if sign == "+" else na - nb)
    if _is_zero(b):
        return a
    if _is_zero(a):
        return b if sign == "+" else "-" + _atom(b)
    return "%s %s %s" % (a, sign, _atom(b))


def _half(e):
    e = _ex(e)
    n = _num(e)
    return _ex(n / 2) if n is not None else "%s/2" % _atom(e)


def _pt(p):
    if len(p) != 2:
        raise ValueError("a sketch point is (x, y), got %r" % (p,))
    return [_ex(p[0]), _ex(p[1])]


class SketchItem(str):
    """An id in a sketch (a str, so it can go anywhere an id can), with its parts as attributes:
    a Line has .p0 and .p1, a Circle .center, an Arc .center, .start and .end."""

    kind = "item"

    def __new__(cls, id_, **parts):
        s = str.__new__(cls, id_)
        for k, v in parts.items():
            setattr(s, k, v)
        return s

    @property
    def id(self):
        return str(self)

    def __repr__(self):
        parts = ", ".join("%s=%s" % (k, str.__str__(v)) for k, v in vars(self).items())
        return "<%s %s%s>" % (self.kind, str.__str__(self), (" " + parts) if parts else "")


class Point(SketchItem):
    kind = "point"


class Line(SketchItem):
    kind = "line"


class Circle(SketchItem):
    kind = "circle"


class Arc(SketchItem):
    kind = "arc"


class Ellipse(SketchItem):
    kind = "ellipse"


class Spline(SketchItem):
    kind = "spline"


class Conic(SketchItem):
    kind = "conic"


class Text(SketchItem):
    kind = "text"


ORIGIN = Point("O")
X_AXIS = Line("X")
Y_AXIS = Line("Y")


def _is_num(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool)


def _is_fit(v):
    """A number field given as "fit": read off the scan (cc.scan.fitted_feature)."""
    return isinstance(v, str) and v.strip().lower() == "fit"


def _args(local):
    """A method's arguments, from its locals() (for handing the call on)."""
    return {k: v for k, v in local.items() if k != "self"}


def _fitted(design, kind, name, args):
    from .scan_sections import fitted_feature
    return fitted_feature(design, kind, name, args)


class _Batch:
    """One sketch edit being put together: new points, curves, constraints and dimensions with
    "$" ids that the op turns into real ones."""

    def __init__(self, sketch, hold=False):
        self.sketch = sketch
        self.hold = bool(hold)
        self.points, self.curves, self.constraints, self.dimensions, self.texts = {}, [], [], [], []
        self.n = 0

    def tmp(self, prefix):
        batch = self.sketch._batch()
        if batch is not None:   # (inside s.batch(): ids no other call of the batch has)
            return batch.fresh(prefix)
        self.n += 1
        return "$%s%d" % (prefix, self.n)

    def point(self, p, hold=None):
        """(id, (x, y)) for a point spec: an id / Point, or (x, y) with numbers or expressions.
        (0, 0) is the origin; an expression coordinate is held by a dimension from the origin. hold (default the
        batch's): plain numbers are held so too, a 0 beside a held one putting the point on that axis."""
        if isinstance(p, str):
            return str(p), self.sketch._position(p)
        if len(p) != 2:
            raise ValueError("a sketch point is (x, y) or a point id, got %r" % (p,))
        hold = self.hold if hold is None else bool(hold)
        x, y = p
        if _is_num(x) and _is_num(y) and x == 0 and y == 0:
            return "O", (0.0, 0.0)
        vx = float(x) if _is_num(x) else self.sketch.design.eval(_ex(x))
        vy = float(y) if _is_num(y) else self.sketch.design.eval(_ex(y))
        pid = self.tmp("p")
        self.points[pid] = [vx, vy]
        held = lambda v: not _is_num(v) or (hold and v != 0)   # noqa: E731
        for value, orient, at in ((x, "horizontal", vx), (y, "vertical", vy)):
            if not _is_num(value):
                # Distances are positive; the side comes from where the point starts.
                e = _ex(value)
                self.dim("distance", ["O", pid], e if at >= 0 else "-" + _atom(e), orient=orient)
            elif held(value):
                self.dim("distance", ["O", pid], _ex(abs(float(value))), orient=orient)
        # A literal 0 beside an expression (or a held number): on that axis ("w/2", 0) is on X, held there as the
        # other is by its dimension.
        if held(x) and _is_num(y) and y == 0:
            self.con("coincident", pid, "X")
        elif held(y) and _is_num(x) and x == 0:
            self.con("coincident", pid, "Y")
        return pid, (vx, vy)

    def curve(self, kind, construction=False, **fields):
        cid = self.tmp("c")
        c = {"id": cid, "type": kind}
        c.update(fields)
        if construction:
            c["construction"] = True
        self.curves.append(c)
        return cid

    def con(self, kind, *refs):
        self.constraints.append({"type": kind, "refs": [str(r) for r in refs]})

    def dim(self, kind, refs, value, orient=None):
        kid = self.tmp("k")
        d = {"id": kid, "type": kind, "refs": [str(r) for r in refs]}
        if value is not None:
            d["value"] = _ex(value)
        if orient:
            d["orient"] = orient
        self.dimensions.append(d)
        return kid

    def send(self, label):
        add = {}
        for key in ("points", "curves", "constraints", "dimensions", "texts"):
            v = getattr(self, key)
            if v:
                add[key] = v
        batch = self.sketch._batch()
        if batch is not None:
            return batch.gather(label, add)
        return self.sketch._edit(label, add=add)


def _aliased(value, aliases):
    """`value` (an op's arguments) with every string that's a provisional id of an earlier batch put as its real id."""
    if not aliases:
        return value
    if isinstance(value, str):
        return aliases.get(value, value)
    if isinstance(value, dict):   # (keys too: a patch or move is keyed by id)
        return {aliases.get(k, k): _aliased(v, aliases) for k, v in value.items()}
    if isinstance(value, (list, tuple)):
        return [_aliased(v, aliases) for v in value]
    return value


def _strings(value):
    if isinstance(value, str):
        yield value
    elif isinstance(value, dict):
        for v in value.values():
            yield from _strings(v)
    elif isinstance(value, (list, tuple)):
        for v in value:
            yield from _strings(v)


class SketchBatch:
    """What `with s.batch(): ...` gathers: every point, curve, constraint, dimension and text the calls inside add, sent as one
    sketch.edit op at the end (one solve, one undo step) instead of one op each. See Sketch.batch."""

    _serial = [0]

    def __init__(self, sketch, drop=False, label="Sketch"):
        self.sketch = sketch
        self.drop = bool(drop)
        self.label = label
        SketchBatch._serial[0] += 1
        self._tag = "$b%d." % SketchBatch._serial[0]
        self._n = 0
        self._calls = []      # gathered, not sent yet: [{"index", "label", "add"}]
        self._count = 0
        self._lost = {}       # provisional id -> the index of the call left out that made it
        self._tx = False
        self.positions = {}   # provisional point -> where it starts [x, y]
        self.ids = {}         # provisional id -> real id
        self.params = {}      # real dimension id -> its parameter
        self.dropped = []     # [{"index", "call", "error"}]: calls left out (drop=True)
        self.ops = 0          # sketch.edit ops sent

    def __repr__(self):
        return "<SketchBatch %s: %d calls, %d ops, %d dropped>" % (self.sketch.name, self._count, self.ops, len(self.dropped))

    # ---- Gathering
    def fresh(self, prefix):
        self._n += 1
        return "%s%s%d" % (self._tag, prefix, self._n)

    def gather(self, label, add):
        self._count += 1
        self._calls.append({"index": self._count, "label": label, "add": add})
        for k, v in add.get("points", {}).items():
            self.positions[k] = v
        ids = {k: k for k in add.get("points", {})}
        for key in ("curves", "constraints", "dimensions", "texts"):
            for item in add.get(key, []):
                if isinstance(item.get("id"), str):
                    ids[item["id"]] = item["id"]
        return {"ids": ids, "params": {}}

    def id(self, item):
        """What the call that made `item` (a provisional id it returned inside the batch) would have returned outside one: the
        real id, or for a dimension its parameter ("d7"; a driven one: its id). None if its call was left out."""
        item = str(item)
        if not item.startswith(self._tag):
            return item
        real = self.ids.get(item)
        if real is None:
            return None
        return self.params.get(real, real)

    # ---- Sending
    def _aliases(self):
        return self.sketch.design.__dict__.setdefault("_sketch_aliases", {}).setdefault(self.sketch.id, {})

    def _begin(self):
        if not self._tx:
            self.sketch.design._doc.begin(self.label)
            self._tx = True

    def _send(self, calls):
        aliases = self._aliases()
        add = {}
        for call in calls:
            for key, v in _aliased(call["add"], aliases).items():
                if key == "points":
                    add.setdefault("points", {}).update(v)
                else:
                    add.setdefault(key, []).extend(v)
        label = calls[0]["label"] if len(calls) == 1 else self.label
        r = self.sketch.design._op("sketch.edit", feature=self.sketch.id, label=label, add=add)
        self.ops += 1
        for prov, real in r.get("ids", {}).items():
            self.ids[prov] = real
            aliases[prov] = real
        self.params.update(r.get("params", {}))
        return r

    def describe(self, call):
        add = _aliased(call["add"], self._aliases())
        parts = [c.get("type", "curve") for c in add.get("curves", [])]
        parts += ["%s %s" % (k.get("type"), " ".join(k.get("refs", []))) for k in add.get("constraints", [])]
        parts += ["%s %s%s" % (k.get("type"), " ".join(k.get("refs", [])), " = %s" % k["value"] if "value" in k else " (driven)")
                  for k in add.get("dimensions", [])]
        return "%s: %s" % (call["label"], ", ".join(parts)) if parts else call["label"]

    def _leave_out(self, call, error):
        self.dropped.append({"index": call["index"], "call": self.describe(call), "error": error})
        add = call["add"]
        made = list(add.get("points", {}))
        for key in ("curves", "dimensions", "texts"):
            made += [item["id"] for item in add.get(key, []) if isinstance(item.get("id"), str)]
        for m in made:
            self._lost[m] = call["index"]

    def _refused(self, call, error):
        if not self.drop:
            raise OpError("s.batch(): call %d of %d (%s) was refused: %s. Nothing in the batch was added." % (
                call["index"], self._count, self.describe(call), error))
        self._leave_out(call, str(error))

    def _usable(self, calls):
        """The calls that don't use what a call left out made (those are left out too, saying so)."""
        out = []
        for call in calls:
            lost = next((s for s in _strings(call["add"]) if s in self._lost), None)
            if lost is None:
                out.append(call)
                continue
            error = "it uses %s, which call %d made, and that was left out" % (lost, self._lost[lost])
            if not self.drop:
                raise OpError("s.batch(): call %d of %d (%s): %s" % (call["index"], self._count, self.describe(call), error))
            self._leave_out(call, error)
        return out

    def _halve(self, calls):
        # Refused as a whole: half at a time, until the one that's refused is found (each half that holds goes in at once).
        h = len(calls) // 2
        for part in (calls[:h], calls[h:]):
            part = self._usable(part)
            if not part:
                continue
            try:
                self._send(part)
            except OpError as e:
                if len(part) == 1:
                    self._refused(part[0], e)
                else:
                    self._halve(part)

    def commit(self):
        """Sends what's gathered: one op if it all holds; else (a transaction, one undo step) half at a time, to find what's
        refused: drop=False raises naming it, drop=True leaves it out (self.dropped) and adds the rest."""
        calls, self._calls = self._usable(self._calls), []
        if not calls:
            return
        try:
            self._send(calls)
            return
        except OpError as e:
            if len(calls) == 1:
                self._refused(calls[0], e)
                return
        self._begin()
        self._halve(calls)

    def flush(self):
        """What's gathered goes now (a call that isn't an addition, a make tool, a drag, a delete, comes next as an op of its own;
        all of it one undo step)."""
        self._begin()
        self.commit()

    # ---- with
    def __enter__(self):
        reg = self.sketch.design.__dict__.setdefault("_sketch_batches", {})
        if self.sketch.id in reg:
            raise RuntimeError("a batch is already open on %s" % self.sketch.name)
        reg[self.sketch.id] = self
        return self

    def __exit__(self, kind, value, trace):
        self.sketch.design.__dict__.get("_sketch_batches", {}).pop(self.sketch.id, None)
        doc = self.sketch.design._doc
        if kind is not None:
            self._calls = []
            if self._tx:
                self._tx = False
                doc.abort()
            return False
        try:
            self.commit()
        except BaseException:
            if self._tx:
                self._tx = False
                doc.abort()
            raise
        if self._tx:
            self._tx = False
            doc.commit()
        return False


def _dist(a, b):
    return math.hypot(b[0] - a[0], b[1] - a[1])


class Sketch:
    """A sketch: points, lines, circles and arcs held by constraints and dimensions, solved like
    Fusion's. Every call is one undo step. Points are (x, y) (numbers in mm, or expressions,
    which a dimension from the origin then holds), or the ids of existing points, which joins
    the new curve to them. Calls return ids (str) with the parts as attributes: line.p0."""

    def __init__(self, design, feature_id):
        self.design = design
        self.id = feature_id

    @property
    def name(self):
        return self.design._feature(self.id)["name"]

    def _data(self):
        return self.design._feature(self.id)["data"]

    def _edit(self, label=None, **args):
        batch = self._batch()
        if batch is not None:
            batch.flush()   # (what the batch has gathered goes first; this is an op of its own, in the batch's undo step)
        args = _aliased(args, self._aliases())
        if label:
            args["label"] = label
        return self.design._op("sketch.edit", feature=self.id, **args)

    def _batch(self):
        return self.design.__dict__.get("_sketch_batches", {}).get(self.id)

    def _aliases(self):
        return self.design.__dict__.get("_sketch_aliases", {}).get(self.id)

    def batch(self, drop=False, label="Sketch"):
        """Everything the calls inside add (points, curves, constraints, dimensions, texts) in one sketch.edit op, one solve and
        one undo step, instead of one op a call (~0.1 s each on a big sketch: Rear Pulley's 7 sketches 92 s one by one, 4 s
        batched):

            with s.batch() as b:
                l = s.line((0, 0), (40, 0)); s.horizontal(l); k = s.distance(l, None, "w")
            b.id(k)        # "d3": what the call would have returned outside a batch

        Inside, calls return provisional ids ("$b1.c2", with their parts: l.p0) that later calls in the batch take as any id; after
        it they still work in this sketch's calls (put as the real ids), and b.id(x) / b.ids say what they became. What's read
        inside (s.points, s.status(), profiles) is the sketch as it was before the batch. A call that isn't an addition (a make
        tool: fillet, trim, offset ...; drag, delete, set_dimension, project) sends what's gathered first and goes as an op of its
        own: still one undo step. An exception inside: nothing of it is added.
        Refused as a whole (a conflict, an id that isn't there), it's sent half at a time to find what's refused: drop=False (the
        default) raises OpError naming that call ("call 12 of 40 (Tangent: tangent c3 c7) was refused: ...") and adds nothing;
        drop=True leaves it out (and any call using what it made) and adds the rest, b.dropped saying what and why
        ([{"index", "call", "error"}]). b.ops: how many ops it took."""
        return SketchBatch(self, drop, label)

    def _info(self):
        for s in self.design.info()["sketches"]:
            if s["id"] == self.id:
                return s
        return None

    def _position(self, pid):
        pid = str(pid)
        pid = (self._aliases() or {}).get(pid, pid)
        if pid == "O":
            return (0.0, 0.0)
        batch = self._batch()
        if batch is not None and pid in batch.positions:   # (gathered, not sent yet: where it starts)
            return tuple(batch.positions[pid])
        pts = self._data().get("points", {})
        if pid in pts:
            return tuple(pts[pid])
        solved = self.points   # projected points live only in the solved sketch
        if pid in solved:
            return solved[pid]
        alias = (self._info() or {}).get("aliases", {}).get(pid)   # a projected corner's other name
        if alias in solved:
            return solved[alias]
        raise KeyError("no point %r in %s" % (pid, self.name))

    def _xy(self, p):
        """A point spec's position (numbers)."""
        if isinstance(p, str):
            return self._position(p)
        return tuple(float(v) if _is_num(v) else self.design.eval(_ex(v)) for v in p)

    def ref(self, item):
        """A geometric reference to a curve or point of this sketch, for features that take an
        axis, a path or a point: {'sketch': id, 'curve' | 'point': id}."""
        item = str(item)
        item = (self._aliases() or {}).get(item, item)
        if item in self.points or item in ("O",):
            return {"sketch": self.id, "point": item}
        return {"sketch": self.id, "curve": item}

    # ---- Drawing
    # hold=True (point, line, polyline, rect, rect_center, circle, arc, arc3): plain numbers in the points are held as
    # expressions are, by a dimension from the origin (a 0 beside one: on that axis), so a shape drawn from numbers comes
    # out fully constrained; without it a plain number only says where the point starts.
    def point(self, p, hold=False):
        """A sketch point (for holes, and for constraining to)."""
        b = _Batch(self, hold)
        pid, _ = b.point(p)
        r = b.send("Point")
        return Point(r["ids"].get(pid, pid))

    def line(self, p0, p1, construction=False, hold=False):
        b = _Batch(self, hold)
        a, _ = b.point(p0)
        e, _ = b.point(p1)
        cid = b.curve("line", construction, p0=a, p1=e)
        r = b.send("Line")
        ids = r["ids"]
        return Line(ids[cid], p0=Point(ids.get(a, a)), p1=Point(ids.get(e, e)))

    def polyline(self, *points, closed=False, construction=False, hold=False):
        """Lines through the points, joined end to end. Returns the lines. hold=True: every point held where it's given
        (a closed polyline of numbers is then fully constrained)."""
        if len(points) < 2:
            raise ValueError("a polyline needs at least two points")
        b = _Batch(self, hold)
        pids = [b.point(p)[0] for p in points]
        if closed:
            pids.append(pids[0])
        cids = [b.curve("line", construction, p0=a, p1=e) for a, e in zip(pids, pids[1:])]
        ids = b.send("Polyline")["ids"]
        return [Line(ids[c], p0=Point(ids.get(a, a)), p1=Point(ids.get(e, e)))
                for c, a, e in zip(cids, pids, pids[1:])]

    def _rect(self, b, corners, construction, holds=(None, None, None, None)):
        pids = [b.point(c, h)[0] for c, h in zip(corners, holds)]
        cids = [b.curve("line", construction, p0=pids[i], p1=pids[(i + 1) % 4]) for i in range(4)]
        b.con("horizontal", cids[0])
        b.con("horizontal", cids[2])
        b.con("vertical", cids[1])
        b.con("vertical", cids[3])
        return pids, cids

    def _lines(self, ids, pids, cids):
        return [Line(ids[c], p0=Point(ids.get(pids[i], pids[i])), p1=Point(ids.get(pids[(i + 1) % 4], pids[(i + 1) % 4])))
                for i, c in enumerate(cids)]

    def rect(self, p0, p1, construction=False, hold=False):
        """Two-corner rectangle (horizontal and vertical sides). Returns its four lines
        (bottom, right, top, left). hold=True: the two corners given are held where they are."""
        (x0, y0), (x1, y1) = self._xy(p0), self._xy(p1)
        b = _Batch(self)
        corners = [p0, (x1, y0), p1, (x0, y1)]
        pids, cids = self._rect(b, corners, construction, (hold, False, hold, False))   # (the other two follow by H / V)
        return self._lines(b.send("Rectangle")["ids"], pids, cids)

    def rect_center(self, center, width=None, height=None, construction=False, hold=False):
        """Center rectangle (as Fusion's: a construction diagonal with its midpoint on the
        center). width / height (numbers or expressions) add dimensions. Returns its lines.
        hold=True: the centre is held where it's given."""
        b = _Batch(self)
        cid_, (cx, cy) = b.point(center, hold)   # (the centre only: the corners follow from it)
        w = self.design.eval(_ex(width)) if width is not None else 20.0
        h = self.design.eval(_ex(height)) if height is not None else 10.0
        corners = [(cx - w / 2, cy - h / 2), (cx + w / 2, cy - h / 2), (cx + w / 2, cy + h / 2), (cx - w / 2, cy + h / 2)]
        pids, cids = self._rect(b, corners, construction)
        diag = b.curve("line", True, p0=pids[0], p1=pids[2])
        b.con("midpoint", cid_, diag)
        if width is not None:
            b.dim("distance", [cids[0]], width)
        if height is not None:
            b.dim("distance", [cids[1]], height)
        return self._lines(b.send("Center rectangle")["ids"], pids, cids)

    def circle(self, center, r=None, d=None, construction=False, hold=False):
        """A circle; r= or d= (numbers or expressions) adds a radius / diameter dimension. hold=True: its centre held."""
        if r is not None and d is not None:
            raise ValueError("give r= or d=, not both")
        b = _Batch(self, hold)
        c, _ = b.point(center)
        radius = self.design.eval(_ex(r)) if r is not None else (self.design.eval(_ex(d)) / 2 if d is not None else 5.0)
        cid = b.curve("circle", construction, center=c, radius=radius)
        if r is not None:
            b.dim("radius", [cid], r)
        elif d is not None:
            b.dim("diameter", [cid], d)
        ids = b.send("Circle")["ids"]
        return Circle(ids[cid], center=Point(ids.get(c, c)))

    def arc(self, center, start, end, construction=False, hold=False):
        """Counter-clockwise arc about center from start; end sets where it ends (it is put on
        the circle). hold=True: the centre and start held (an end given by numbers, put on the circle, still slides round it)."""
        b = _Batch(self, hold)
        c, pc = b.point(center)
        s, ps = b.point(start)
        if isinstance(end, str):
            e, _ = b.point(end)
        else:
            ex = float(end[0]) if _is_num(end[0]) else self.design.eval(_ex(end[0]))
            ey = float(end[1]) if _is_num(end[1]) else self.design.eval(_ex(end[1]))
            rad, l = _dist(pc, ps), math.hypot(ex - pc[0], ey - pc[1])
            if rad <= 0 or l <= 0:
                raise ValueError("an arc needs a radius and an end away from its center")
            e = b.tmp("p")
            b.points[e] = [pc[0] + (ex - pc[0]) * rad / l, pc[1] + (ey - pc[1]) * rad / l]
        cid = b.curve("arc", construction, center=c, start=s, end=e)
        ids = b.send("Arc")["ids"]
        return Arc(ids[cid], center=Point(ids.get(c, c)), start=Point(ids.get(s, s)), end=Point(ids.get(e, e)))

    def arc3(self, p0, mid, p1, construction=False, hold=False):
        """The arc through three points (from p0 through mid to p1). hold=True: its ends held."""
        b = _Batch(self, hold)
        a, pa = b.point(p0)
        e, pe = b.point(p1)
        m = mid if not isinstance(mid, str) else self._position(mid)
        mx = float(m[0]) if _is_num(m[0]) else self.design.eval(_ex(m[0]))
        my = float(m[1]) if _is_num(m[1]) else self.design.eval(_ex(m[1]))
        (ax, ay), (bx, by) = pa, pe
        dd = 2 * (ax * (my - by) + mx * (by - ay) + bx * (ay - my))
        if abs(dd) < 1e-12:
            raise ValueError("the three points are on a line")
        a2, m2, b2 = ax * ax + ay * ay, mx * mx + my * my, bx * bx + by * by
        cx = (a2 * (my - by) + m2 * (by - ay) + b2 * (ay - my)) / dd
        cy = (a2 * (bx - mx) + m2 * (ax - bx) + b2 * (mx - ax)) / dd
        c = b.tmp("p")
        b.points[c] = [cx, cy]
        ccw = (mx - ax) * (by - ay) - (my - ay) * (bx - ax) > 0
        s, t = (a, e) if ccw else (e, a)
        cid = b.curve("arc", construction, center=c, start=s, end=t)
        ids = b.send("Arc")["ids"]
        return Arc(ids[cid], center=Point(ids[c]), start=Point(ids.get(s, s)), end=Point(ids.get(t, t)))

    # ---- Tools that make several things (as Fusion's: with the constraints they add)
    def _spec(self, p):
        """A point for a make tool: an id, or (x, y) in mm (expressions are evaluated)."""
        if isinstance(p, str):
            return str(p)
        return [float(v) if _is_num(v) else self.design.eval(_ex(v)) for v in p]

    def _make(self, label, tool, hold=()):
        """A make tool. hold: the (x, y) specs it was given; where one has an expression coordinate and a point it made
        lies there, that point is held as s.point would hold it (a dimension from the origin; a 0 beside: on the axis)."""
        exprs = [p for p in hold if not isinstance(p, str) and len(p) == 2 and not all(_is_num(v) for v in p)]
        if not exprs:
            made = self._edit(label, make=[tool])["made"][0]
            return {k: [str(x) for x in v] for k, v in made.items()}
        with self.design.transaction(label):
            made = self._edit(label, make=[tool])["made"][0]
            made = {k: [str(x) for x in v] for k, v in made.items()}
            pts = self.points
            b = _Batch(self)
            for spec in exprs:
                at = self._xy(spec)
                pid = next((p for p in made.get("points", []) if p in pts and _dist(pts[p], at) < 1e-6), None)
                if pid is None:
                    continue
                x, y = spec
                for value, orient, v in ((x, "horizontal", at[0]), (y, "vertical", at[1])):
                    if not _is_num(value):
                        e = _ex(value)
                        b.dim("distance", ["O", pid], e if v >= 0 else "-" + _atom(e), orient=orient)
                if not _is_num(x) and _is_num(y) and y == 0:
                    b.con("coincident", pid, "X")
                elif not _is_num(y) and _is_num(x) and x == 0:
                    b.con("coincident", pid, "Y")
            if b.dimensions or b.constraints:
                r = b.send(label)
                made["dimensions"] = made.get("dimensions", []) + [str(r["ids"].get(k["id"], k["id"])) for k in b.dimensions]
        return made

    def slot(self, center0, center1, width=None):
        """Center-to-center slot: two equal arcs joined by tangent lines (and a construction
        line between the centres). width (number or expression) adds a dimension across.
        Returns {'points', 'curves', 'dimensions'} it made."""
        tool = {"type": "slot", "center0": self._spec(center0), "center1": self._spec(center1)}
        if width is not None:
            tool["width"] = _ex(width)
            tool["radius_guess"] = self.design.eval(_ex(width)) / 2
        return self._make("Slot", tool, hold=(center0, center1))

    def polygon(self, center, vertex, sides=6, inscribed=True):
        """Regular polygon: inscribed (vertices on) or circumscribed (sides tangent to) a
        construction circle through `vertex`."""
        return self._make("Polygon", {"type": "polygon", "center": self._spec(center),
                                      "vertex": self._spec(vertex), "sides": int(sides),
                                      "inscribed": bool(inscribed)}, hold=(center, vertex))

    def tangent_arc(self, curve, to, at=None):
        """An arc tangent to a line / arc at one of its ends (the nearer to `to`, or `at`)."""
        tool = {"type": "tangent_arc", "from": str(curve), "to": self._spec(to)}
        if at is not None:
            tool["at"] = str(at)
        made = self._make("Tangent arc", tool, hold=(to,))
        arc = self._arc(made["curves"][0])
        # p0 the end it shares with `curve`, p1 the new end at `to` (as a line's), to chain the next curve from.
        ends = self._ends(curve)
        a, b = (arc.start, arc.end) if str(arc.start) in ends else (arc.end, arc.start)
        arc.p0, arc.p1 = a, b
        return arc

    def chain(self, curve):
        """The curves joined end to end with `curve` (as clicking one into a path field takes them), to where three meet:
        [s.ref(c), ...] in order along it, for d.sweep / d.pipe paths and rails."""
        curves = {c["id"]: c for c in self.curves if not c.get("construction")}
        def ends(c):
            if c.get("type") == "line":
                return [c["p0"], c["p1"]]
            if c.get("type") in ("arc", "conic"):
                return [c["start"], c["end"]]
            if c.get("type") in ("spline", "fit_spline") and c.get("points"):
                return [c["points"][0], c["points"][-1]]
            return []
        at = {}
        for cid, c in curves.items():
            for p in ends(c):
                at.setdefault(p, []).append(cid)
        start = str(curve)
        if start not in curves:
            raise KeyError("no curve %r in %s" % (start, self.name))
        order = [start]
        for side in (0, 1):   # walk off each end of it, as long as exactly one other curve continues there
            cur, p = start, ends(curves[start])[side] if ends(curves[start]) else None
            while p is not None and len(at.get(p, [])) == 2:
                nxt = next(c for c in at[p] if c != cur)
                if nxt in order:
                    break
                order.append(nxt) if side == 1 else order.insert(0, nxt)
                e = ends(curves[nxt])
                cur, p = nxt, (e[1] if e[0] == p else e[0])
        return [self.ref(c) for c in order]

    def _ends(self, curve):
        """A curve's end point ids (a line's p0 / p1, an arc's start / end)."""
        for c in self.curves:
            if c["id"] == str(curve):
                return {str(c[k]) for k in ("p0", "p1", "start", "end") if k in c}
        return set()

    def _arc(self, cid):
        """An Arc with its center / start / end points, as the sketch has them."""
        for c in self.curves:
            if c["id"] == cid and c.get("type") == "arc":
                return Arc(cid, center=Point(c["center"]), start=Point(c["start"]), end=Point(c["end"]))
        return Arc(cid)

    def _corner(self, at):
        """A corner's point id: an id as it is, or (x, y): the point where two curves end that lies there (within
        0.05 mm, or 1e-4 of the sketch's size); ValueError naming the nearest one when none does."""
        if not (isinstance(at, (tuple, list)) and len(at) == 2 and all(_is_num(c) for c in at)):
            return str(at)
        ends = {}
        for c in self.curves:
            if c.get("construction"):
                continue
            for k in ("p0", "p1", "start", "end"):
                pid = c.get(k)
                if isinstance(pid, str):
                    ends[pid] = ends.get(pid, 0) + 1
        pts = self.points
        span = max([abs(v) for p in pts.values() for v in p] + [1.0])
        tol = max(0.05, 1e-4 * span)
        best, best_d = None, None
        for pid, n in ends.items():
            if n < 2 or pid not in pts:
                continue
            d = ((pts[pid][0] - at[0]) ** 2 + (pts[pid][1] - at[1]) ** 2) ** 0.5
            if best_d is None or d < best_d:
                best, best_d = pid, d
        if best is None or best_d > tol:
            near = "" if best is None else ": the nearest is %s at (%g, %g), %.3g mm away" % (best, pts[best][0], pts[best][1], best_d)
            raise ValueError("no corner (two curves ending together) at (%g, %g) in %s%s" % (at[0], at[1], self.name, near))
        return best

    def fillet(self, point, radius):
        """Round the corner where two curves meet at `point`: a point id or (x, y), where the corner is (or several
        corners, a list of them: one radius dimension, the others held equal to it); adds a radius dimension."""
        tool = {"type": "fillet", "radius": _ex(radius), "radius_guess": self.design.eval(_ex(radius))}
        if isinstance(point, (list, tuple)) and point and not _is_num(point[0]):
            tool["points"] = [self._corner(p) for p in point]
        else:
            tool["point"] = self._corner(point)
        made = self._make("Fillet", tool)
        return self._arc(made["curves"][0])

    def trim(self, curve, at):
        """Remove the piece of a curve between the crossings either side of `at` (x, y).
        curve=None: the curve nearest `at` (as dragging the Trim tool across it)."""
        t = {"type": "trim", "at": self._spec(at)}
        if curve is not None:
            t["curve"] = str(curve)
        return self._make("Trim", t)

    def mirror(self, items, line):
        """Mirror copies of curves about a line, held symmetric."""
        return self._make("Mirror", {"type": "mirror", "items": [str(i) for i in items], "line": str(line)})

    def offset(self, items, distance, flip=False):
        """Offset curves (Fusion's): lines and arcs joined end to end go as chains (sharp corners,
        tangents kept), circles too. Positive: a closed chain outwards, an open one to the right
        going from its first end; negative (or flip=True) the other side. One parameter drives
        every offset distance."""
        v = self.design.eval(_ex(distance))
        if _is_num(distance):
            dist = _ex(abs(v))
        elif v < 0:   # the dimension is a length: "-2 mm" / "-gap" is the other side by that much, not a negative distance
            e = _ex(distance).strip()
            rest = e[1:].strip() if e.startswith("-") else None
            try:
                plain = bool(rest) and abs(self.design.eval(rest) + v) < 1e-9
            except Exception:
                plain = False
            dist = rest if plain else "-" + _atom(e)
        else:
            dist = _ex(distance)
        return self._make("Offset", {"type": "offset", "items": [str(i) for i in items],
                                     "distance": dist,
                                     "distance_guess": abs(v), "flip": bool(flip) != (v < 0)})

    def ellipse(self, center, major, minor, construction=False):
        """Ellipse: its centre, the end of its major axis (sets the direction), and the minor
        radius (a number or expression: it becomes a dimension)."""
        b = _Batch(self)
        c, _ = b.point(center)
        a, _ = b.point(major)
        r = self.design.eval(_ex(minor))
        cid = b.curve("ellipse", construction, center=c, major=a, minor=r)
        b.dim("minor_radius", [cid], minor)
        ids = b.send("Ellipse")["ids"]
        return Ellipse(ids[cid], center=Point(ids.get(c, c)), major=Point(ids.get(a, a)))

    def spline(self, *points, construction=False):
        """Control-point spline (clamped cubic): starts at the first point and ends at the last;
        the others pull it. Returns it with .points (the control points)."""
        if len(points) < 2:
            raise ValueError("a spline needs at least two points")
        b = _Batch(self)
        pids = [b.point(p)[0] for p in points]
        cid = b.curve("spline", construction, points=pids)
        ids = b.send("Spline")["ids"]
        return Spline(ids[cid], points=[Point(ids.get(p, p)) for p in pids])

    def fit_spline(self, *points, start_handle=None, end_handle=None, construction=False):
        """Spline through points. A handle (a point) sets an end's direction, as Fusion's tangent
        handles: the curve leaves the start towards start_handle and arrives at the end from
        end_handle's side."""
        if len(points) < 2:
            raise ValueError("a spline needs at least two points")
        b = _Batch(self)
        pids = [b.point(p)[0] for p in points]
        extra = {}
        if start_handle is not None:
            extra["handle0"] = b.point(start_handle)[0]
        if end_handle is not None:
            extra["handle1"] = b.point(end_handle)[0]
        cid = b.curve("fit_spline", construction, points=pids, **extra)
        ids = b.send("Fit spline")["ids"]
        return Spline(ids[cid], points=[Point(ids.get(p, p)) for p in pids],
                      **{k: Point(ids.get(v, v)) for k, v in extra.items()})

    def conic(self, start, end, apex, rho=0.5, construction=False):
        """Conic from start to end, tangent there to the lines towards apex; rho (0..1) its
        fullness: 0.5 a parabola, less an ellipse, more a hyperbola."""
        b = _Batch(self)
        s, _ = b.point(start)
        e, _ = b.point(end)
        a, _ = b.point(apex)
        cid = b.curve("conic", construction, start=s, end=e, apex=a, rho=float(rho) if _is_num(rho) else _ex(rho))
        ids = b.send("Conic")["ids"]
        return Conic(ids[cid], start=Point(ids.get(s, s)), end=Point(ids.get(e, e)), apex=Point(ids.get(a, a)))

    def extend(self, curve, at):
        """Extend the end of a line or arc nearer `at` to the nearest curve it meets."""
        return self._make("Extend", {"type": "extend", "curve": str(curve), "at": self._spec(at)})

    def rect3(self, p0, p1, p2):
        """3-point rectangle: p0 to p1 is one side (any angle), p2 sets the other side's length."""
        return self._make("Rectangle", {"type": "rect3", "p0": self._spec(p0), "p1": self._spec(p1),
                                        "p2": self._spec(p2)}, hold=(p0, p1, p2))

    def circle2(self, p0, p1):
        """Circle across a diameter from p0 to p1 (existing points stay on it)."""
        return self._make("Circle", {"type": "circle_2pt", "p0": self._spec(p0), "p1": self._spec(p1)}, hold=(p0, p1))

    def circle3(self, p0, p1, p2):
        """Circle through three points (existing points stay on it)."""
        return self._make("Circle", {"type": "circle_3pt", "p0": self._spec(p0), "p1": self._spec(p1),
                                     "p2": self._spec(p2)}, hold=(p0, p1, p2))

    def _round(self, c):
        """(centre (u, v), radius, centre point id) of a circle / arc id."""
        for row in self.curves:
            if row["id"] == str(c):
                if row.get("type") not in ("circle", "arc"):
                    raise ValueError("%s is a %s: a tangent line runs to a point, a circle or an arc" % (c, row.get("type")))
                return self._position(row["center"]), float(row["radius"]), row["center"]
        raise KeyError("no curve %r in %s" % (c, self.name))

    def tangent_lines(self, a, b):
        """Every line tangent to a circle / arc `a` (or from a point: an id or (x, y)) and a circle / arc `b`, without
        making any: [{"start": (u, v), "end": (u, v), "kind": "external" | "internal" | "from point"}]. Two circles
        apart: 4 (2 when they overlap, 0 one inside the other); a point outside a circle: 2."""
        import math
        rows = {r["id"]: r for r in self.curves}
        a_round = str(a) in rows and rows[str(a)].get("type") in ("circle", "arc")
        if not a_round and str(b) in rows and rows[str(b)].get("type") not in ("circle", "arc") and str(a) in rows:
            raise ValueError("a tangent line needs a circle or an arc")
        c2, r2, _ = self._round(b)
        out = []
        if not a_round:
            p = self._xy(a)
            dx, dy = p[0] - c2[0], p[1] - c2[1]
            d = math.hypot(dx, dy)
            if d <= r2 * (1 + 1e-12):
                return []
            theta, alpha = math.atan2(dy, dx), math.acos(r2 / d)
            for s in (1, -1):
                out.append({"start": tuple(p), "end": (c2[0] + r2 * math.cos(theta + s * alpha), c2[1] + r2 * math.sin(theta + s * alpha)),
                            "kind": "from point"})
            return out
        c1, r1, _ = self._round(a)
        dx, dy = c2[0] - c1[0], c2[1] - c1[1]
        dist = math.hypot(dx, dy)
        if dist < 1e-12:
            return []
        beta = math.atan2(dy, dx)
        for kind, r2s in (("external", r2), ("internal", -r2)):
            cos_phi = (r1 - r2s) / dist
            if abs(cos_phi) > 1:
                continue
            phi = math.acos(cos_phi)
            for s in (1, -1):
                n = (math.cos(beta + s * phi), math.sin(beta + s * phi))
                out.append({"start": (c1[0] + r1 * n[0], c1[1] + r1 * n[1]), "end": (c2[0] + r2s * n[0], c2[1] + r2s * n[1]),
                            "kind": kind})
        return out

    def tangent_line(self, a, b, near=None, kind=None, construction=False):
        """A line tangent to circles / arcs (held so: tangent, its ends on them), from `a` (a circle / arc, or a point:
        an existing point id joins the line to it, (x, y) a new point) to the circle / arc `b`. Of the candidates
        (tangent_lines), the one nearest `near` (x, y) (else the first); kind="external" | "internal" picks among two
        circles' first. Returns the Line (.p0 on a, .p1 on b). One sketch edit."""
        lines = self.tangent_lines(a, b)
        if kind is not None:
            lines = [l for l in lines if l["kind"] == kind]
        if not lines:
            raise ValueError("no line is tangent to both%s (one inside the other, or the point inside the circle)"
                             % ("" if kind is None else " as %s" % kind))
        if near is not None:
            q = self._xy(near)

            def gap(l):
                (x0, y0), (x1, y1) = l["start"], l["end"]
                vx, vy = x1 - x0, y1 - y0
                t = max(0.0, min(1.0, ((q[0] - x0) * vx + (q[1] - y0) * vy) / ((vx * vx + vy * vy) or 1.0)))
                return (x0 + t * vx - q[0]) ** 2 + (y0 + t * vy - q[1]) ** 2
            lines.sort(key=gap)
        pick = lines[0]
        rows = {r["id"]: r for r in self.curves}
        a_round = str(a) in rows and rows[str(a)].get("type") in ("circle", "arc")
        start = pick["start"] if a_round or not isinstance(a, str) else a
        with self.batch(label="Tangent line") as bt:
            l = self.line(start, pick["end"], construction=construction)
            if a_round:
                self.coincident(l.p0, a)
                self.tangent(l, a)
            self.coincident(l.p1, b)
            self.tangent(l, b)
        return Line(bt.id(l), p0=Point(bt.id(l.p0)), p1=Point(bt.id(l.p1)))

    def tangent_circle(self, curves, at=None, radius=None):
        """Circle tangent to three lines (the one in their triangle, or nearest `at`), or to two
        with a radius, nearest `at`."""
        tool = {"type": "tangent_circle", "curves": [str(c) for c in curves]}
        if at is not None:
            tool["at"] = self._spec(at)
        if radius is not None:
            tool["radius"] = _ex(radius)
            tool["radius_guess"] = self.design.eval(_ex(radius))
        return self._make("Tangent circle", tool)

    def chamfer(self, corner, distance, distance2=None):
        """Chamfer where two lines meet: cut back by distance on both (or distance2 on the second),
        joined by a line; the distances are parameters (one, if equal). corner: a point id or (x, y)."""
        tool = {"type": "chamfer", "point": self._corner(corner), "distance": _ex(distance),
                "distance_guess": self.design.eval(_ex(distance))}
        if distance2 is not None:
            tool["distance2"] = _ex(distance2)
            tool["distance2_guess"] = self.design.eval(_ex(distance2))
        return self._make("Chamfer", tool)

    def intersect(self, body, faces=None, linked=True, construction=False):
        """Where a body cuts the sketch plane, as fixed curves that follow the body (Fusion's
        Intersect). faces=[topo, ...] (or selection items): only where those faces of it cut the plane.
        linked=False (Projection Link off): taken once, plain fixed curves that no longer follow the body;
        construction=True: made as construction. Returns the projection's id."""
        item = {"id": "$j", "body": str(body), "intersect": True}
        if faces is not None:
            item["faces"] = [int(f["topo"]) if isinstance(f, dict) else int(f) for f in faces]
        if not linked:
            item["linked"] = False
        if construction:
            item["construction"] = True
        r = self._edit("Intersect", add={"projections": [item]})
        return r["ids"]["$j"]

    def break_curve(self, curve, at):
        """Break a line, arc or circle where the curves nearest `at` on either side cross it
        (Fusion's Break): the piece at `at` becomes a curve of its own, joined to the rest."""
        return self._make("Break", {"type": "break", "curve": str(curve), "at": self._spec(at)})

    def _transform(self, label, items, copy, **tool):
        tool.update({"type": "transform", "items": [str(i) for i in items], "copy": bool(copy)})
        return self._make(label, tool)

    def translate(self, items, by, copy=False):
        """Move curves and points by (dx, dy) (Fusion's Move/Copy). Constraints stay, so what is
        tied to geometry that doesn't move follows its constraints. copy=True moves a copy
        instead (with the constraints among the copied things; not their dimensions)."""
        return self._transform("Copy" if copy else "Move", items, copy, move=self._spec(by))

    def copy(self, items, by):
        """A copy of curves and points, moved by (dx, dy)."""
        return self.translate(items, by, copy=True)

    def rotate(self, items, center, angle, copy=False):
        """Rotate curves and points about a point by an angle (number: degrees, or an expression).
        Horizontal / vertical constraints on them go (or swap, for a quarter turn)."""
        a = self.design.eval(_ex(angle) if not _is_num(angle) else "%r deg" % float(angle), "angle")
        return self._transform("Rotate", items, copy, rotate=a, center=self._spec(center))

    def scale(self, items, center, factor, copy=False):
        """Scale curves and points about a point (Fusion's Sketch Scale): the dimensions wholly
        among them scale too."""
        return self._transform("Scale", items, copy, scale=float(factor), center=self._spec(center))

    def import_file(self, path, scale=1.0, at=(0, 0), layers=None, skip_layers=None, construction_layers=None):
        """DXF or SVG into this sketch, as one undo step: lines, arcs and circles stay what they are, ends that meet
        are joined. DXF's and SVG's units are honoured (a DXF that doesn't say is taken as millimetres, SVG's plain
        numbers as 96 to the inch); scale and at then place it. A DXF entity's own coordinate system (its extrusion
        direction: Fusion's flat patterns write holes with (0, 0, -1)) is applied, so it lands where it's drawn.
        Each curve keeps its DXF layer (s.curves' "layer"). layers: only those; skip_layers: not those;
        construction_layers: those as construction (a flat pattern's "BEND" / "BEND_EXTENT" lines: kept to bend on,
        splitting no profile). Names match ignoring case. Returns {"$name": id} for what it added."""
        def names(v):
            return [v] if isinstance(v, str) else list(v or [])
        spec = {"only": names(layers), "skip": names(skip_layers), "construction": names(construction_layers)}
        r = json.loads(self.design._doc.sketch_import(self.id, str(path), float(scale), float(at[0]), float(at[1]), json.dumps(spec)))
        return r.get("ids", {})

    def curves_on_layer(self, layer):
        """The ids of this sketch's curves that came in on a DXF layer (any case)."""
        want = str(layer).lower()
        return [c["id"] for c in self.curves if str(c.get("layer", "")).lower() == want]

    def export_file(self, path):
        """This sketch's curves (not its construction) as a .dxf or .svg, in millimetres."""
        self.design._doc.sketch_export(self.id, str(path))
        return str(path)

    def text(self, text, at, height="5 mm", font="Arial", angle=0, bold=False, italic=False, path=None, flip=False, box=False):
        """Sketch text: its box's bottom-left corner at a point (which can be constrained like
        any other), height the font size (a parameter). Its glyphs are profiles to extrude
        (profiles="auto" takes them when the sketch has no other closed regions). path: a curve of
        this sketch to run along, from the place on it nearest `at` (flip: the other way, on its
        other side). box=True: a construction rectangle round its letters (Fusion's), its corners held to them, to dimension
        (what the window's Text tool makes); it goes with the text. Returns the text with .at, its point."""
        b = _Batch(self)
        pid, anchor_xy = b.point(at)
        tid = b.tmp("t")
        item = {"id": tid, "text": str(text), "at": pid, "height": _ex(height), "font": str(font)}
        if path is not None:
            item["path"] = str(path)
            if flip:
                item["flip"] = True
        if angle:
            item["angle"] = _ex(angle) if not _is_num(angle) else "%r deg" % float(angle)
        if bold:
            item["bold"] = True
        if italic:
            item["italic"] = True
        if box and path is None:
            # Four corners (the solver puts them where the letters are) and construction lines between them.
            ax, ay = anchor_xy
            corners = []
            for dx, dy in ((0, 0), (1, 0), (1, 1), (0, 1)):
                cid = b.tmp("p")
                b.points[cid] = [ax + dx * 10.0, ay + dy * 5.0]
                corners.append(cid)
            for k in range(4):
                b.curve("line", construction=True, p0=corners[k], p1=corners[(k + 1) % 4])
            item["box_points"] = corners
        b.texts.append(item)
        ids = b.send("Text")["ids"]
        return Text(ids[tid], at=Point(ids.get(pid, pid)))

    def edit_text(self, item, **fields):
        """Change a text: text=, height=, font=, angle=, bold=, italic=."""
        patch = {}
        for k, v in fields.items():
            if k in ("height", "angle"):
                patch[k] = _ex(v) if not (k == "angle" and _is_num(v)) else "%r deg" % float(v)
            elif k in ("text", "font"):
                patch[k] = str(v)
            elif k in ("bold", "italic"):
                patch[k] = bool(v)
            else:
                raise TypeError("a text has text, height, font, angle, bold and italic, not %r" % k)
        return self._edit("Edit text", patch={str(item): patch})

    def circular_pattern(self, items, center, count, angle="360 deg"):
        """Copies of curves round a centre: count in all (the originals included) over angle (a
        full turn: equal steps). The angle is a parameter; the copies stay tied to the originals."""
        guess = self.design.eval(_ex(angle), "angle")
        return self._make("Circular pattern", {"type": "circular_pattern", "items": [str(i) for i in items],
                                               "center": self._spec(center), "count": int(count),
                                               "angle": _ex(angle), "angle_guess": guess})

    def rectangular_pattern(self, items, count, spacing, direction="X"):
        """Copies of curves in a grid: count = (along, across) in all, spacing = (along, across)
        (numbers or expressions: parameters), along the direction line (or the x axis)."""
        nx, ny = (count, 1) if _is_num(count) else count
        sx, sy = (spacing, 0) if _is_num(spacing) or isinstance(spacing, str) else spacing
        return self._make("Rectangular pattern", {
            "type": "rectangular_pattern", "items": [str(i) for i in items], "count": [int(nx), int(ny)],
            "spacing": [_ex(sx), _ex(sy)], "spacing_guess": [self.design.eval(_ex(sx)), self.design.eval(_ex(sy))],
            "direction": str(direction)})

    def project(self, body, edges=None, face=None, vertices=None, outline=False, linked=True, construction=False,
                curves=None, points=None):
        """Project a body's edges (indices, as cc.app.selection() gives them) or one of its faces
        onto the sketch, or (neither given) the whole body: every edge you'd see, once, and its curved faces'
        silhouettes (Fusion's Bodies filter). outline=True: only the body's outline (what bounds its shadow on the
        plane). Exact: lines, circles and arcs stay so, a tilted circle is an ellipse (part of one, conics), a B-spline
        keeps its knots; an edge seen end on is a point, one seen edge on a line. Fixed curves that follow the body when
        it changes, keeping their ids. Returns the projection's id; its curves are "<id>.0", "<id>.1", ... and their
        points "<id>.<k>.0", ... (a corner is one point; the other curve's name for it is an alias). vertices=[topo, ...]:
        just points (a body's corners), each a fixed point "<id>.<k>". linked=False (Projection Link off): projected
        once, now, as plain fixed curves that no longer follow the body (the same ids); construction=True: its curves
        made as construction. Pass another Sketch to project its curves and standalone points, or select only
        curves=[curve_id, ...] / points=[point_id, ...]. Sketch projections stay linked by default. The source must
        precede this sketch in the same design; use a saved/derived sketch for cross-file geometry."""
        sketch_source = isinstance(body, Sketch) or curves is not None or points is not None
        if isinstance(body, Sketch):
            if body.design._doc is not self.design._doc:
                raise ValueError("project a sketch in this design; derive an external sketch first")
            source = body.id
        else:
            source = str(body)
        if sketch_source:
            if any(v is not None for v in (edges, face, vertices)) or outline:
                raise ValueError("sketch projection takes curves= or points=, not body topology or outline")
            item = {"id": "$j", "sketch": source}
            if curves is not None:
                item["curve_ids"] = [str(c) for c in curves]
            if points is not None:
                item["point_ids"] = [str(p) for p in points]
            if curves is None and points is None:
                item["whole"] = True
        else:
            item = {"id": "$j", "body": source}
        if not linked:
            item["linked"] = False
        if construction:
            item["construction"] = True
        if edges is not None:
            item["edges"] = [int(e["topo"]) if isinstance(e, dict) else int(e) for e in edges]
        if face is not None:
            item["face"] = int(face["topo"]) if isinstance(face, dict) else int(face)
        if vertices is not None:
            item["vertices"] = [int(v["topo"]) if isinstance(v, dict) else int(v) for v in vertices]
        if outline:
            item["outline"] = True
        elif not sketch_source and edges is None and face is None and vertices is None:
            item["whole"] = True
        r = self._edit("Project", add={"projections": [item]})
        return r["ids"]["$j"]

    # ---- Constraints. One the sketch already implies (and holds to) is kept, as SolidCraft's: it's
    # drawn dimmed and s.status()["redundant"] / ["implied_by"] say so. One that conflicts with what's
    # there is refused: OpError, naming the constraints and dimensions it conflicts with.
    def _constrain(self, kind, *refs):
        b = _Batch(self)
        b.con(kind, *refs)
        r = b.send(kind.capitalize())
        return r

    def coincident(self, a, b):
        """Two points together, or a point on a line / circle / arc."""
        self._constrain("coincident", a, b)

    def pierce(self, point, curve, near=None):
        """Hold a sketch point where an earlier curve or axis crosses this sketch's plane.

        curve: source_sketch.ref(curve), a generated curve handle, model edge, or datum axis.
        The nearest crossing to the point (or optional sketch-local near=(u,v)) is selected,
        then followed by curve parameter as the source changes. Coplanar curves and finite
        curves which do not meet the plane are rejected. Returns the relation's id.
        """
        if isinstance(curve, dict) and "axis" in curve:
            source = dict(curve)
        else:
            target = self.design._target(curve) if isinstance(curve, str) else None
            if isinstance(target, str) and (target in ("X", "Y", "Z") or any(
                    f["type"] == "axis" and target in (f["id"], f["name"])
                    for f in self.design._metadata()["features"])):
                source = {"axis": self.design._ref(curve)}
            else:
                refs = self.design._curves(curve)
                if len(refs) != 1:
                    raise ValueError("Pierce takes one curve or edge; select a generated curve branch with .ref(index)")
                ref = refs[0]
                if "sketch" in ref:
                    source = dict(ref)
                elif "edge" in ref or ref.get("kind") == "edge":
                    source = {"body": ref.get("body", ""), "edges": [int(ref["topo"]) if "topo" in ref else ref],
                        **{key: ref[key] for key in ("occurrence", "context") if key in ref}}
                else:
                    raise ValueError("Pierce takes a curve, model edge or axis")
        source["pierce"] = True
        if near is not None:
            source["near"] = [float(v) for v in near]
            if len(source["near"]) != 2:
                raise ValueError("near must contain two sketch coordinates")
        result = self._edit("Pierce", add={"constraints": [{"id": "$pierce", "type": "pierce",
                                                          "refs": [str(point)], "source": source}]})
        return result["ids"]["$pierce"]

    def horizontal(self, a, b=None):
        """A line, or two points, level."""
        self._constrain("horizontal", *([a] if b is None else [a, b]))

    def vertical(self, a, b=None):
        self._constrain("vertical", *([a] if b is None else [a, b]))

    def parallel(self, a, b):
        self._constrain("parallel", a, b)

    def perpendicular(self, a, b):
        self._constrain("perpendicular", a, b)

    def tangent(self, a, b):
        self._constrain("tangent", a, b)

    def equal(self, a, b):
        self._constrain("equal", a, b)

    def equal_length(self, a, b):
        """Equal finite curve lengths, including mixed lines, arcs, circles, ellipses and splines."""
        self._constrain("equal_length", a, b)

    def concentric(self, a, b):
        self._constrain("concentric", a, b)

    def midpoint(self, point, line):
        self._constrain("midpoint", point, line)

    def collinear(self, a, b):
        self._constrain("collinear", a, b)

    def symmetric(self, a, b, line):
        """a and b (points, circles/arcs or lines) mirror images about line."""
        self._constrain("symmetric", a, b, line)

    def fix(self, *items):
        self._constrain("fix", *items)

    def curvature(self, a, b):
        """Curvature-continuous (G2, and tangent) where two curves meet; one a spline or conic."""
        self._constrain("curvature", a, b)

    # ---- Dimensions: each is a model parameter (d1, d2, ...); returns its name. One the sketch already
    # determines is added as a driven (reference) dimension instead, and its id is returned (it has no
    # parameter); one whose value conflicts with the sketch is refused (OpError).
    def _dimension(self, kind, refs, value, orient=None, driven=False, label="Dimension"):
        b = _Batch(self)
        kid = b.dim(kind, refs, value, orient)
        if driven:
            b.dimensions[-1]["driven"] = True
            b.dimensions[-1].pop("value", None)
        r = b.send(label)
        real = r["ids"][kid]
        return r["params"].get(real, real)

    def distance(self, a, b=None, value=None, orient="aligned", driven=False, midpoint=False, edge=None):
        """Distance between two points, a point and a line, or two parallel lines; a line alone
        is its length. orient: aligned | horizontal | vertical. midpoint=True: to a line's
        midpoint (then oriented like two points), not across it. edge="center" | "tangent_close"
        | "tangent_far": from a circle's / arc's centre, near tangent, or opposite tangent.
        "tangent" remains an alias for "tangent_close". Arcs use their supporting circles;
        far adds the radius (both radii for two circles) to the centre distance."""
        if value is None and not driven:
            raise ValueError("give a value (or driven=True)")
        refs = [a] if b is None else [a, b]
        if midpoint or edge:
            b_ = _Batch(self)
            kid = b_.dim("distance", refs, value, None if orient == "aligned" else orient)
            if midpoint:
                b_.dimensions[-1]["midpoint"] = True
            if edge:
                b_.dimensions[-1]["edge"] = edge
            if driven:
                b_.dimensions[-1]["driven"] = True
                b_.dimensions[-1].pop("value", None)
            r = b_.send("Dimension")
            real = r["ids"][kid]
            return r["params"].get(real, real)
        return self._dimension("distance", refs, value, None if orient == "aligned" else orient, driven)

    def length(self, line, value):
        return self.distance(line, None, value)

    def path_length(self, curves, value=None, driven=False):
        """Total length of selected finite sketch curves, as a driving or reference dimension."""
        if value is None and not driven:
            raise ValueError("give a value (or driven=True)")
        refs = [curves] if isinstance(curves, str) else list(curves)
        return self._dimension("path_length", refs, value, driven=driven)

    def radius(self, curve, value):
        return self._dimension("radius", [curve], value)

    def diameter(self, curve, value):
        return self._dimension("diameter", [curve], value)

    def rho(self, conic, value):
        """A conic's rho (0..1: 0.5 a parabola, less an ellipse, more a hyperbola) as a dimension:
        a parameter like any other."""
        return self._dimension("rho", [conic], value)

    def major_radius(self, ellipse, value):
        return self._dimension("major_radius", [ellipse], value)

    def minor_radius(self, ellipse, value):
        return self._dimension("minor_radius", [ellipse], value)

    _MAGIC = {"+X": (0, 1), "+Y": (1, 1), "-X": (0, -1), "-Y": (1, -1)}

    def angle(self, a, b, value, at=None):
        """Angle between two lines (a number is degrees: 30, or "30 deg"). b a direction, "+X" "-X" "+Y" "-Y" (the
        sketch's): SolidWorks' magic angle, the line's angle from that direction, read at its end `at` (default its
        first point) along the line away from it, 0..180, drawn there (data "vertex")."""
        if not (isinstance(b, str) and b in self._MAGIC):
            return self._dimension("angle", [a, b], value)
        line = next((c for c in self.curves if c.get("id") == str(a)), None)
        if line is None or line.get("type") != "line":
            raise ValueError("an angle from a direction needs a line, not %r" % (a,))
        pa, pb = line["p0"], line["p1"]
        at = pa if at is None else str(at)
        if at not in (pa, pb):
            raise ValueError("at= is one of the line's ends: %s or %s" % (pa, pb))
        pts = self.points
        lx, ly = pts[pb][0] - pts[pa][0], pts[pb][1] - pts[pa][1]
        axis, sd = self._MAGIC[b]
        sr = 1 if at == pa else -1
        second = sr * sd < 0
        wx, wy = (1.0, 0.0) if axis == 0 else (0.0, 1.0)
        if second:
            wx, wy = -wx, -wy
        ang = math.atan2(lx * wy - ly * wx, lx * wx + ly * wy)
        flip = (2 if second else 1) * (1 if ang >= 0 else -1)
        bt = _Batch(self)
        kid = bt.dim("angle", [a, "X" if axis == 0 else "Y"], value)
        bt.dimensions[-1].update(flip=flip, vertex=at)
        r = bt.send("Dimension")
        real = r["ids"][kid]
        return r["params"].get(real, real)

    # ---- Editing
    def drag(self, point, to):
        """Drag a point towards (x, y), as with the mouse: it goes as near as the constraints
        allow and the rest follows."""
        return self._edit("Drag", drag=[{"point": str(point), "to": [float(to[0]), float(to[1])]}])

    def move(self, point, to):
        """Set a point's position, then solve."""
        return self._edit("Move", move={str(point): [float(to[0]), float(to[1])]})

    def set_dimension(self, dim, value):
        """A driving dimension's value changed, as typed into it in the window (sketch.edit "values"): dim is its id or
        its parameter ("d3"). Reached step by step from the old value if need be, so the sketch keeps its shape
        (SolidCraft's); refused (OpError), the sketch as it was, if it would flip the sketch over, throw points far
        away or shrink a curve to nothing."""
        dim = str(dim)
        batch = self._batch()
        if batch is not None:
            batch.flush()
            dim = batch.id(dim) or dim
        dim = (self._aliases() or {}).get(dim, dim)
        for k in self._data().get("dimensions", []):
            if k.get("id") == dim or (isinstance(k.get("value"), str) and k.get("value") == dim):
                return self._edit("Change dimension", values={k["id"]: _ex(value)})
        raise KeyError("no driving dimension %r in %s" % (dim, self.name))

    def delete(self, *items):
        """Delete curves, points, constraints or dimensions (and what depends on them)."""
        return self._edit("Delete", remove=[str(i) for i in items])

    def construction(self, curve, on=True):
        return self._edit("Construction", patch={str(curve): {"construction": bool(on)}})

    def infinite_line(self, p0, p1):
        """An infinite line (SolidWorks'): construction, through two points, drawn on past them both ways; constrain and
        dimension it as any line. Returns its id (with .p0, .p1)."""
        b = _Batch(self)
        a, _ = b.point(p0)
        c, _ = b.point(p1)
        cid = b.curve("line", construction=True, p0=a, p1=c, infinite=True)
        ids = b.send("Infinite line")["ids"]
        return Line(ids[cid], p0=Point(ids.get(a, a)), p1=Point(ids.get(c, c)))

    def infinite(self, curve, on=True):
        """A line made infinite (construction, drawn on past its ends), or back."""
        return self._edit("Infinite line", patch={str(curve): {"infinite": bool(on), "construction": True}})

    def midline(self, curve, on=True):
        """A dash-dot axis that can close an open section or divide a closed profile.
        Use construction() for a guide that does not divide regions."""
        return self._edit("Midline", patch={str(curve): {"centerline": bool(on)}})

    def clear(self):
        data = self._data()
        ids = list(data.get("points", {})) + [c["id"] for c in data.get("curves", [])]
        if ids:
            self._edit("Clear", remove=ids)

    # ---- Results
    def status(self):
        """{'solved', 'dof', 'fully_constrained', 'free_points', 'free_curves', 'failed', 'redundant', 'implied_by'}:
        'failed' the constraints and dimensions that don't hold (drawn red), 'redundant' those that hold but add nothing
        (drawn dimmed), 'implied_by' what each of those follows from."""
        s = self._info() or {}
        return {k: s.get(k) for k in ("solved", "dof", "fully_constrained", "free_points", "free_curves", "failed", "redundant",
                                      "implied_by")}

    @property
    def points(self):
        """{id: (x, y)}, solved, in sketch coordinates (mm); "O" is the origin."""
        pts = {"O": (0.0, 0.0)}
        pts.update({k: tuple(v) for k, v in (self._info() or {}).get("points", {}).items()})
        return pts

    @property
    def frame(self):
        """{'origin', 'x', 'y', 'normal'}: where the sketch's (u, v) lie in the world (mm, unit vectors). On a face the
        axes are the face's own (the origin the world origin's foot on it), so ask before placing by numbers."""
        return (self._info() or {}).get("frame")

    def to_world(self, uv):
        """A sketch point (u, v) or point id, in the world: (x, y, z)."""
        u, v = self._xy(uv)
        f = self.frame
        return tuple(f["origin"][i] + u * f["x"][i] + v * f["y"][i] for i in range(3))

    def to_sketch(self, xyz):
        """A world point (x, y, z) (or anything with one: a vertex, a face's centre ...) in sketch coordinates (u, v),
        dropped square onto the plane: s.point(s.to_sketch((0, 34, 19)))."""
        if not (isinstance(xyz, (tuple, list)) and len(xyz) == 3 and all(_is_num(c) for c in xyz)):
            m = self.design.measure(xyz)
            xyz = m.get("center") or m.get("position") or m.get("midpoint") or m.get("centroid")
            if xyz is None:
                raise ValueError("to_sketch: give (x, y, z) or something with a place (a vertex, a round edge, a face)")
        f = self.frame
        d = [xyz[i] - f["origin"][i] for i in range(3)]
        return (sum(d[i] * f["x"][i] for i in range(3)), sum(d[i] * f["y"][i] for i in range(3)))

    @property
    def curves(self):
        return (self._info() or {}).get("curves", [])

    @property
    def dimensions(self):
        """[{'id', 'type', 'refs', 'value' (measured, mm / rad), 'param', 'driven'}]"""
        return (self._info() or {}).get("dimensions", [])

    def profiles(self):
        """[{'at': [u, v], 'world': [x, y, z], 'area', 'depth', 'text'?}] of this sketch's closed
        regions ('text': a glyph of that text)."""
        return (self._info() or {}).get("profiles", [])

    @property
    def texts(self):
        """[{'id', 'at' (its point), 'box': [u0, v0, u1, v1]}], with the data's text, height, font (and 'box_points':
        its construction box's corners, if it has one)."""
        data = {t["id"]: t for t in self._data().get("texts", [])}
        out = []
        for t in (self._info() or {}).get("texts", []):
            d = data.get(t["id"], {})
            row = dict(t, text=d.get("text"), height=d.get("height"), font=d.get("font"))
            if d.get("box_points"):
                row["box_points"] = d["box_points"]   # its construction box's corners
            out.append(row)
        return out

    def __repr__(self):
        return "<Sketch %s>" % self.name


_AXES = {"X": (1.0, 0.0, 0.0), "Y": (0.0, 1.0, 0.0), "Z": (0.0, 0.0, 1.0)}


def _axis(a):
    """'X' / '-Z' / (x, y, z) -> (unit vector, signed?)."""
    if isinstance(a, str):
        sign = -1.0 if a.startswith("-") else 1.0
        v = _AXES[a.lstrip("+-").upper()]
        return tuple(sign * c for c in v), a[0] in "+-"
    n = math.sqrt(sum(c * c for c in a))
    return tuple(c / n for c in a), True


def _dot(a, b):
    return sum(x * y for x, y in zip(a, b))


class Element(dict):
    """A face or edge of a body, as a query sees it: {'body', 'kind', 'topo', 'type', 'c' (centre),
    'size' (area / length), 'dir' (plane normal / line direction / axis), 'r', 'names', ...}.
    Pass it (or a Selection of them) wherever a feature wants faces or edges."""

    def __getattr__(self, k):
        try:
            return self[k]
        except KeyError:
            raise AttributeError(k)

    def __repr__(self):
        c = ", ".join("%.3g" % v for v in self["c"])
        return "<%s %s#%d %s at (%s)>" % (self["kind"], self["body"], self["topo"], self["type"], c)


class Selection(list):
    'CleanCAD Selection.'

    def _new(self, items):
        return Selection(items)

    def type(self, *types):
        return self._new([e for e in self if e["type"] in types])

    def parallel(self, axis, tol=1e-6):
        """Lines along the axis (edges); planar faces whose plane contains the direction."""
        v, _ = _axis(axis)
        out = []
        for e in self:
            d = e.get("dir")
            if d is None:
                continue
            if e["kind"] == "edge" and e["type"] == "line" and abs(abs(_dot(d, v)) - 1) < tol:
                out.append(e)
            elif e["kind"] == "face" and e["type"] == "plane" and abs(_dot(d, v)) < tol:
                out.append(e)
        return self._new(out)

    def perpendicular(self, axis, tol=1e-6):
        """Lines across the axis (edges); planar faces facing along it."""
        v, _ = _axis(axis)
        out = []
        for e in self:
            d = e.get("dir")
            if d is None:
                continue
            if e["kind"] == "edge" and e["type"] == "line" and abs(_dot(d, v)) < tol:
                out.append(e)
            elif e["kind"] == "face" and e["type"] == "plane" and abs(abs(_dot(d, v)) - 1) < tol:
                out.append(e)
        return self._new(out)

    def normal(self, axis, tol=1e-6):
        """Planar faces whose outward normal is the axis ('+Z' / '-Z'; 'Z' either way)."""
        v, signed = _axis(axis)
        return self._new([e for e in self if e["type"] == "plane" and e.get("dir") is not None and
                          ((_dot(e["dir"], v) > 1 - tol) if signed else abs(abs(_dot(e["dir"], v)) - 1) < tol)])

    def axis(self, axis, tol=1e-6):
        """Circles, cylinders, cones and tori around a direction."""
        v, _ = _axis(axis)
        return self._new([e for e in self if e["type"] in ("circle", "cylinder", "cone", "torus", "ellipse")
                          and e.get("dir") is not None and abs(abs(_dot(e["dir"], v)) - 1) < tol])

    def radius(self, r, tol=1e-6):
        return self._new([e for e in self if e.get("r") is not None and abs(e["r"] - r) < tol])

    def _along(self, axis):
        v, _ = _axis(axis)
        return [(_dot(e["c"], v), e) for e in self]

    def max(self, axis, tol=1e-6):
        """The elements whose centres are furthest along the axis (ties within tol all stay)."""
        vals = self._along(axis)
        if not vals:
            return self._new([])
        m = max(x for x, _ in vals)
        return self._new([e for x, e in vals if x > m - tol])

    def min(self, axis, tol=1e-6):
        vals = self._along(axis)
        if not vals:
            return self._new([])
        m = min(x for x, _ in vals)
        return self._new([e for x, e in vals if x < m + tol])

    def sort(self, axis):
        return self._new([e for _, e in sorted(self._along(axis), key=lambda t: t[0])])

    def near(self, point, n=1):
        """The n elements whose centres are nearest the point."""
        return self._new(sorted(self, key=lambda e: math.dist(e["c"], point))[:n])

    def at(self, point, tol=1e-3):
        return self._new([e for e in self if math.dist(e["c"], point) < tol])

    def named(self, text):
        """Faces with a name containing text; edges whose faces' names do."""
        return self._new([e for e in self if any(text in n for n in e.get("names", [])) or text in e.get("key", "")])

    def created_by(self, design, feature):
        """Faces a feature made (a name starting with its id); edges on such a face."""
        fid = design._feature(feature)["id"] + ":"
        out = []
        for e in self:
            if e["kind"] == "face" and any(n.startswith(fid) for n in e["names"]):
                out.append(e)
            elif e["kind"] == "edge" and any(part.startswith(fid) for part in e["key"].split("|")):
                out.append(e)
        return self._new(out)

    def where(self, fn):
        return self._new([e for e in self if fn(e)])

    def of(self, *items):
        """Edges bounding the given faces, or faces beside the given edges (Elements or Selections, of the same body):
        d.edges().of(d.faces().normal("+Z").max("Z").first) is the top face's outline."""
        given = [x for i in items for x in (i if isinstance(i, list) else [i])]
        faces = {(x["body"], x["topo"]) for x in given if x.get("kind") == "face"}
        edges = [x for x in given if x.get("kind") == "edge"]
        out = []
        for e in self:
            if e["kind"] == "edge" and any((e["body"], t) in faces for t in e.get("faces", [])):
                out.append(e)
            elif e["kind"] == "face" and any(x["body"] == e["body"] and e["topo"] in x.get("faces", []) for x in edges):
                out.append(e)
        return self._new(out)

    def radial(self, axis="Z", min=None, max=None, tol=1e-6):
        """Centres at a distance from an axis through the origin ("Z", "X", "Y") between min and max (mm): the
        elements on a radius, as a gear's tips or a bolt circle's holes."""
        v, _ = _axis(axis)
        def r(e):
            c = e["c"]
            along = _dot(c, v)
            return math.sqrt(abs(_dot(c, c) - along * along))
        return self._new([e for e in self if (min is None or r(e) >= min - tol) and (max is None or r(e) <= max + tol)])

    @property
    def first(self):
        return self[0]

    def __add__(self, other):
        return Selection(list(self) + list(other))


def _refs(x):
    """References for a feature: selection items / Elements / (body, kind, topo) tuples become
    {'body', 'kind', 'topo'} (the op makes them persistent); stored references stay."""
    if x is None:
        return None
    if isinstance(x, (dict, tuple)):
        x = [x]
    out = []
    for item in x:
        if isinstance(item, tuple):
            body, kind, topo = item
            out.append({"body": body, "kind": kind, "topo": int(topo)})
        elif isinstance(item, dict) and any(isinstance(item.get(k), dict) for k in ("face", "edge", "vertex")):
            out.append(dict(item))   # a stored reference
        elif isinstance(item, dict):
            design = getattr(item, "_design", None)
            if design is not None and getattr(item, "_gen", None) != design._doc.generation:
                item = design._refresh(item)   # (an Element from before the last change: the same face now)
            r = {"body": item["body"], "kind": item["kind"], "topo": int(item["topo"])}
            if item.get("occurrence"):
                r["occurrence"] = item["occurrence"]
            out.append(r)
        else:
            raise TypeError("not a face / edge reference: %r" % (item,))
    return out


# What an origin dict (d.origin's) has, one of them at least.
_ORIGIN_KEYS = ("ref", "point", "geometry", "frame", "joint_origin", "between", "edges", "at")


def _ref1(x):
    r = _refs(x)
    if not r or len(r) != 1:
        raise ValueError("expected one face / edge / point reference, got %r" % (x,))
    return r[0]


class Placed(str):
    """An occurrence: a str, its path ("o1/o4"), with .id, .component, .name."""

    def __new__(cls, path, **parts):
        s = str.__new__(cls, path)
        s.id = parts.get("id")
        s.component = parts.get("component")
        s.name = parts.get("name")
        s.body = parts.get("body")
        return s


def _jid(j):
    """A joint from what d.joint returned, or its id / name."""
    return j["id"] if isinstance(j, dict) else str(j)


def _transform(t):
    """A transform for an op: 12 numbers, {'x', 'y', 'z', 'rx', ...}, or (x, y, z)."""
    if isinstance(t, dict):
        return {k: (list(v) if isinstance(v, (list, tuple)) else float(v)) for k, v in t.items()}
    t = list(t)
    if len(t) == 3:
        return {"x": float(t[0]), "y": float(t[1]), "z": float(t[2])}
    return [float(v) for v in t]


def _mirror_spec(m):
    """A mirror plane as an inserted / derived design stores it (features/BaseFeature.cpp): "XY" | "XZ" | "YZ",
    {"plane": "YZ", "offset": mm}, {"origin": (x, y, z), "normal": (x, y, z)}."""
    if m is None or m is False:
        return None
    if isinstance(m, str):
        if m.upper() not in ("XY", "XZ", "YZ"):
            raise ValueError("mirror: XY, XZ or YZ, or {'origin', 'normal'} (got %r)" % (m,))
        return m.upper()
    if isinstance(m, dict):
        out = {}
        if "plane" in m:
            out["plane"] = _mirror_spec(m["plane"])
            out["offset"] = float(m.get("offset", 0))
            return out
        out["normal"] = [float(v) for v in m["normal"]]
        out["origin"] = [float(v) for v in m.get("origin", (0, 0, 0))]
        return out
    raise ValueError("mirror: XY, XZ or YZ, {'plane', 'offset'} or {'origin', 'normal'}")


def _apply(m, p):
    """A point through a transform of 12 numbers."""
    return [m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3],
            m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7],
            m[8] * p[0] + m[9] * p[1] + m[10] * p[2] + m[11]]


# Each feature type, and the method of Design that makes one. A new type without an entry here fails tests/python/test_agent_layer.py, so
# Python can't quietly fall behind what the app can build. d.feature(type, name, **data) reaches any of them by their op's own schema.
# A joint type's value names, in order (as cc::doc::jointValueNames): slides are mm, the rest radians.
_JOINT_VALUE_NAMES = {
    "revolute": ["rotation"], "slider": ["slide"], "cylindrical": ["rotation", "slide"], "pin_slot": ["rotation", "slide"],
    "planar": ["rotation", "slide1", "slide2"], "ball": ["yaw", "pitch", "roll"], "parallel": ["rotation", "slide1", "slide2", "slide3"],
    "angle": ["rotation", "slide1", "slide2", "slide3", "rotation2"], "tangent": ["rotation", "slide1", "slide2", "rotation2"],
}

FEATURE_METHODS = {
    "tendon": "tendon",
    "plane": "plane", "axis": "axis", "point": "point", "sketch": "sketch", "extrude": "extrude", "fillet": "fillet", "chamfer": "chamfer",
    "hole": "hole", "thread": "thread", "revolve": "revolve", "sweep": "sweep", "loft": "loft", "shell": "shell", "combine": "combine",
    "mirror": "mirror", "pattern": "rectangular_pattern", "move": "move_body", "scale": "scale", "remove": "remove", "split_body": "split_body",
    "thicken": "thicken", "boundary_fill": "boundary_fill", "offset_face": "offset_face", "move_face": "move_face", "delete_face": "delete_face",
    "replace_face": "replace_face", "draft": "draft", "split_face": "split_face", "rib": "rib", "web": "web", "joint": "joint",
    "joint_origin": "joint_origin", "rigid_group": "rigid_group", "motion_link": "motion_link", "to_component": "components_from_bodies", "copy_component": "copy_occurrence", "position": "capture_position",
    "base_feature": "import_file", "primitive": "box", "helix": "helix", "projected_curve": "projected_curve", "curve": "equation_curve", "gear": "gear", "emboss": "emboss", "align": "align", "silhouette_split": "silhouette_split", "deformation": "deformation",
    "mesh_tessellate": "tessellate", "mesh_repair": "mesh_repair", "mesh_reduce": "mesh_reduce", "mesh_remesh": "mesh_remesh",
    "mesh_face_groups": "mesh_face_groups", "mesh_plane_cut": "mesh_plane_cut", "mesh_convert": "mesh_convert", "surface": "surface_extrude",
    "surface_trim": "surface_trim", "surface_untrim": "untrim", "surface_extend": "surface_extend", "surface_stitch": "stitch",
    "surface_unstitch": "unstitch", "canvas": "canvas", "decal": "decal", "standard_part": "standard_part", "external_design": "insert_design",
    "derive": "derive", "sheet_rule": "sheet_rule", "sheet_flange": "flange", "sheet_contour": "contour_flange", "sheet_bend": "sheet_bend",
    "sheet_unfold": "unfold", "sheet_refold": "refold", "sheet_flat_pattern": "flat_pattern",
    "structural_member": "structural_member", "weld_gusset": "gusset", "weld_end_cap": "end_cap", "mold_tool": "mold_tool",
}


class HelixCurve(str):
    """A Helix feature's name; .curve (or .ref) is its curve, {"sketch": <its id>, "curve": "helix"}: the path a sweep, pipe
    or pattern on path takes (d.sweep(..., path=h) takes the name itself too)."""

    def __new__(cls, name, fid):
        s = super().__new__(cls, name)
        s.id = fid
        return s

    @property
    def curve(self):
        return {"sketch": self.id, "curve": "helix"}

    ref = curve


class ProjectedCurve(str):
    """A Projected Curve feature. Pass it as a path, or use ref(index) for one connected curve."""

    def __new__(cls, name, fid, design):
        result = super().__new__(cls, name)
        result.id, result.design = fid, design
        return result

    @property
    def curves(self):
        return next((c["curves"] for c in self.design.curve_features if c["id"] == self.id), [])

    def ref(self, index=0):
        return dict(self.curves[index]["ref"])

    @property
    def curve(self):
        curves = self.curves
        if len(curves) != 1:
            raise ValueError("This projected feature has %d curves; choose one with ref(index)" % len(curves))
        return dict(curves[0]["ref"])


# ---- Strict mode and what each feature call did

_STRICT = [False]   # cc.strict's process-wide default: False | True (errors) | "warnings"


def _strict_mode(mode):
    if mode is None or mode is False or mode == "off":
        return False
    if mode is True or mode == "errors":
        return True
    if mode == "warnings":
        return "warnings"
    raise ValueError('strict is True, False or "warnings", got %r' % (mode,))


def strict(mode=...):
    """Strict mode for every design (d.strict overrides it for one): True, a feature added or edited whose status comes out
    "error" is taken back out (undone: the design as it was) and FeatureFailed raised, naming it and quoting its messages;
    "warnings", a "warning" too; False (the default), it stays in the timeline red, as it always has. preview=True calls are
    never touched. With no argument, says which; with one, sets it and returns what it was."""
    was = _STRICT[0]
    if mode is not ...:
        _STRICT[0] = _strict_mode(mode)
    return was


class FeatureFailed(OpError):
    """A feature that failed in strict mode (cc.strict, d.strict): .feature (its name), .type, .status ("error" | "warning"),
    .messages, .taken_back (how it was taken out: "undone" | "deleted" | "" when it couldn't be, inside a transaction)."""

    def __init__(self, message, feature=None, type=None, status=None, messages=(), taken_back=""):
        super().__init__(message)
        self.feature, self.type, self.status, self.messages, self.taken_back = feature, type, status, list(messages), taken_back


class _State:
    """The bodies and the timeline's statuses at one generation, from d.info() (its quick volumes: BRepGProp's own)."""

    def __init__(self, info):
        self.bodies = {}
        for b in info.get("bodies", []):
            self.bodies[b["id"]] = {"name": b["name"], "volume": b.get("volume") or 0.0, "faces": b.get("faces", 0),
                                    "bbox": b.get("bbox"), "kind": b.get("kind")}
        self.timeline = {f["id"]: f for f in info.get("timeline", [])}


def _bbox_union(boxes):
    boxes = [b for b in boxes if b]
    if not boxes:
        return None
    return [[min(b[0][i] for b in boxes) for i in range(3)], [max(b[1][i] for b in boxes) for i in range(3)]]


def _same_box(a, b, tol=1e-6):
    if a is None or b is None:
        return a is b
    return all(abs(a[k][i] - b[k][i]) <= tol for k in range(2) for i in range(3))


class FeatureSummary(str):
    """What a feature call returns: the feature's name (a str, as before), with what it did. .id, .type, .status ("ok" | "warning"
    | "error" | ...), .messages; .bodies: a row a body it changed ({"id", "name", "before", "after", "diff" (mm3), "faces" (the
    count's change), "bbox" (after)}, before None for a new one, after None for one it took away); .added / .removed (body
    names); .faces (the net change in face count); .volume (the change in all), .bboxes ({body name: bbox after} of every body);
    .broke: later features that were fine before and are errors now; .params: the dimensions it made ({field: parameter}). .details: what the
    feature worked out that is worth knowing (a flange: "walls", where each wall's faces land; a loft: its fit).
    Volumes are d.bodies' quick ones (d.measure(body)["volume"] integrates exactly). repr: one line,
    <Extrude4 ok: Body1 +12.35 mm³ (337.47), +6 faces, z -3.10..13.00>."""

    def __new__(cls, name, **fields):
        s = super().__new__(cls, name)
        s.__dict__.update(fields)
        return s

    def __getnewargs__(self):
        return (str(self),)

    def __getattr__(self, name):
        # A batch returns the name/id immediately. Inspecting the result is a deliberate build checkpoint.
        if name in {"type", "status", "messages", "bodies", "added", "removed", "faces", "volume", "measured", "bboxes", "broke", "details"}:
            resolve = self.__dict__.get("_resolve")
            if resolve is not None:
                resolve()
                return self.__dict__[name]
        raise AttributeError(name)

    @property
    def name(self):
        return str(self)

    @property
    def ok(self):
        return self.status not in ("error", "warning")

    def __repr__(self):
        head = "%s %s" % (str(self), self.status)
        parts = []
        if self.status in ("error", "warning") and self.messages:
            parts.append("; ".join(self.messages))
        for b in self.bodies:
            if b["before"] is None:
                parts.append("%s new %.2f mm³" % (b["name"], b["after"]))
            elif b["after"] is None:
                parts.append("%s gone (was %.2f mm³)" % (b["name"], b["before"]))
            else:
                parts.append("%s %+.2f mm³ (%.2f)" % (b["name"], b["diff"], b["after"]))
        if self.faces:
            parts.append("%+d faces" % self.faces)
        box = _bbox_union([b["bbox"] for b in self.bodies if b["after"] is not None])
        if box:
            z0, z1 = (z if abs(z) >= 0.005 else 0.0 for z in (box[0][2], box[1][2]))   # (no "-0.00" from the box's tolerance)
            parts.append("z %.2f..%.2f" % (z0, z1))
        if not self.bodies and self.status not in ("error",) and self.measured:
            parts.append("no body changed")
        if self.broke:
            parts.append("breaks " + ", ".join(self.broke))
        return "<%s%s>" % (head, (": " + ", ".join(parts)) if parts else "")


def _summary(name, fid, row, before, after, params=None):
    """A FeatureSummary from the states before and after (before None: no body comparison asked for)."""
    rows, faces, added, removed = [], 0, [], []
    if before is not None:
        for bid in list(before.bodies) + [b for b in after.bodies if b not in before.bodies]:
            a, b = before.bodies.get(bid), after.bodies.get(bid)
            if a and b and abs(a["volume"] - b["volume"]) <= 1e-9 * max(1.0, abs(a["volume"])) and a["faces"] == b["faces"] \
                    and _same_box(a["bbox"], b["bbox"]):
                continue
            rows.append({"id": bid, "name": (b or a)["name"], "before": a["volume"] if a else None,
                         "after": b["volume"] if b else None, "diff": (b["volume"] if b else 0.0) - (a["volume"] if a else 0.0),
                         "faces": (b["faces"] if b else 0) - (a["faces"] if a else 0), "bbox": b["bbox"] if b else None})
            faces += rows[-1]["faces"]
            if not a:
                added.append(b["name"])
            if not b:
                removed.append(a["name"])
    broke = []
    if before is not None:
        for f in after.timeline.values():
            was = before.timeline.get(f["id"])
            if f["id"] != fid and f["status"] == "error" and was is not None and was["status"] != "error":
                broke.append(f["name"])
    return FeatureSummary(name, id=fid, type=row.get("type") if row else None, status=row["status"] if row else "missing",
                          messages=list(row.get("messages", [])) if row else [], bodies=rows, added=added, removed=removed,
                          faces=faces, volume=sum(r["diff"] for r in rows), measured=before is not None,
                          bboxes={b["name"]: b["bbox"] for b in after.bodies.values()}, broke=broke, params=dict(params or {}),
                          details=dict(row.get("details") or {}) if row else {})


# d.sheet_check's rules: {rule: (default limit, what it checks)}. Limits are expressions in t (the sheet's thickness) and r
# (the bend's inside radius), or mm. Defaults from common sheet metal practice (laser / punch and press brake shops' design
# guides): holes no smaller than the sheet is thick, 2 T from an edge and from each other, 2 T + R from a bend; flanges at
# least 4 T long outside; reliefs where a bend ends against material, a T wide and a T past the bend.
SHEET_CHECK_RULES = {
    "hole_diameter": ("t", "a round hole's diameter, at least"),
    "slot_width": ("t", "a cut-out's (not round) narrowest width, at least"),
    "tab_width": ("2*t", "the material's width between parts of the outline (a tab, a neck), at least"),
    "hole_edge": ("2*t", "a hole's edge to the part's edge, at least"),
    "hole_hole": ("2*t", "hole edge to hole edge, at least"),
    "hole_bend": ("2*t + r", "a hole's edge to where a bend starts (its tangent line, the flat zone's edge), at least"),
    "flange_length": ("4*t", "a flange's length past its bend, outside (straight + (r + t) tan(angle / 2)), at least"),
    "relief_width": ("t", "a bend relief's width (where a bend ends against material: none at all is an error), at least"),
    "relief_depth": ("t", "how far a bend relief goes past the bend's tangent line, at least"),
    "ear_web": ("2*t", "a hole in an ear: more than half its rim nearer the outline than this"),
}


def _sheet_check_rules(rules):
    """{rule: limit} as stored: expressions as strings, numbers as numbers, None / False: off."""
    out = {}
    for k, v in dict(rules).items():
        if k not in SHEET_CHECK_RULES:
            raise ValueError("no sheet check rule %r (the rules: %s)" % (k, ", ".join(SHEET_CHECK_RULES)))
        if v is None or v is False:
            out[k] = None
        elif isinstance(v, (int, float)) and not isinstance(v, bool):
            out[k] = float(v)
        else:
            out[k] = str(v)
            _linear_limit(k, out[k])   # (said now, not when checked)
    return out


def _linear_limit(rule, expr):
    """A rule's limit as [per t, per r, mm]: it must be linear in t and r."""
    import re

    def value(t, r):
        if isinstance(expr, (int, float)):
            return float(expr)
        text = re.sub(r"\bmm\b", "", str(expr)).strip()
        if not re.fullmatch(r"[\d\s.+\-*/()tr]*", text) or not text:
            raise ValueError("sheet check %r: %r isn't an expression in t and r (or mm)" % (rule, expr))
        return float(eval(text, {"__builtins__": {}}, {"t": t, "r": r}))

    c = value(0.0, 0.0)
    a, b = value(1.0, 0.0) - c, value(0.0, 1.0) - c
    if abs(value(2.0, 3.0) - (2 * a + 3 * b + c)) > 1e-9:
        raise ValueError("sheet check %r: %r must be linear in t and r" % (rule, expr))
    return [a, b, c]


class SheetFindings(list):
    """d.sheet_check's answer: a list of findings (rows), worst first; printed, a line each."""

    def __repr__(self):
        if not self:
            return "<no sheet metal findings>"
        return "\n".join("%-7s %-13s %s: %s (rule %s)" % (r["severity"], r["rule"], r["body"], r["message"], r["expression"])
                         for r in self)

    __str__ = __repr__


class VolumeSteps(dict):
    """d.compare_volumes' answer: {"steps": [{"feature", "expected", "got", "diff", "ok"}], "first_divergence": name or None};
    printed, a table."""

    def __repr__(self):
        lines = ["%-28s %14s %14s %12s  %s" % ("feature", "expected mm³", "got mm³", "diff", "")]
        for r in self["steps"]:
            got = "missing" if r["got"] is None else "%.4f" % r["got"]
            diff = "" if r["diff"] is None else "%+.4f" % r["diff"]
            mark = "ok" if r["ok"] else "<-- first divergence" if r["feature"] == self["first_divergence"] else "off"
            lines.append("%-28s %14.4f %14s %12s  %s" % (r["feature"][:28], r["expected"], got, diff, mark))
        lines.append("first divergence: %s" % (self["first_divergence"] or "none"))
        return "\n".join(lines)

    __str__ = __repr__


class PoseResult(list):
    """What d.pose() says: the pose's paths / joint keys no longer here (a list, as it always was), with .ok (False: the
    way there stopped where a loop couldn't follow), .limited (a limit held something on the way) and .message."""
    ok = True
    limited = False
    message = ""


class ClashList(list):
    """d.interference()'s / d.clearance()'s answer: a list of rows (equal to [] when clean), with .stats (what was looked at and
    how: bodies, pairs by box, same_part / allowed / surfaces / unchanged skipped, cached, apart, contained, exact, mesh,
    failed, threads, seconds), .allowed (allowed pairs, when asked for), .failed ([{"a", "b", "error"}]: pairs the kernel
    couldn't do, left out) and .cancelled."""

    def __init__(self, rows, stats=None, allowed=None, failed=None, cancelled=False):
        super().__init__(rows)
        self.stats = stats or {}
        self.allowed = allowed or []
        self.failed = failed or []
        self.cancelled = cancelled

    def __repr__(self):
        s = self.stats
        tail = ""
        if s:
            tail = "  # %d bodies, %d pairs by box, %d cached, %.2f s" % (s.get("bodies", 0), s.get("pairs", 0), s.get("cached", 0),
                                                                          s.get("seconds", 0))
        if self.failed:
            tail += ", %d failed" % len(self.failed)
        return list.__repr__(self) + tail


class Design:
    """A CleanCAD design document: parameters and a timeline of features. kind: "part" (a .ccd: anything, assemblies too) or
    "assembly" (a .cca: only assembles; inserted designs, joints, joint origins, rigid groups, motion links, construction
    geometry and standard parts as components; everything that models refuses, saying so). Fixed when it's made."""

    def __init__(self, name="Untitled", _doc=None, show=True, kind="part"):
        self._doc = _doc if _doc is not None else _native.Document(name, kind)
        if show and _native.app_available():
            _native.app_show(self._doc)

    @property
    def kind(self):
        """"part" or "assembly"."""
        return self._doc.kind

    @property
    def is_assembly(self):
        return self._doc.kind == "assembly"

    @property
    def read_only(self):
        """True for an inspection snapshot; normal designs retain their existing exclusive reservations."""
        return self._doc.read_only

    @property
    def snapshot_info(self):
        """Inspection's source UUID/path, model/source generations, pending_rebuild flag and position semantics; else None."""
        return json.loads(self._doc.snapshot_info_json())

    def snapshot(self):
        """Freeze the last completed model without reserving this document. No rebuild or worker is created.

        The result supports ordinary Design queries, but cannot be edited, saved, driven or shown. Call on the original
        handle again to refresh; taking a snapshot of a snapshot keeps the same frozen model. Poses are captured positions.
        """
        return Design(_doc=self._doc.snapshot(), show=False)

    def checkpoint(self, label="Checkpoint"):
        """Keep the current definition for session review/restore without building. Last 40 retained; use project
        versions for durable history. Completed operations/batches also capture their starting definition."""
        return self._doc.checkpoint(str(label))

    @property
    def checkpoints(self):
        return json.loads(self._doc.checkpoints_json())

    def changes_since(self, checkpoint):
        """Compare parameters, feature definitions and captured geometry. Explicitly builds historical geometry."""
        return json.loads(self._doc.changes_since_json(int(checkpoint)))

    def restore_checkpoint(self, checkpoint):
        """Restore a session checkpoint as one undoable, journaled edit."""
        self._doc.restore_checkpoint(int(checkpoint))

    def repair_report(self):
        """Root build failures, declared dependencies, affected features and resolvable/lost reference fields.
        Inspects current results without editing; works on read-only inspection snapshots too."""
        return json.loads(self._doc.repair_report_json())

    def assembly_agents(self):
        """Read-only linked-file overview: reservations, unsaved edits and reference status.

        Reads definitions/file versions on the calling/script thread without reserving files or rebuilding geometry.
        Shown and agent-owned files include current dirty flags. Linked structure below this file comes from saved
        files, so an agent's unfinished edits never get mistaken for a saved update. Snapshots support this too.
        """
        from . import app
        metadata = _native.app_open_design_metadata() if app.available() else "[]"
        return json.loads(self._doc.assembly_agents_json(metadata))

    @property
    def checks(self):
        """Saved design requirements. Numeric bounds use mm, degrees and grams."""
        return json.loads(self._doc.design_checks_json())["rules"]

    @property
    def check_results(self):
        """Background results with state/generation/stale; never waits for a rebuild or claims a document."""
        return json.loads(self._doc.check_results_json())

    def automatic_checks(self, enabled=True):
        """Opt into background checks after completed rebuilds. Intermediate requests coalesce; no edits are blocked."""
        settings = json.loads(self._doc.design_checks_json())
        settings["automatic"] = bool(enabled)
        self._op("design.extra", key="design_checks", value=settings, label="Automatic design checks")

    def add_check(self, name, kind, **fields):
        """Create or replace a named requirement: parameter, mass, distance, clearance, fixed_geometry,
        joint_reachable. Numeric checks need min and/or max. Checks are saved/undoable; automatic execution is opt-in.
        Fixed geometry records a local B-rep/mesh baseline. Joint reach is kinematic and uses a copy of captured poses.
        """
        rule = dict(fields, name=str(name), kind=str(kind))
        if kind == "fixed_geometry":
            rule["body"] = self.body(rule["body"])["id"]
            if "fingerprint" not in rule:
                rule["fingerprint"] = self._doc.geometry_fingerprint(rule["body"])
        if kind == "mass" and "bodies" in rule:
            rule["bodies"] = [self.body(b)["id"] for b in rule["bodies"]]
        if kind == "clearance":
            for side in ("a", "b"):
                value = str(rule[side])
                rule[side] = value if "@" in value else self.body(value)["id"]
        if kind == "distance":
            for side in ("a", "b"):
                value = rule[side]
                if isinstance(value, str):
                    rule[side] = {"body": value if "@" in value else self.body(value)["id"]}
                else:
                    ref = _ref1(value)
                    rule[side] = self.ref(ref) if any(k in ref for k in ("face", "edge", "vertex", "kind")) else ref
        if kind == "joint_reachable":
            value = str(rule["joint"])
            if "@" not in value:
                try:
                    feature = self._feature(value)
                    if feature["type"] == "joint": value = feature["id"]
                except (ValueError, KeyError):
                    pass
            rule["joint"] = value
        settings = json.loads(self._doc.design_checks_json())
        entries = settings["rules"]
        for i, old in enumerate(entries):
            if old["name"] == rule["name"]:
                entries[i] = rule
                break
        else:
            entries.append(rule)
        self._op("design.extra", key="design_checks", value=settings, label="Set check " + str(name))
        return rule

    def remove_check(self, name):
        settings = json.loads(self._doc.design_checks_json())
        settings["rules"] = [r for r in settings["rules"] if r["name"] != str(name)]
        self._op("design.extra", key="design_checks", value=settings, label="Remove check " + str(name))

    def run_checks(self):
        """Evaluate the saved requirements synchronously on the calling/script thread, without changing the model."""
        return json.loads(self._doc.run_checks_json())

    def request_checks(self):
        """Queue a background run even when automatic checks are off; poll check_results for completion."""
        self._doc.request_checks()

    def repair_reference(self, feature, pointer, replacement, *, preview=False):
        """Replace one geometric reference (e.g. '/edges/0' from repair_report). A stored d.ref(...) reference is
        preferred. preview=True builds the proposed model and returns its diagnostic report without committing.
        Applied repairs use the ordinary feature.edit operation, so save, undo and crash recovery work normally."""
        return json.loads(self._doc.repair_reference_json(str(feature), str(pointer), json.dumps(_ref1(replacement)), bool(preview)))

    @property
    def extension(self):
        """What its file is: ".ccd" (a part) or ".cca" (an assembly)."""
        return ".cca" if self.is_assembly else ".ccd"

    # ---- plumbing
    def _op(self, op, **args):
        batch = self.__dict__.get("_batch")
        if batch is not None and batch._failed:
            raise OpError("this batch was aborted; leave the batch before making more changes")
        result = json.loads(self._doc.apply(op, json.dumps(args)))
        if batch is not None:
            batch.ops += 1
        return result

    def _definition(self):
        return json.loads(self._doc.definition_json())

    def _metadata(self):
        """Definition metadata, without stored shapes or sketch/feature data. Never waits for regeneration."""
        return json.loads(self._doc.definition_json(False))

    @property
    def display_units(self):
        """UI length units (mm, cm, m, in or ft). Python numeric geometry remains in millimetres."""
        value = self._metadata().get("extras", {}).get("display_units", "mm")
        return value if value in ("mm", "cm", "m", "in", "ft") else "mm"

    @display_units.setter
    def display_units(self, value):
        value = str(value).strip().lower()
        if value not in ("mm", "cm", "m", "in", "ft"):
            raise ValueError("length units must be mm, cm, m, in or ft")
        if value != self.display_units:
            self._op("design.extra", key="display_units", value=value, label="Change length units")

    def _features(self, *types):
        return json.loads(self._doc.features_json(list(types)))

    def _feature(self, ref, sketch=False, data=True):
        """By id, else by name. A sketch may share a name with another feature (each kind's names are unique, as
        Fusion's): the other feature, or the sketch where one is wanted (sketch=True); else whichever there is."""
        f = json.loads(self._doc.feature_json(ref, bool(sketch), bool(data)))
        if f is not None:
            return f
        raise KeyError("no feature %r" % (ref,))

    @staticmethod
    def _ref(x):
        if isinstance(x, Sketch):
            return x.id
        return x

    # ---- parameters
    def param(self, name, expression, comment="", unit=None):
        """Add a user parameter. unit: 'length' | 'angle' | 'unitless'; guessed if omitted:
        from the units written in the expression, else from the parameters it uses, else
        unitless ('n', 4)."""
        expr = _ex(expression)
        if unit is None:
            unit = self._guess_unit(expr)
        self._op("param.add", name=name, expression=expr, unit=unit, comment=comment)
        return name

    def eval(self, expression, unit="length"):
        """An expression's value with the current parameters, in mm / rad / plain."""
        return self._doc.evaluate(_ex(expression), unit)

    def _guess_unit(self, expr):
        if re.search(r"[0-9.)\s]" + _LENGTH_UNITS + r"\b", " " + expr):
            return "length"
        if re.search(r"[0-9.)\s]" + _ANGLE_UNITS + r"\b", " " + expr):
            return "angle"
        params = {p["name"]: p["unit"] for p in self.parameters()}
        for name in re.findall(r"[A-Za-z_][A-Za-z0-9_]*", expr):
            if name in params:
                return params[name]
        return "unitless"

    def set(self, **params):
        """Change parameter expressions: d.set(w="60 mm", n=6). One undo step."""
        with self.transaction("Change " + ", ".join(params)):
            self._doc.hold_regen()
            try:
                for name, expr in params.items():
                    self._op("param.set", name=name, expression=_ex(expr))
            finally:
                self._doc.release_regen()

    # ---- Named views, timeline groups, no history
    @property
    def named_views(self):
        """Views saved with the design: [{"name", "target", "yaw", "pitch", "distance"}]. In the window: cc.app.save_view(name), cc.app.view(name)."""
        return self._metadata().get("namedViews", [])

    def save_view(self, name, yaw=-45, pitch=30, target=(0, 0, 0), distance=100):
        self._op("view.save", name=name, yaw=float(yaw), pitch=float(pitch), target=[float(v) for v in target], distance=float(distance))

    def delete_view(self, name):
        self._op("view.delete", name=name)

    def timeline_group(self, name=None, features=(), collapsed=False):
        """Features side by side on the timeline, together (SolidWorks' tree folder). Returns its id."""
        args = {"features": [self._feature(self._ref(f))["id"] for f in features], "collapsed": bool(collapsed)}
        if name:
            args["name"] = name
        return self._op("timeline.group", **args)["id"]

    @property
    def timeline_groups(self):
        """[{"id", "name", "features": [names], "collapsed"}]"""
        definition = self._metadata()
        names = {f["id"]: f["name"] for f in definition["features"]}
        return [{"id": g["id"], "name": g["name"], "features": [names.get(x, x) for x in g["features"]], "collapsed": g.get("collapsed", False)} for g in definition.get("timelineGroups", [])]

    def collapse_group(self, group, collapsed=True):
        self._op("timeline.group_set", group=group, collapsed=bool(collapsed))

    def ungroup(self, group):
        self._op("timeline.ungroup", group=group)

    def flatten(self):
        """Fusion's Do Not Capture Design History: the bodies as they are, the timeline gone, and what's done after this builds on them. User parameters keep their values. Undo brings it all back."""
        self._op("design.flatten")

    # ---- Weldments and mould tools (SolidWorks'; core/doc/src/features/Weldment.cpp)
    def structural_member(self, name=None, curves=None, profile="square_tube", width=None, height=None, thickness=None, flange=None, corner="miter", rotation=None,
                          trim=None, after=None, preview=False):
        """A section along sketch lines, one body a line, trimmed where they meet. profile: square_tube, rect_tube, pipe, round_bar, flat_bar, angle, channel, i_beam.
        width; height (default width); thickness: the wall; flange: an I beam's or channel's (default thickness). corner: miter, butt (the first runs through), none.
        trim: other members (features or bodies) these stop against: legs drawn up to the top frame's lines end under it."""
        data = {"curves": self._curves(curves), "profile": profile, "width": _ex(width), "corner": corner}
        if trim is not None:
            out = []
            for t in ([trim] if isinstance(trim, (str, dict)) else list(trim)):
                key = t["id"] if isinstance(t, dict) else str(t)
                try:
                    out.append(self._feature(key)["id"])
                except Exception:
                    out.append(self.body(key)["id"])
            data["trim"] = out
        for key, value in (("height", height), ("thickness", thickness), ("flange", flange), ("rotation", rotation)):
            if value is not None:
                data[key] = _ex(value)
        return self._feature_result(self._add_feature("structural_member", name, data, after, preview), preview)

    def cut_list(self):
        """What to cut: [{"profile", "length", "quantity", "bodies"}], the same section and length together, longest first."""
        rows = {}
        for m in json.loads(self._doc.cut_list_json()):
            key = (m["profile"], round(m["length"], 3))
            row = rows.setdefault(key, {"profile": m["profile"], "length": m["length"], "quantity": 0, "bodies": []})
            row["quantity"] += 1
            row["bodies"].append(m["body"])
        return sorted(rows.values(), key=lambda r: (r["profile"], -r["length"]))

    def gusset(self, name=None, a=None, b=None, leg1=None, leg2=None, thickness=None, after=None, preview=False):
        """A triangular plate in the corner where two flat faces meet, midway along them."""
        data = {"a": [_ref1(a)], "b": [_ref1(b)], "leg1": _ex(leg1), "thickness": _ex(thickness)}
        if leg2 is not None:
            data["leg2"] = _ex(leg2)
        return self._feature_result(self._add_feature("weld_gusset", name, data, after, preview), preview)

    def end_cap(self, name=None, face=None, thickness=None, after=None, preview=False):
        """A plate closing a member's flat end, out from it."""
        data = {"face": [_ref1(face)], "thickness": _ex(thickness)}
        return self._feature_result(self._add_feature("weld_end_cap", name, data, after, preview), preview)

    def mold_tool(self, name=None, body=None, margin=None, pull=None, shrink=None, parting=None, after=None, preview=False):
        """A block round a body, with the body (grown by shrink: 1.006 is 0.6%) taken out of it, split across the pull (default Z) into two. parting: where along the pull
        (default through the body's middle). The body itself stays."""
        data = {"body": self.body(body if isinstance(body, str) else body["id"])["id"], "margin": _ex(margin)}
        if pull is not None:
            data["pull"] = self._target(pull)
        if shrink is not None:
            data["shrink"] = _ex(shrink)
        if parting is not None:
            data["parting"] = _ex(parting)
        return self._feature_result(self._add_feature("mold_tool", name, data, after, preview), preview)

    def undercuts(self, body, pull="Z"):
        """Which way each face of a body comes out of a mould: {"cavity", "core", "either", "undercut"}: topology indices. "undercut" can't, either way."""
        axes = {"X": (1, 0, 0), "Y": (0, 1, 0), "Z": (0, 0, 1)}
        x, y, z = axes[pull] if isinstance(pull, str) else pull
        return json.loads(self._doc.mold_analysis(self.body(body if isinstance(body, str) else body["id"])["id"], float(x), float(y), float(z)))

    # ---- SolidWorks' words for what's here under Fusion's
    def global_variable(self, name, expression, comment=""):
        """A user parameter."""
        return self.param(name, expression, comment)

    @property
    def global_variables(self):
        return {p["name"]: p["value"] for p in self.parameters(user_only=True)}

    def equation(self, name, expression):
        """A parameter's expression: any dimension's (s.dimensions has their names), in terms of others. The same as d.set."""
        self.set(**{name: expression})

    @property
    def equations(self):
        """The parameters that are worked out from others: [{"name", "expression", "value"}]."""
        rows = []
        known = {p["name"] for p in self.parameters()}
        for p in self.parameters():
            words = set(re.findall(r"[A-Za-z_][A-Za-z_0-9]*", p["expression"]))
            if words & (known - {p["name"]}):
                rows.append({"name": p["name"], "expression": p["expression"], "value": p["value"]})
        return rows

    def mate(self, name=None, kind="coincident", a=None, b=None, distance=None, flip=False, angle=None, after=None, preview=False, more=None):
        """A SolidWorks mate, as the joint it comes to. coincident: two flat faces, together (a planar joint); distance: the same, that far apart; concentric: two round faces or
        edges on one axis (cylindrical); lock: two occurrences, where they stand (rigid). flip: the faces the same way, rather than facing. parallel: two flat faces' normals
        in line (as they stand: facing or not); perpendicular / angle (angle=): the angle between their normals; tangent: a flat face and a cylinder touching. These four start
        from where the parts are, the nearest pose that holds, and stay free otherwise (4 or 5 values). Symmetric, width, path, cam refuse and say what to use; gear and rack
        mates are d.motion_link.
        more=[(kind, a, b), (kind, a, b, {"distance": ..., "flip": ..., "angle": ...}), ...]: further mates between the same parts in this
        one feature (SolidWorks' PropertyManager kept open; the Mate dialog's Add Mate), each a joint of its own ("<id>#m<k>")."""
        if more:
            def data_of(k, ma, mb, opts):
                self.__dict__["_capture"] = got = []
                try:
                    self.mate(None, k, ma, mb, **opts)
                finally:
                    self.__dict__.pop("_capture", None)
                return got[0]
            first = data_of(kind, a, b, {"distance": distance, "flip": flip, "angle": angle})
            first["more"] = [data_of(m[0], m[1], m[2], dict(m[3]) if len(m) > 3 else {}) for m in more]
            return self._add_feature("joint", name, first, after, preview)
        if kind in ("coincident", "distance"):
            if kind == "distance" and distance is None:
                raise ValueError("a distance mate needs its distance")
            return self.joint(name, "planar", a, b, offset=distance, flip=not flip, after=after, preview=preview)
        if kind == "concentric":
            return self.joint(name, "cylindrical", a, b, flip=flip, after=after, preview=preview)
        if kind == "lock":
            return self.as_built_joint(name, "rigid", a, b, origin=self.origin(point=(0, 0, 0)), after=after, preview=preview)
        if kind == "parallel":
            return self._mate_joint(name, "parallel", a, b, {} if not flip else {"flip": True}, after, preview)
        if kind in ("perpendicular", "angle"):
            if kind == "angle" and angle is None:
                raise ValueError("an angle mate needs its angle")
            return self._mate_joint(name, "angle", a, b, {"tilt": _ex("90 deg" if kind == "perpendicular" else angle), "flip": not flip}, after, preview)
        if kind == "tangent":
            # A flat face and a round one, either way round: b is the round one.
            ra, rb = self._round_radius(a), self._round_radius(b)
            if ra is not None and rb is None:
                a, b, ra, rb = b, a, rb, ra
            if rb is None:
                raise ValueError("a tangent mate takes a flat face and a cylinder")
            return self._mate_joint(name, "tangent", a, b, {"radius": rb, "flip": bool(flip)}, after, preview)
        if kind in ("symmetric", "width", "path", "cam", "screw", "gear", "rack_pinion"):
            raise ValueError("there's no %s mate yet: use a joint for what it allows (d.joint), or d.motion_link for gears, racks and screws" % kind)
        raise ValueError("kind: coincident, distance, concentric or lock")

    def _mate_joint(self, name, type_, a, b, extra, after, preview):
        data = {"type": type_, "a": self._side(a), "b": self._side(b)}
        data.update(extra)
        return self._add_feature("joint", name, data, after=after, preview=preview)

    def _round_radius(self, item):
        """A cylinder face's radius (an Element, or the occurrence and one), else None."""
        e = item[1] if isinstance(item, tuple) and len(item) == 2 and isinstance(item[0], str) else item
        if isinstance(e, Selection):
            e = e.first
        r = e.get("r") if hasattr(e, "get") else None
        kind = e.get("type") if hasattr(e, "get") else None
        return float(r) if r is not None and kind == "cylinder" else None

    # ---- Drawings (cleancad/drawing.py)
    def drawing(self, name=None, size="A3", orientation="landscape", scale=None, projection="third"):
        """A new sheet, or the sheet of that name if there is one. size: A0 to A4, ANSI A to E, Letter, Tabloid, or (w, h) in mm; scale: None to have it chosen; projection:
        third or first angle."""
        from .drawing import Drawing
        for s in self._metadata().get("drawings", []):
            if s["name"] == name or s["id"] == name:
                return Drawing(self, s["id"])
        data = {"size": list(size) if isinstance(size, (list, tuple)) else size, "orientation": orientation, "projection": projection, "views": [], "dimensions": [], "notes": []}
        if scale is not None:
            data["scale"] = float(scale)
        args = {"data": data}
        if name:
            args["name"] = name
        return Drawing(self, self._op("drawing.add", **args)["id"])

    @property
    def drawings(self):
        from .drawing import Drawing
        return [Drawing(self, s["id"]) for s in self._metadata().get("drawings", [])]

    def bom(self):
        """What the design is made of: [{"item", "name", "quantity", "kind": "component" | "body", "material", "volume", "mass", "total_mass"}], components first."""
        return json.loads(self._doc.bom_json())

    def export_bom(self, path):
        """The bill of materials as CSV."""
        import csv
        with open(path, "w", newline="", encoding="utf-8") as f:
            w = csv.writer(f)
            w.writerow(["Item", "Part", "Quantity", "Material", "Volume mm3", "Mass g", "Total mass g"])
            for r in self.bom():
                w.writerow([r["item"], r["name"], r["quantity"], r["material"], "%.3f" % r["volume"], "%.3f" % r["mass"], "%.3f" % r["total_mass"]])
        return os.fspath(path)

    # ---- Configurations (SolidWorks'): one design, several sets of values
    def _feature_ids(self, suppress):
        if suppress is None:
            return None
        if not isinstance(suppress, dict):
            suppress = {f: True for f in suppress}
        return {self._feature(self._ref(f))["id"]: bool(on) for f, on in suppress.items()}

    def configuration(self, name, params=None, suppress=None, description=None, activate=False, branch=...):
        """Adds a configuration, or changes one. params: {parameter: value}; suppress: {feature: True / False} (or a list: suppressed). Every
        configuration has the same columns, so what you name here the others hold at the model's present value. The first one added also makes
        "Default", which is the model as it is. Returns its name."""
        args = {"name": name}
        if params is not None:
            args["params"] = {k: _ex(v) for k, v in params.items()}
        ids = self._feature_ids(suppress)
        if ids is not None:
            args["suppress"] = ids
        if description is not None:
            args["description"] = description
        if branch is not ...:   # a timeline branch it builds (d.branch); None: the main timeline
            args["branch"] = branch or ""
        known = [c["name"] for c in self.configurations]
        self._op("config.set" if name in known else "config.add", **args)
        if activate:
            self.activate_configuration(name)
        return name

    def activate_configuration(self, name):
        """The model takes that configuration's values. What you changed in the one you leave stays with it."""
        self._op("config.activate", name=name)

    @property
    def active_configuration(self):
        return self._doc.active_configuration

    @property
    def configurations(self):
        """[{"name", "description", "params": {parameter: expression}, "suppressed": {feature name: bool}}]"""
        definition = self._metadata()
        names = {f["id"]: f["name"] for f in definition["features"]}
        branches = {b["id"]: b["name"] for b in definition.get("branches", [])}
        return [{"name": c["name"], "description": c.get("description", ""), "params": dict(c.get("params", {})),
                 "suppressed": {names.get(k, k): v for k, v in c.get("suppressed", {}).items()},
                 "branch": branches.get(c.get("branch", ""))} for c in definition.get("configurations", [])]

    # ---- Branches of the timeline: configurations that differ by what they add
    def branch(self, name, after=..., configuration=None):
        """A branch of the timeline off the main one, after a feature (default: the end of the main timeline, where the marker
        is; None: the start), with a configuration that builds it (named `configuration`, default the branch's name; made if
        it isn't there), activated: what's added from here on is the branch's only. The main timeline up to the point isn't
        copied. Returns {"id", "name", "configuration"}."""
        args = {"name": name}
        if after is not ...:
            args["after"] = None if after is None else self._feature(self._ref(after))["id"]
        if configuration:
            args["configuration"] = configuration
        return self._op("branch.create", **args)

    @property
    def branches(self):
        """[{"id", "name", "after" (the main feature it comes off after, by name; None: the start), "features": [names],
        "configurations": [names]}]"""
        definition = self._metadata()
        names = {f["id"]: f["name"] for f in definition["features"]}
        out = []
        for b in definition.get("branches", []):
            out.append({"id": b["id"], "name": b["name"], "after": names.get(b.get("after")) if b.get("after") else None,
                        "features": [f["name"] for f in definition["features"] if f.get("branch") == b["id"]],
                        "configurations": [c["name"] for c in definition.get("configurations", []) if c.get("branch") == b["id"]]})
        return out

    def rename_branch(self, branch, name):
        self._op("branch.rename", branch=branch, name=name)

    def delete_branch(self, branch):
        """The branch's features go; its configurations build the main timeline again."""
        self._op("branch.delete", branch=branch)

    def rename_configuration(self, name, to):
        self._op("config.rename", name=name, to=to)

    def delete_configuration(self, name):
        self._op("config.delete", name=name)

    def remove_configuration_column(self, column):
        """Takes a parameter or a feature out of the table: the model keeps what it has now."""
        configurations = self.configurations
        if not configurations:
            raise ValueError("no configurations")
        self._op("config.set", name=configurations[0]["name"], remove=[self._ref(column)])

    def export_design_table(self, path):
        """The table as CSV (opens in any spreadsheet): a row each; columns "Configuration", "$DESCRIPTION", each parameter's name, and "$STATE@feature" holding
        S for suppressed and U for not, as SolidWorks' design tables have it."""
        import csv
        rows = self.configurations
        params = sorted({k for c in rows for k in c["params"]})
        features = sorted({k for c in rows for k in c["suppressed"]})
        with open(path, "w", newline="", encoding="utf-8") as f:
            w = csv.writer(f)
            w.writerow(["Configuration", "$DESCRIPTION"] + params + ["$STATE@" + n for n in features])
            for c in rows:
                w.writerow([c["name"], c["description"]] + [c["params"].get(p, "") for p in params] + ["S" if c["suppressed"].get(n) else "U" for n in features])
        return os.fspath(path)

    def import_design_table(self, path):
        """Reads such a table: rows add or change configurations, one undo step, and what isn't mentioned stays. A wrong cell refuses all of it, naming the cell.
        Returns the names of the rows."""
        import csv
        with open(path, newline="", encoding="utf-8-sig") as f:
            reader = csv.reader(f)
            try:
                header = next(reader)
            except StopIteration:
                raise ValueError("%s is empty" % (path,)) from None
            rows = [r for r in reader if any(cell.strip() for cell in r)]
        if not header or header[0].strip().lower() != "configuration":
            raise ValueError('the first column must be "Configuration"')
        names = []
        with self.transaction("Import design table"):
            for line, row in enumerate(rows, 2):
                name = row[0].strip()
                if not name:
                    raise ValueError("row %d has no configuration name" % line)
                params, suppress, description = {}, {}, None
                for title, cell in zip(header[1:], row[1:]):
                    title, cell = title.strip(), cell.strip()
                    if title == "$DESCRIPTION":
                        description = cell
                    elif title.startswith("$STATE@"):
                        if cell.upper() not in ("S", "U", "SUPPRESSED", "UNSUPPRESSED", ""):
                            raise ValueError("row %d, %s: S or U, not %r" % (line, title, cell))
                        if cell:
                            suppress[title[len("$STATE@"):]] = cell.upper().startswith("S")
                    elif cell:
                        params[title] = cell
                try:
                    self.configuration(name, params=params, suppress=suppress, description=description)
                except (OpError, KeyError) as e:
                    raise ValueError("row %d (%s): %s" % (line, name, e)) from None
                names.append(name)
        return names

    def rename_param(self, old, new):
        self._op("param.rename", **{"from": old, "to": new})

    def favorite_param(self, name, on=True):
        """Marks a parameter a favorite (first in the Parameters dialog), or not."""
        self._op("param.favorite", name=name, favorite=bool(on))

    def remove_param(self, name):
        self._op("param.remove", name=name)

    @property
    def params(self):
        """{name: value} in mm / rad / plain numbers (user and model parameters)."""
        return {p["name"]: p["value"] for p in self.parameters()}

    def parameters(self, user_only=False):
        ps = json.loads(self._doc.parameters_json())
        return [p for p in ps if p["user"]] if user_only else ps

    # ---- features
    @property
    def strict(self):
        """This design's strict mode (cc.strict's unless set here): False | True | "warnings". d.strict = None follows cc.strict again."""
        mine = self.__dict__.get("_strict")
        return _STRICT[0] if mine is None else mine

    @strict.setter
    def strict(self, mode):
        self.__dict__["_strict"] = None if mode is None else _strict_mode(mode)

    def _state(self):
        """The bodies and statuses now (waiting for the rebuild), kept by generation: the state after one feature call is the
        next one's before, for free."""
        gen = self._doc.generation
        cached = self.__dict__.get("_state_cache")
        if cached is not None and cached[0] == gen:
            return cached[1]
        state = _State(self.info())
        if self._doc.generation == gen:
            self.__dict__["_state_cache"] = (gen, state)
        return state

    def _settle(self, r, before, depth, action, compare=True):
        """After a feature.add / feature.edit: its summary, and in strict mode a failure taken back out and raised."""
        fid = r["id"]
        batch = self.__dict__.get("_batch")
        if batch is not None:
            return batch.feature(r)
        mode = self.strict
        if not compare and not mode:
            return FeatureSummary(r.get("name") or fid, id=fid, type=None, status=None, messages=[], bodies=[], added=[], removed=[],
                                  faces=0, volume=0.0, measured=False, bboxes={}, broke=[], params=dict(r.get("params") or {}), details={})
        after = self._state()
        row = after.timeline.get(fid)
        name = row["name"] if row else (r.get("name") or fid)
        summary = _summary(name, fid, row, before if compare else None, after, r.get("params"))
        if not mode or summary.status not in (("error", "warning") if mode == "warnings" else ("error",)):
            return summary
        label = "%s %s" % ("Add" if action == "add" else "Edit", name)
        doc = self._doc
        taken = ""
        if not doc.in_transaction and (doc.undo_depth == depth + 1 or (doc.undo_depth == depth and doc.undo_label == label)):
            doc.undo()
            taken = "undone"
        elif action == "add":
            self._op("feature.delete", feature=fid)
            taken = "deleted"
        what = "failed" if summary.status == "error" else "warned"
        said = "; ".join(m.rstrip(". ") for m in summary.messages) or "(no message)"
        if taken:
            tail = "it was taken back out (%s): the design is as it was" % taken
        else:
            tail = "it's left as edited: inside a transaction, which this exception undoes whole if it leaves the with"
        raise FeatureFailed("%s (%s) %s: %s. Strict mode: %s." % (name, summary.type, what, said, tail),
                            feature=name, type=summary.type, status=summary.status, messages=summary.messages, taken_back=taken)

    def _add_feature(self, type_, name, data, after=None, preview=False):
        captured = self.__dict__.get("_capture")
        if captured is not None:   # (d.mate's more=: the data each mate comes to, nothing added)
            captured.append(data)
            return None
        args = {"type": type_, "data": data}
        if name:
            args["name"] = name
        if after is not None:
            args["after"] = self._ref(after)
        if preview:
            return self.preview("feature.add", **args)
        compare = type_ != "sketch"   # (a sketch changes no body: no need to wait for the rebuild unless strict)
        before = self._state() if compare and self.__dict__.get("_batch") is None else None
        depth = self._doc.undo_depth
        r = self._op("feature.add", **args)
        r["summary"] = self._settle(r, before, depth, "add", compare)
        return r

    def feature(self, type, name=None, after=None, preview=False, **data):
        """Any feature, by its type and its op's own data (the schema's in the header of its file in core/doc/src/features/;
        cc.feature_types() lists them). The friendly methods are this with the data worked out for you."""
        return self._feature_result(self._add_feature(type, name, data, after, preview), preview)

    def deformation(self, name, *, kind, **options):
        """Create a joint-driven spring/cable mesh; see cleancad.deformation.spring/cable."""
        from .deformation import create
        return create(self, name, kind=kind, **options)

    def tendon(self, name, *, path, material="Dyneema 0.8", **options):
        """Create a saved tendon route and swept body; see cleancad.tendon.create."""
        from .tendon import create
        return create(self, name, path=path, material=material, **options)

    def preview(self, op, **args):
        """What an op would build, without committing it (no undo step, no journal): the
        result as d.info() gives it. Feature calls take preview=True for the same."""
        return json.loads(self._doc.preview_json(op, json.dumps(args)))

    # ---- topology, queries, references
    def topology(self, body):
        """{'faces': [...], 'edges': [...]} of a body: geometry and persistent names."""
        return json.loads(self._doc.topology_json(self.body(body)["id"]))

    def _elements(self, body, kind, seams=False, occurrence=None):
        bodies = [self.body(body)] if body is not None else json.loads(self._doc.body_index_json())
        paths = {}
        if occurrence is not None:
            rows = self.occurrences
            matches = [o for o in rows if str(occurrence) in (o["path"], o["name"])]
            if len(matches) != 1:
                raise ValueError("choose one unambiguous occurrence: %s" % occurrence)
            root = matches[0]["path"]
            for o in rows:
                if o["path"] == root or o["path"].startswith(root + "/"):
                    paths.setdefault(o["component"], []).append(o["path"])
            bodies = [b for b in bodies if b.get("owner", "") in paths]
        out = Selection()
        gen = self._doc.generation
        for b in bodies:
            t = json.loads(self._doc.topology_json(b["id"]))
            for e in t[kind + "s"]:
                if e.get("seam") and not seams:
                    continue
                el = Element(e)
                el["body"] = b["id"]
                el["kind"] = kind
                if occurrence is not None:
                    el["occurrence"] = str(occurrence)
                # What it was taken from: a feature added since may renumber the faces (a hole, a mirror), and the
                # same topo index would then be another face (a sketch on "the top" landed on a side).
                el._design, el._gen = self, gen
                for path in paths.get(b.get("owner", ""), [None]):
                    placed = Element(el)
                    placed._design, placed._gen = self, gen
                    if path is not None:
                        placed["occurrence"] = path
                    out.append(placed)
        return out

    def _refresh(self, el):
        """An Element taken before the model last changed, as it is now: the same face / edge by its persistent names
        (faces) or key (edges), else by where it is; gone: an error saying so (not another face by the old number)."""
        gen = self._doc.generation
        cache = self.__dict__.setdefault("_topo_cache", {})
        if cache.get("gen") != gen:
            cache.clear()
            cache["gen"] = gen
        try:
            if el["body"] not in cache:   # (many Elements of one body: one fetch)
                cache[el["body"]] = json.loads(self._doc.topology_json(el["body"]))
            t = cache[el["body"]]
        except Exception:
            return el
        now = t.get(el["kind"] + "s", [])
        def same_names(e):
            if el["kind"] == "face":
                return bool(el.get("names")) and sorted(e.get("names", [])) == sorted(el["names"])
            return bool(el.get("key")) and e.get("key") == el["key"]
        def same_place(e):
            tol = 1e-6 * max(1.0, abs(el.get("size") or 0))
            return e.get("type") == el.get("type") and math.dist(e["c"], el["c"]) < 1e-6 * max(1.0, max(map(abs, el["c"]))) \
                and abs((e.get("size") or 0) - (el.get("size") or 0)) <= tol
        topo = el["topo"]
        if 0 <= topo < len(now) and now[topo].get("topo", topo) == topo and (same_names(now[topo]) or same_place(now[topo])):
            return el
        for match in (same_names, same_place):
            found = [e for e in now if match(e)]
            if len(found) == 1:
                fresh = Element(found[0])
                for k in ("body", "kind", "occurrence"):
                    if k in el:
                        fresh[k] = el[k]
                fresh._design, fresh._gen = self, self._doc.generation
                return fresh
        raise ValueError("%r was taken before the model changed and isn't there now: query it again (d.faces() / d.edges())" % (el,))

    def faces(self, body=None, occurrence=None):
        """Faces of a body (or of every body) as a Selection to filter, in its component's
        coordinates. occurrence: which placement of it you mean (a joint or a feature in another
        component takes it from here)."""
        return self._elements(body, "face", occurrence=occurrence)

    def edges(self, body=None, seams=False, occurrence=None):
        """Edges of a body (or of every body) as a Selection to filter (seams of closed faces
        only with seams=True). occurrence: as faces'."""
        return self._elements(body, "edge", seams, occurrence)

    def _clash_objects(self, bodies):
        wanted = []
        ids = {b["id"] for b in json.loads(self._doc.body_index_json())} if bodies else set()
        for b in bodies or []:
            if isinstance(b, dict):
                b = b.get("id") or b.get("body")
            wanted.append(b if "@" in str(b) or b in ids else self.body(b)["id"])
        return wanted

    def interference(self, bodies=None, within_parts=False, allowed=False, changed_only=False, exact=True, threads=None,
                     min_volume=1e-6):
        """Where bodies overlap: [{'a', 'b', 'volume', 'method', 'cached'}], the biggest first; a and b are bodies
        ("<body>@<occurrence path>" for one placed). All of them, or these (names, ids); faces that only touch don't count.
        Nothing changes. A ClashList: .stats, .failed (pairs the kernel couldn't do, named), .allowed.
        Boxes first, then the triangles prove most near pairs apart (or one inside the other: method "contained", its exact
        volume), then an exact boolean for those that touch or cross (method "exact"), on all cores; a mesh body by its
        triangles only (method "mesh", approximate; an open one: volume None). Skipped: bodies of one inserted / imported
        part against each other (a bought servo's screws in its case) unless within_parts; allowed overlaps (d.allow_overlap)
        unless allowed=True (then in .allowed, apart). Each pair's answer is kept (its two shapes and where one stands from
        the other): unchanged pairs come back at once ('cached'); changed_only=True looks only at pairs with a body changed
        or moved since this design's last check. exact=False: B-rep pairs by their triangles too (fast, approximate)."""
        opts = {"within_parts": bool(within_parts), "allowed": bool(allowed), "changed_only": bool(changed_only),
                "exact": bool(exact), "threads": int(threads or 0), "min_volume": float(min_volume)}
        r = json.loads(self._doc.interference_json(json.dumps(self._clash_objects(bodies)), json.dumps(opts)))
        return ClashList(r["hits"], r["stats"], r["allowed"], r["failed"], r["cancelled"])

    def clearance(self, bodies=None, min_gap=None, closest=10, curves=None, polylines=None, of=None, within_parts=False,
                  allowed=False, exact=True, threads=None, penetration_step=0):
        """How near things come: [{'a', 'b', 'distance', 'a_point', 'b_point', 'method', 'contact', 'cached'}], nearest first.
        min_gap (mm): every pair nearer than it; else the `closest` nearest pairs. distance is between surfaces (less a
        polyline's radius); touching 0, overlapping negative (how deep, from triangle corners: 'contact' "overlapping",
        'depth'), one wholly inside the other 'contact' "inside". method "exact" (BRepExtrema on the faces / edges the
        triangles say are nearest) when both sides are B-rep or polylines and exact, else "mesh" (a mesh body's own
        triangles). Things: bodies (all, or these), curves (anything d.measure takes: s.ref(curve), edges, faces, a Sketch
        (all its curves), a helix; a list, or {name: item} to name them) and polylines ({name: points (n, 3)} or {name:
        {"points", "radius", "closed"}}: a tendon as a tube). With curves or polylines given, only pairs with one of them
        (of=None; of="all": every pair; of=[names]: pairs with one of these). Same skipping (one part's bodies, allowed
        pairs), cache and threads as interference. A ClashList.

        penetration_step (mm, default 0): opt in to sampling a tube's centreline
        inside solids, reporting negative depth plus radius (method sampled-depth).
        Tessellation locates the deepest candidate, refined against B-rep faces;
        spacing and tessellation can miss narrower/deeper events. Zero retains the
        ordinary centreline distance less radius; it does not measure interior depth.
        """
        extra = []

        def item_of(x):
            if isinstance(x, dict) and "sketch" in x and "curve" in x:
                return {"reference": "sketch:%s/curve:%s" % (self._feature(x["sketch"], sketch=True)["id"], x["curve"])}
            if isinstance(x, str) and x in ("O", "X", "Y", "Z", "XY", "XZ", "YZ"):
                return {"reference": "origin:" + x}
            if isinstance(x, dict) and x.get("kind") == "reference":
                return {"reference": x["id"]}
            r = _ref1(x)
            if "topo" in r:
                out = {"body": self.body(r["body"])["id"], "kind": r["kind"], "topo": r["topo"]}
                if r.get("occurrence"):
                    out["occurrence"] = r["occurrence"]
                return out
            raise ValueError("clearance can't take %r as a curve" % (x,))

        def add_curve(name, x):
            if isinstance(x, Sketch):
                for c in x.curves:
                    extra.append({"name": "%s/%s" % (name, c["id"]), "item": item_of({"sketch": x.id, "curve": c["id"]})})
                return
            if isinstance(x, str) and not isinstance(x, SketchItem):
                h = [h for h in self.helices if str(x) in (h["name"], h["id"])]
                if h:
                    extra.append({"name": name, "item": item_of(h[0]["curve"])})
                    return
            if isinstance(x, (Selection, list, tuple)):
                for k, y in enumerate(x):
                    add_curve("%s.%d" % (name, k + 1), y)
                return
            extra.append({"name": name, "item": item_of(x)})

        if isinstance(curves, dict) and not ("sketch" in curves or "body" in curves or "kind" in curves):
            for name, x in curves.items():
                add_curve(str(name), x)
        elif curves is not None:
            for k, x in enumerate(curves if isinstance(curves, (list, tuple, Selection)) else [curves]):
                add_curve("curve%d" % (k + 1), x)
        if polylines is not None:
            if not isinstance(polylines, dict):
                polylines = {"polyline%d" % (k + 1): p for k, p in enumerate(polylines)}
            for name, p in polylines.items():
                spec = dict(p) if isinstance(p, dict) else {"points": p}
                raw = spec["points"]
                pts = [[float(v) for v in q] for q in (raw.tolist() if hasattr(raw, "tolist") else raw)]
                if spec.get("closed") and len(pts) > 2:
                    pts.append(pts[0])
                extra.append({"name": str(name), "points": pts, "radius": float(spec.get("radius", 0))})
        if of is None:
            of = [e["name"] for e in extra]
        elif of == "all":
            of = []
        else:
            names = {e["name"] for e in extra}
            of = [o if "@" in str(o) or o in names else self.body(o)["id"] for o in of]
        opts = {"min_gap": None if min_gap is None else float(min_gap), "closest": int(closest), "of": of,
                "within_parts": bool(within_parts), "allowed": bool(allowed), "exact": bool(exact), "threads": int(threads or 0),
                "penetration_step": float(penetration_step)}
        r = json.loads(self._doc.clearance_json(json.dumps(self._clash_objects(bodies)), json.dumps(extra), json.dumps(opts)))
        return ClashList(r["rows"], r["stats"], r["allowed"], r["failed"], r["cancelled"])

    def _overlap_side(self, x):
        """One side of an allowed overlap: {"kind": body | occurrence | component, "id", "name"}."""
        if isinstance(x, Placed):
            return {"kind": "occurrence", "id": str(x), "name": getattr(x, "name", None) or str(x)}
        if isinstance(x, dict):
            if x.get("kind") in ("body", "occurrence", "component") and "id" in x:
                return {"kind": x["kind"], "id": x["id"], "name": x.get("name", x["id"])}
            if "volume" in x and "id" in x:
                return {"kind": "body", "id": x["id"], "name": x.get("name", x["id"])}
            if x.get("kind") == "body" and "body" in x:
                bid = x["body"] + ("@" + x["occurrence"] if x.get("occurrence") else "")
                return {"kind": "body", "id": bid, "name": bid}
            raise ValueError("can't allow an overlap of %r" % (x,))
        x = str(x)
        if "@" in x:
            return {"kind": "body", "id": x, "name": x}
        try:
            b = self.body(x)
            return {"kind": "body", "id": b["id"], "name": b["name"]}
        except KeyError:
            pass
        try:
            occ, comps = self.occurrences, self.components
        except Exception:   # noqa: BLE001  (no assembly)
            occ, comps = [], []
        for o in occ:
            if x in (o["path"], o["name"], o.get("id")):
                return {"kind": "occurrence", "id": o["path"], "name": o["name"]}
        for c in comps:
            if c["id"] and x in (c["id"], c["name"]):
                return {"kind": "component", "id": c["id"], "name": c["name"]}
        raise KeyError("no body, occurrence or component %r" % (x,))

    @staticmethod
    def _overlap_pair(r):
        return {(r["a"]["kind"], r["a"]["id"]), (r["b"]["kind"], r["b"]["id"])}

    def allow_overlap(self, a, b, reason=""):
        """Lets a and b overlap: d.interference() leaves the pair out (d.clearance() too), so a clean design's answer is
        empty. a, b: bodies (names, ids, "<body>@<path>", one of d.bodies), occurrences (a Placed, a path, its name: every
        body in it and in what's nested in it) or components (id or name: every placement of it). Kept with the design
        (extras "allowed_overlaps": saved, one undo step). Returns the list as it is now (d.allowed_overlaps)."""
        row = {"a": self._overlap_side(a), "b": self._overlap_side(b), "reason": str(reason or "")}
        rows = [r for r in self.allowed_overlaps if self._overlap_pair(r) != self._overlap_pair(row)]
        rows.append(row)
        self._op("design.extra", key="allowed_overlaps", value=rows, label="Allow overlap")
        return self.allowed_overlaps

    @property
    def allowed_overlaps(self):
        """[{"a": {"kind", "id", "name"}, "b": ..., "reason"}]: the overlaps d.allow_overlap allowed."""
        ex = self._metadata().get("extras") or {}
        return json.loads(json.dumps(ex.get("allowed_overlaps") or []))

    def remove_allowed_overlap(self, a, b=None):
        """Takes an allowed overlap back: by its index in d.allowed_overlaps, or by its two sides. Returns what's left."""
        rows = self.allowed_overlaps
        if b is None and isinstance(a, int):
            if not 0 <= a < len(rows):
                raise IndexError("no allowed overlap %d" % a)
            rows.pop(a)
        else:
            want = self._overlap_pair({"a": self._overlap_side(a), "b": self._overlap_side(b)})
            keep = [r for r in rows if self._overlap_pair(r) != want]
            if len(keep) == len(rows):
                raise KeyError("%r / %r isn't an allowed overlap" % (a, b))
            rows = keep
        self._op("design.extra", key="allowed_overlaps", value=rows or None, label="Remove allowed overlap")
        return self.allowed_overlaps

    def section(self, name=None, plane="XZ", offset=0, flip=False, zones=None, method=None):
        """A section analysis: the model seen cut by a plane ("XY", a construction plane, a flat
        face), `offset` mm along its normal; what's on the side the normal points to goes, or with
        flip the other. No feature; see cc/doc/Section.h. Returns its id.
        Zonal (SolidWorks'): plane a list of planes (or method="zonal"), offset one for all or a list, zones the zones
        taken away, each a '+' / '-' a plane ('+': the side its normal points to): d.section("Z", ["XZ", "YZ"], zones=["++"])."""
        zonal = method == "zonal" or (method is None and isinstance(plane, list))
        if zonal:
            args = {"method": "zonal", "planes": self._section_planes(plane, offset)}
            if zones is not None:
                args["zones"] = [str(z) for z in zones]
        else:
            if method not in (None, "planar"):
                raise ValueError("method: 'planar' or 'zonal'")
            args = {"plane": self._section_plane(plane), "offset": float(offset), "flip": bool(flip)}
        if name:
            args["name"] = name
        return self._op("section.add", **args)["id"]

    def _section_plane(self, plane):
        if isinstance(plane, str):
            return plane if plane in ("XY", "XZ", "YZ") else self._feature(plane)["id"]
        if isinstance(plane, dict) and "normal" in plane and "point" in plane:
            return {"point": [float(x) for x in plane["point"]], "normal": [float(x) for x in plane["normal"]]}
        return self.ref(plane)

    def _section_planes(self, planes, offset=0):
        # A face as (body, kind, topo) is one plane, not three.
        if not isinstance(planes, (list, tuple)) or (isinstance(planes, tuple) and len(planes) == 3 and isinstance(planes[2], int)):
            planes = [planes]
        offsets = list(offset) if isinstance(offset, (list, tuple)) else [offset] * len(planes)
        if len(offsets) != len(planes):
            raise ValueError("offset: one for all the planes or one a plane (%d)" % len(planes))
        return [{"plane": self._section_plane(p), "offset": float(o)} for p, o in zip(planes, offsets)]

    def edit_section(self, section, plane=None, offset=None, flip=None, name=None, zones=None, method=None):
        """Changes a section. A zonal one's plane is its list of planes, offset one for all or a list (given alone: its
        planes stay, moved); zones: the zones taken away now. method: "planar" | "zonal" switches it."""
        args = {"section": section}
        current = next((s for s in self.sections if s["id"] == section or s["name"] == section), None)
        zonal = method == "zonal" or (method is None and current is not None and current.get("method") == "zonal")
        if method is not None:
            args["method"] = method
        if zonal:
            if plane is not None:
                args["planes"] = self._section_planes(plane, 0 if offset is None else offset)
            elif offset is not None and current is not None and current.get("planes"):
                stored = current["planes"]
                offsets = list(offset) if isinstance(offset, (list, tuple)) else [offset] * len(stored)
                if len(offsets) != len(stored):
                    raise ValueError("offset: one for all the planes or one a plane (%d)" % len(stored))
                args["planes"] = [{"plane": p["plane"], "offset": float(o)} for p, o in zip(stored, offsets)]
            if zones is not None:
                args["zones"] = [str(z) for z in zones]
        else:
            if plane is not None:
                args["plane"] = self._section_plane(plane)
            if offset is not None:
                args["offset"] = float(offset)
            if zones is not None:
                raise ValueError("zones are a zonal section's (method='zonal')")
        if flip is not None:
            args["flip"] = bool(flip)
        if name is not None:
            args["name"] = name
        self._op("section.edit", **args)

    def delete_section(self, section):
        self._op("section.delete", section=section)

    def section_zones(self, section):
        """A zonal section's zones the model has anything in: [{"signs", "at", "volume", "removed"}], "signs" a '+' / '-'
        a plane, "at" the middle of the model in it (its callout), "volume" mm3 of the model there (the view's meshes)."""
        return json.loads(self._doc.section_zones_json(section))

    @property
    def sections(self):
        """The section analyses: [{'id', 'name', 'plane', 'offset', 'flip'}], a zonal one's also 'method': 'zonal',
        'planes': [{'plane', 'offset'}], 'removed': [signs]."""
        return self._metadata().get("sections", [])

    def measure(self, a, b=None):
        """What a thing is and its size (one), or the distance and angle between two: bodies,
        faces, edges and vertices (as features take them), selection items, sketch curves (their
        s.ref), construction geometry and the origin ("Z", "XY", "O"). Nothing changes; see
        cc/doc/Measure.h for what comes back."""
        def item(x):
            if isinstance(x, dict) and x.get("kind") == "reference":
                return {"reference": x["id"]}
            if isinstance(x, dict) and "sketch" in x and ("curve" in x or "point" in x):
                what = "curve" if "curve" in x else "point"
                return {"reference": "sketch:%s/%s:%s" % (self._feature(x["sketch"], sketch=True)["id"], what, x[what])}
            if isinstance(x, str) and x in ("O", "X", "Y", "Z", "XY", "XZ", "YZ"):
                return {"reference": "origin:" + x}
            if isinstance(x, dict) and "volume" in x:   # (one of d.bodies)
                return {"body": x["id"]}
            if isinstance(x, dict) and x.get("kind") == "body":   # (a selection's)
                return {"body": x["body"]}
            if isinstance(x, str):
                try:
                    return {"body": self.body(x)["id"]}
                except KeyError:
                    pass
                f = self._feature(x)
                kind = {"plane": "plane", "axis": "axis", "point": "point"}.get(f["type"])
                if not kind:
                    raise ValueError("can't measure %r" % (x,))
                return {"reference": "%s:%s" % (kind, f["id"])}
            r = _ref1(x)
            if "topo" in r:
                out = {"body": self.body(r["body"])["id"], "kind": r["kind"], "topo": r["topo"]}
                if r.get("occurrence"):
                    out["occurrence"] = r["occurrence"]
                return out
            raise ValueError("can't measure %r" % (x,))

        a = json.dumps(item(a))
        return json.loads(self._doc.measure_json(a, json.dumps(item(b)) if b is not None else ""))

    # ---- Point queries (cc/kernel/Query.h): many points at once, numpy in and out
    def _query_object(self, body):
        """A body (name, id, one of d.bodies, a selection item) or "<body>@<occurrence path>" as the query takes it."""
        if isinstance(body, dict):
            body = body.get("id") if "volume" in body else body.get("body", body.get("id"))
        body = str(body)
        if "@" in body:
            name, path = body.split("@", 1)
            return "%s@%s" % (self.body(name)["id"], path)
        return self.body(body)["id"]

    @staticmethod
    def _query_points(points):
        import numpy as np
        a = np.asarray(points, dtype=np.float64)
        single = a.ndim == 1
        return np.ascontiguousarray(a.reshape(-1, 3)), single

    def classify(self, body, points, tol=1e-6):
        """Where each point is against a body: 1 inside, 0 on its surface (within tol mm), -1 outside (numpy int8, one a
        point; one point: an int). Exact (the B-rep's classifier) near the surface, its triangles' word away from it; a mesh
        body by its triangles; a surface (no inside): 0 on it, else -1. A body of an occurrence: "<body>@<path>", where it is
        now. Nothing changes."""
        import numpy as np
        a, single = self._query_points(points)
        c = np.frombuffer(self._doc.query(self._query_object(body), "classify", a.tobytes(), float(tol)), dtype=np.int8).copy()
        return int(c[0]) if single else c

    def inside(self, body, points, tol=1e-6, boundary=True):
        """Point-in-solid for many points at once: numpy bool, one a point (one point: a bool). boundary: points on the surface
        (within tol mm) count as in. d.classify says which are on it."""
        c = self.classify(body, points, tol)
        return (c >= 0 if boundary else c > 0) if not isinstance(c, int) else bool(c >= 0 if boundary else c > 0)

    def distance(self, points, body, exact=True):
        """Each point's nearest point on a body's surface: {"distance": (n,) signed, negative inside a solid; "point": (n, 3);
        "face": (n,) its topology index (-1: none)} as numpy arrays (one point: plain numbers). Exact on the B-rep (the faces
        whose triangles come near enough, each exactly: BRepExtrema), exact=False: on its triangles (within their chord
        error, a thousandth of its size), much faster. A body of an occurrence: "<body>@<path>"."""
        import numpy as np
        a, single = self._query_points(points)
        pts, dist, faces = self._doc.query(self._query_object(body), "nearest", a.tobytes(), 1e-6, bool(exact))
        out = {"distance": np.frombuffer(dist, dtype=np.float64).copy(), "point": np.frombuffer(pts, dtype=np.float64).reshape(-1, 3).copy(),
               "face": np.frombuffer(faces, dtype=np.int32).copy()}
        if single:
            return {"distance": float(out["distance"][0]), "point": tuple(float(v) for v in out["point"][0]), "face": int(out["face"][0])}
        return out

    def surface_samples(self, body, n=1000, seed=1, normals=False):
        """n points spread over a body's surface by area (numpy (n, 3)), the same for the same seed. normals=True: (points,
        normals), each its triangle's normal (out of a solid)."""
        import numpy as np
        raw, nraw = self._doc.query(self._query_object(body), "samples", b"", 0.0, True, int(n), int(seed))
        pts = np.frombuffer(raw, dtype=np.float64).reshape(-1, 3).copy()
        return (pts, np.frombuffer(nraw, dtype=np.float64).reshape(-1, 3).copy()) if normals else pts

    def fit_placement(self, moving, target, samples=800, hint=None, apply=None, name=None):
        """The rigid move that puts one body onto another of the same shape (a part onto where an assembly's STEP has it, a
        model onto a scan): {"transform": 12 numbers (row-major 3x4) taking `moving` from where it is now onto `target`, "rms",
        "max" (mm: moving's surface to target's, exact), "reverse_rms", "reverse_max" (target's surface to the moved one's: big
        when target is more than moving), "candidates", "seconds"}. Starts from the principal axes of both surfaces (each
        way round), the 24 square turns, where it is now and `hint` (12 numbers), each refined by ICP on the nearest points
        (cc/kernel/Query.h), the best refined again on `samples` points. Bodies of occurrences: "<body>@<path>".
        apply: "move" adds a move feature (d.move_body(name, [moving], matrix=...)); "occurrence" moves moving's occurrence
        (the path after its "@") there. A shape with symmetries fits as well several ways: any of them may come back."""
        import time
        import numpy as np
        t0 = time.perf_counter()
        mov, tgt = self._query_object(moving), self._query_object(target)
        S = self.surface_samples(mov, int(samples), seed=7)
        T = self.surface_samples(tgt, int(samples), seed=11)
        if not len(S) or not len(T):
            raise ValueError("fit_placement: a body with no surface")
        # Pairs further apart than this and three times the median are left out of a step (another part of the target), not
        # nearer: trimming the near ones too stalls the fit with what holds it still left out.
        reach = 0.02 * float(np.linalg.norm(S.max(0) - S.min(0)))

        def near(points, exact=False):
            pts, dist, _ = self._doc.query(tgt, "nearest", np.ascontiguousarray(points).tobytes(), 1e-6, bool(exact))
            return np.frombuffer(pts, dtype=np.float64).reshape(-1, 3), np.abs(np.frombuffer(dist, dtype=np.float64))

        def axes(P):
            c = P.mean(0)
            w, v = np.linalg.eigh(np.cov((P - c).T))
            v = v[:, ::-1]
            if np.linalg.det(v) < 0:
                v[:, 2] *= -1
            return c, v

        def kabsch(P, Q):
            pc, qc = P.mean(0), Q.mean(0)
            U, _, Vt = np.linalg.svd((P - pc).T @ (Q - qc))
            D = np.diag([1, 1, np.sign(np.linalg.det(Vt.T @ U.T)) or 1])
            R = Vt.T @ D @ U.T
            return R, qc - R @ pc

        def icp(R, t, P, iterations):
            for _ in range(iterations):
                X = P @ R.T + t
                Q, d = near(X)
                keep = d <= max(3 * np.median(d), reach)   # (trimmed: what's far off is another part of the target)
                if keep.sum() < 6:
                    keep[:] = True
                dR, dt = kabsch(X[keep], Q[keep])
                R, t = dR @ R, dR @ t + dt
                if np.linalg.norm(dt) < 1e-7 and abs(np.trace(dR) - 3) < 1e-12:
                    break
            X = P @ R.T + t
            _, d = near(X)
            return R, t, float(np.sqrt(np.mean(d ** 2)))

        cs, vs = axes(S)
        ct, vt = axes(T)
        starts = []
        for signs in ((1, 1, 1), (1, -1, -1), (-1, 1, -1), (-1, -1, 1)):
            starts.append(vt @ np.diag(signs) @ vs.T)
        import itertools
        for perm in itertools.permutations(range(3)):
            for signs in itertools.product((1, -1), repeat=3):
                R = np.zeros((3, 3))
                for i, (j, s) in enumerate(zip(perm, signs)):
                    R[i, j] = s
                if np.linalg.det(R) > 0:
                    starts.append(R)
        tried = [(R, ct - R @ cs) for R in starts]
        if hint is not None:
            H = np.asarray(hint, dtype=float).reshape(3, 4)
            tried.append((H[:, :3], H[:, 3]))
        def turn(w):
            a = float(np.linalg.norm(w))
            if a < 1e-15:
                return np.eye(3)
            k = w / a
            K = np.array([[0, -k[2], k[1]], [k[2], 0, -k[0]], [-k[1], k[0], 0]])
            return np.eye(3) + math.sin(a) * K + (1 - math.cos(a)) * K @ K

        def icp_plane(R, t, P, N, iterations, exact=False):
            # Point to plane (the samples' own normals, turned with them): it doesn't crawl along flat faces as point to point does.
            for _ in range(iterations):
                X, Nx = P @ R.T + t, N @ R.T
                Q, d = near(X, exact)
                keep = d <= max(3 * np.median(d), reach)
                if keep.sum() < 12:
                    keep[:] = True
                r = ((X - Q) * Nx).sum(1)
                A = np.hstack([np.cross(X, Nx), Nx])
                step = np.linalg.lstsq(A[keep], -r[keep], rcond=None)[0]
                dR = turn(step[:3])
                R, t = dR @ R, dR @ t + step[3:]
                if np.linalg.norm(step) < 1e-11:
                    break
            _, d = near(P @ R.T + t, exact)
            return R, t, float(np.sqrt(np.mean(d ** 2)))

        _, SN = self.surface_samples(mov, int(samples), seed=7, normals=True)
        coarse = S[:: max(1, len(S) // 200)]
        scored = sorted((icp(R, t, coarse, 12) for R, t in tried), key=lambda r: r[2])
        best = None
        for R, t, _ in scored[:3]:
            R, t, _ = icp(R, t, S, 15)
            got = icp_plane(R, t, S, SN, 40)
            if best is None or got[2] < best[2]:
                best = got
        R, t, _ = icp_plane(best[0], best[1], S, SN, 3, exact=True)
        _, d = near(S @ R.T + t, exact=True)
        # Back the other way: the target's surface onto the moved one's (moving's own coordinates).
        back = (T - t) @ R
        pts, dist, _ = self._doc.query(mov, "nearest", np.ascontiguousarray(back).tobytes(), 1e-6, True)
        rd = np.abs(np.frombuffer(dist, dtype=np.float64))
        M = [float(v) for v in np.hstack([R, t[:, None]]).reshape(-1)]
        out = {"transform": M, "rms": float(np.sqrt(np.mean(d ** 2))), "max": float(d.max()),
               "reverse_rms": float(np.sqrt(np.mean(rd ** 2))), "reverse_max": float(rd.max()), "candidates": len(tried),
               "seconds": time.perf_counter() - t0}
        if apply == "move":
            out["feature"] = self.move_body(name or "Fit placement", [mov.split("@", 1)[0]], matrix=M)
        elif apply == "occurrence":
            if "@" not in mov:
                raise ValueError("apply='occurrence' needs moving as '<body>@<occurrence path>'")
            path = mov.split("@", 1)[1]
            o = next(o for o in self.occurrences if o["path"] == path)
            W = np.vstack([np.asarray(o["transform"], float).reshape(3, 4), [0, 0, 0, 1]])
            L = np.vstack([np.asarray(o["local"], float).reshape(3, 4), [0, 0, 0, 1]])
            F = np.vstack([np.asarray(M).reshape(3, 4), [0, 0, 0, 1]])
            self.move_occurrence(path, transform=[float(v) for v in (L @ np.linalg.inv(W) @ F @ W)[:3].reshape(-1)])
        elif apply is not None:
            raise ValueError("apply: None, 'move' or 'occurrence'")
        return out

    def ref(self, item):
        """The persistent reference for a face / edge (a selection item, an Element, or
        (body, kind, topo)), as features store it."""
        r = _ref1(item)
        if "topo" not in r:
            return r
        out = json.loads(self._doc.reference_json(self.body(r["body"])["id"], r["kind"], r["topo"]))
        # On an occurrence: which one (a body of "<body>@<path>", or the item's own).
        occurrence = r.get("occurrence") or (item.get("occurrence") if hasattr(item, "get") else None)
        if not occurrence and "@" in str(r["body"]):
            occurrence = str(r["body"]).split("@", 1)[1]
        if occurrence:
            out["occurrence"] = str(occurrence)
        return out

    def resolve(self, ref):
        """Where a stored reference lands now: {'body', 'kind', 'topo': [...], 'how', 'message'}."""
        return json.loads(self._doc.resolve_json(json.dumps(ref)))

    def refs(self, feature):
        """What a feature's references resolved to in the last regeneration."""
        f = self._feature(feature)
        for t in self.info()["timeline"]:
            if t["id"] == f["id"]:
                return t.get("refs", [])
        return []

    _EXPR_KEYS = {"offset", "angle", "at", "distance", "distance2", "radius", "radius2", "taper", "taper2",
                  "start_offset", "to_offset", "depth", "diameter", "tip_angle", "cbore_diameter",
                  "cbore_depth", "csink_diameter", "csink_angle", "thread_depth", "pitch", "length",
                  "angle2", "twist", "thickness", "count", "count2", "spacing", "spacing2", "factor",
                  "x", "y", "z", "rotate", "extent_distance"}
    _REF_KEYS = {"base", "axis", "a", "b", "point", "edge", "plane", "of", "face", "path", "to", "center",
                 "direction", "direction2", "target", "tool", "from_point", "to_point", "align_to"}

    def _val(self, key, v):
        """A Python value for a feature field: references, expressions, lists of either."""
        if isinstance(v, Sketch):
            return v.id
        if isinstance(v, (Selection, Element)):
            return _refs(v) if key not in self._REF_KEYS else _ref1(v)
        if key in self._REF_KEYS and isinstance(v, dict):
            return self._target(v)
        if key in ("points", "planes") and isinstance(v, (list, tuple)):
            return [self._target(x) if not isinstance(x, (list, tuple)) else [_ex(c) for c in x] for x in v]
        if key in ("faces", "edges", "faces2") and isinstance(v, (list, tuple, dict)):
            return _refs(v)
        if key in self._EXPR_KEYS and isinstance(v, (int, float, str)) and not isinstance(v, bool):
            return _ex(v)
        if key in self._REF_KEYS and isinstance(v, (list, tuple)) and len(v) == 3:
            return [_ex(c) for c in v]   # a point (x, y, z)
        return v

    def _construction(self, type_, kind, name, after, preview, fields):
        data = {}
        if kind is not None:
            data["type"] = kind
        for k, v in fields.items():
            if v is not None:
                data[k] = self._val(k, v)
        return self._feature_result(self._add_feature(type_, name, data, after, preview), preview)

    def plane(self, name=None, base=None, offset=0, flip=False, after=None, type="offset", preview=False, toward=None, **kw):
        """Construction plane (every Fusion variant), by type:
        offset (base, offset) | angle (axis, base?, angle) | tangent (face, angle, base?) |
        midplane (a, b) | two_edges (a, b) | three_points (points) |
        tangent_at_point (face, point) | along_path (path, at 0..1). flip turns it over.
        An offset goes along the base's normal (a face's: out of the body); flip doesn't change that.
        toward: the side the offset goes to, whatever the base's normal: a direction ("+Z", (x, y, z)) or
        a point ({"point": (x, y, z)}, a body, face, vertex): the offset's sign is set by it.
        Planes, axes and points are "XY" / "Z" / "O", construction features, sketch refs
        (s.ref(line)), faces / edges / vertices (d.faces()...), or (x, y, z)."""
        if toward is not None:
            if type != "offset":
                raise ValueError('toward= sets the side of an offset plane (type="offset")')
            value = self.eval(_ex(offset))
            if value != 0:
                at = []
                for probe in (0, 1):   # where offsets 0 and +1 put it: the way + goes
                    r = self.plane("__toward__", base=base, offset=probe, flip=flip, after=after, preview=True, **kw)
                    p = next((q for q in r["planes"] if q["name"] == "__toward__"), None)
                    if p is None:
                        raise ValueError("toward=: the plane can't be made on that base")
                    at.append(p["origin"])
                plus = [at[1][i] - at[0][i] for i in range(3)]
                if self._toward(toward, plus, at[0], "the base") * (1 if value > 0 else -1) < 0:
                    offset = _add(0, offset, "-")
        fields = dict(kw)
        if type == "offset":
            fields.update(base=self._target("XY" if base is None else base), offset=offset)
        elif base is not None:
            fields["base"] = self._target(base)
        fields["flip"] = bool(flip)
        return self._construction("plane", type, name, after, preview, fields)

    def axis(self, name=None, type="edge", after=None, flip=False, preview=False, **kw):
        """Construction axis: cylinder (face) | perpendicular_at_point (face, point) |
        two_planes (a, b) | two_points (a, b) | edge (edge: a line, an edge, a sketch line)."""
        kw["flip"] = bool(flip)
        return self._construction("axis", type, name, after, preview, kw)

    def point(self, name=None, type="vertex", after=None, preview=False, **kw):
        """Construction point: vertex (point) | two_edges (a, b) | three_planes (planes) |
        center (of: a circle edge, sphere or torus) | edge_plane (edge, plane) |
        along_path (path, at 0..1)."""
        return self._construction("point", type, name, after, preview, kw)

    def sketch(self, name=None, plane="XY", after=None, reference=None):
        """New sketch on XY / XZ / YZ, a construction plane or a planar face (an Element or
        reference: the sketch follows the face). In an assembly it's a reference sketch (reference=True): to lay the parts out
        by, and for them to take in (d.sketch_from_assembly in the part)."""
        data = {"plane": self._target(plane), "points": {}, "curves": [], "constraints": [], "dimensions": []}
        if reference if reference is not None else self.is_assembly:
            data["reference"] = True
        r = self._add_feature("sketch", name, data, after)
        return Sketch(self, r["id"])

    def assemblies_using(self, folder=None):
        """The assemblies that insert this design (it must be saved), under folder (default: the one it's in, and below):
        [{"path", "name", "occurrences": [{"path", "name"}], "sketches": [{"id", "name", "reference"}]}]."""
        if not self.path:
            return []
        return json.loads(_native.assemblies_using(os.fspath(self.path), os.fspath(folder or os.path.dirname(self.path))))

    def sketch_from_assembly(self, assembly, sketch, occurrence=None, name=None):
        """Insert Sketch from Assembly: that sketch of an assembly this design is in, as a sketch here, standing where it does
        relative to this part there (occurrence: which of its places; default the first). Its curves are fixed and can't be
        deleted (they're the assembly's); draw your own in it besides. It's linked, never flagged out of date:
        d.update_assembly_sketch(it) (or d.update_references(include_sketches=True)) brings it to the assembly's as it is then
        (the Reference Manager lists it, "state": "linked"). Returns the Sketch."""
        if isinstance(assembly, dict):
            assembly = assembly["path"]
        r = json.loads(self._doc.insert_assembly_sketch(os.fspath(assembly), str(sketch), occurrence or "", name or ""))
        return Sketch(self, r["feature"])

    def sketch_of(self, ref):
        """The Sketch object of an existing sketch feature (by name or id)."""
        f = self._feature(self._ref(ref), sketch=True)
        if f["type"] != "sketch":
            raise ValueError("%s isn't a sketch" % f["name"])
        return Sketch(self, f["id"])

    def extrude(self, name, sketch=None, distance=None, op="new", direction="one", distance2=None,
                extent="distance", profiles="auto", bodies=None, flip=False, measure="half",
                taper=None, taper2=None, start_offset=None, to=None, to_offset=None,
                faces=None, start=None, start_ref=None, extent2=None, to2=None, to_offset2=None,
                to_body=None, to_body2=None, along=None, thin=None, thin_thickness=None,
                thin_thickness2=None, thin_flip=False, thin_cap=None, secondary=None, after=None,
                preview=False, toward=None):
        """Extrude profiles of a sketch, or planar faces (faces=: their outlines).

        op: new | join | cut | intersect | component (a new component: a body until Phase 6)
        direction: one | symmetric (mid plane) | two (a second side with its own end)
        measure: symmetric's distance: "half" (the default, Fusion's) is the distance on EACH side, so
                 symmetric 24 mm is 48 mm thick in all; "whole" is the whole thickness, 24 mm
        toward: the side it goes to, instead of guessing flip: a direction ("+Z", "-X", (x, y, z)) or a
                point ({"point": (x, y, z)}, a body, face, vertex: the side it's on). Sets flip from the
                sketch's (faces': the first's) normal and the distance's sign; square to the normal it's
                refused (ValueError). direction="two": side 1's. Not with symmetric, along= or flip=
        extent (side 1's end, SolidWorks' end conditions): distance (blind) | all (through all;
                join/cut/intersect) | to (up to `to`: a plane name, a construction plane / point,
                or a face / vertex; to_offset past it: offset from surface) | next (up to the
                next body) | body (up to `to_body`)
        extent2 / distance2 / to2 / to_offset2 / to_body2 / taper2: side 2 (direction two)
        start (SolidWorks' From): profile | offset (start_offset) | surface / vertex (start_ref)
        along: the direction instead of the profile's normal (an axis, edge, sketch line)
        thin: one | symmetric | two (a wall along the outline: thin_thickness, thin_thickness2
              the inner side for two, thin_flip inward for one, thin_cap closed ends)
        taper / taper2: side angle per side (+ outward, - inward)
        profiles: 'auto' (outer regions and islands: holes stay holes), 'all', or a list of
                  (u, v) points inside the regions to use
        bodies: participant bodies (names or ids) for join/cut/intersect; default all
        distance="fit": read off the scan (cc.scan: where it caps the profile), kept with its evidence; d.refit"""
        if toward is not None:
            if direction == "symmetric":
                raise ValueError("toward=: a symmetric extrude goes both ways, there's no side to choose")
            if along is not None:
                raise ValueError("toward= goes by the profile's normal: with along=, flip turns the direction")
            if sketch is not None:
                normal, origin = self._sketch_frame(sketch)
            elif faces is not None:
                m = self.measure((faces if isinstance(faces, (list, tuple, Selection)) else [faces])[0])
                if "normal" not in m:
                    raise ValueError("toward=: the first face isn't flat, it has no one normal to go by")
                normal, origin = m["normal"], m["centroid"]
            else:
                raise ValueError("give a sketch or faces=")
            flip = self._toward_flip(toward, flip, normal, origin, distance, "the profile")
            toward = None
        if _is_fit(distance):
            return _fitted(self, "extrude", name, _args(locals()))
        if to is not None and extent == "distance":
            extent = "to"
        if to_body is not None and extent == "distance":
            extent = "body"
        if distance is None and extent == "distance":
            raise ValueError("give a distance (or extent='all' / to=...)")
        prof = {}
        if sketch is not None:
            prof["sketch"] = self._ref(sketch)
            if isinstance(profiles, str):
                prof["select"] = profiles
            else:
                prof["at"] = [_pt(p) for p in profiles]
        if faces is not None:
            prof["faces"] = _refs(faces)
        if not prof:
            raise ValueError("give a sketch or faces=")
        data = {"profiles": prof, "op": op, "direction": direction, "extent": extent,
                "flip": bool(flip), "measure": measure}
        for key, v in (("distance", distance), ("distance2", distance2), ("taper", taper),
                       ("taper2", taper2), ("start_offset", start_offset), ("to_offset", to_offset),
                       ("to_offset2", to_offset2), ("thin_thickness", thin_thickness),
                       ("thin_thickness2", thin_thickness2), ("thin_cap", thin_cap)):
            if v is not None:
                data[key] = _ex(v)
        if to is not None:
            data["to"] = self._target(to)
        if to2 is not None:
            data["to2"] = self._target(to2)
            if extent2 is None:
                extent2 = "to"
        if to_body is not None:
            data["to_body"] = to_body
        if to_body2 is not None:
            data["to_body2"] = to_body2
            if extent2 is None:
                extent2 = "body"
        if extent2 is not None:
            data["extent2"] = extent2
        if start is not None:
            data["start"] = start
        if start_ref is not None:
            data["start_ref"] = self._target(start_ref)
        if along is not None:
            data["along"] = self._target(along)
        if thin is not None:
            data["thin"] = thin
            data["thin_flip"] = bool(thin_flip)
        if bodies is not None:
            data["bodies"] = list(bodies)
        if secondary:
            # Secondary profiles on other planes: [(sketch, [(u, v), ...] | "auto"), faces, ...]
            sec = []
            for item in secondary:
                if isinstance(item, tuple) and len(item) == 2 and not isinstance(item[0], str) or isinstance(item, Sketch):
                    sk, pts = (item, "auto") if isinstance(item, Sketch) else item
                    e = {"sketch": self._ref(sk)}
                    if isinstance(pts, str):
                        e["select"] = pts
                    else:
                        e["at"] = [_pt(q) for q in pts]
                    sec.append(e)
                else:
                    sec.append({"faces": _refs(item if isinstance(item, (list, tuple)) else [item])})
            data["profiles2"] = sec
        return self._feature_result(self._add_feature("extrude", name, data, after, preview), preview)

    # ---- toward=: which way, said by where it should go
    def _toward_vector(self, toward, origin):
        """toward= as a vector from `origin`: "+Z" / "-X" / "Y" and (x, y, z) are directions; {"point": (x, y, z)}, a body,
        face, vertex, construction feature (anything d.measure gives a place for) is a point, the side it's on."""
        if isinstance(toward, str) and re.match(r"^[+-]?[XYZxyz]$", toward.strip()):
            return list(_axis(toward.strip())[0])
        if isinstance(toward, (tuple, list)) and len(toward) == 3 and all(_is_num(c) for c in toward):
            return [float(c) for c in toward]
        if isinstance(toward, dict) and "point" in toward and len(toward) == 1:
            p = toward["point"]
        else:
            m = self.measure(toward)
            p = m.get("centroid") or m.get("center") or m.get("position") or m.get("midpoint") or m.get("origin")
            if p is None:
                raise ValueError("toward=%r: give a direction (\"+Z\", (x, y, z)), {\"point\": (x, y, z)}, or something with a "
                                 "place (a body, face, vertex)" % (toward,))
        return [float(p[i]) - float(origin[i]) for i in range(3)]

    def _toward(self, toward, normal, origin, what):
        """+1 if `toward` lies the way `normal` points from `origin`, -1 the other way; square to it: ValueError."""
        v = self._toward_vector(toward, origin)
        n = math.sqrt(_dot(normal, normal)) or 1.0
        dot = _dot(v, normal) / n
        if abs(dot) <= 1e-9 * max(1.0, math.sqrt(_dot(v, v))):
            raise ValueError("toward=%r is square to %s's normal (%s): it says neither side" % (
                toward, what, ", ".join("%.3g" % c for c in normal)))
        return 1 if dot > 0 else -1

    def _sketch_frame(self, sketch):
        s = sketch if isinstance(sketch, Sketch) else self.sketch_of(sketch)
        f = s.frame
        if not f:
            raise ValueError("toward=: %s has no plane to go by (did it fail?)" % s.name)
        return f["normal"], f["origin"]

    def _negative(self, value):
        """Is this distance below zero? (Not a number yet, "fit": no.)"""
        if value is None or _is_fit(value):
            return False
        return self.eval(_ex(value)) < 0

    def _toward_flip(self, toward, flip, normal, origin, distance, what):
        """The flip that sends a distance toward `toward` (its sign counted: a negative distance goes the other way)."""
        if flip:
            raise ValueError("give flip= or toward=, not both")
        return (self._toward(toward, normal, origin, what) < 0) != self._negative(distance)

    def _target(self, x):
        """A plane / axis / point / face / edge argument: names stay names, sketch refs stay,
        (x, y, z) becomes expressions, the rest become references."""
        if isinstance(x, Sketch):
            return x.id
        if isinstance(x, str):
            return x
        if isinstance(x, dict) and "sketch" in x:
            return dict(x)
        if isinstance(x, (list, tuple)) and len(x) == 3 and not isinstance(x[0], str):
            return [_ex(c) for c in x]
        return _ref1(x)

    def hole(self, name=None, sketch=None, points=None, diameter=None, depth=None, type="simple",
             tap="simple", size=None, fit="normal", extent="distance", tip="angle", tip_angle=None,
             cbore_diameter=None, cbore_depth=None, csink_diameter=None, csink_angle=None,
             thread_depth=None, modeled=False, face=None, at=None, flip=False, bodies=None,
             references=None, after=None, preview=False, to=None):
        """Holes (Fusion's Hole) at sketch points (points: ids, default all the sketch's lone
        points) or on a face at points (face=, at=[(x, y, z), ...]), into the material.

        references=[(edge, "10 mm"), (edge2, 8)]: on a flat face, one place held at those distances from up to two
        straight edges (SolidCraft's reference edges): `at` moves square to each edge, on the side of it it was;
        the edges are kept as persistent references, the distances become dimensions.

        type: simple | counterbore | countersink;  tap: simple | clearance | tapped
        size: 'M6' (ISO metric; clearance diameters by fit close | normal | loose, tap drills,
              counterbores for socket head screws)
        extent: distance (depth) | all | next (through the first wall at each centre)
        to=face, vertex, plane or datum point sets a linked depth. Both next and to end at the surface.
        tip: angle (tip_angle, 118 deg) | flat;  tapped holes get a cosmetic thread
        (modeled=True cuts it)"""
        data = {"type": type, "tap": tap, "extent": extent, "tip": tip, "fit": fit,
                "modeled": bool(modeled), "flip": bool(flip)}
        if to is not None:
            data["extent"] = "to"
            data["to"] = self._target(to)
        if data["extent"] != "distance":
            depth = None
        if sketch is not None:
            data["sketch"] = self._ref(sketch)
            if points is not None:
                data["points"] = [str(p) for p in points]
        if face is not None:
            data["face"] = _ref1(face)
            data["at"] = [[_ex(c) for c in p] for p in at]
        for k, v in (("diameter", diameter), ("depth", depth), ("tip_angle", tip_angle),
                     ("cbore_diameter", cbore_diameter), ("cbore_depth", cbore_depth),
                     ("csink_diameter", csink_diameter), ("csink_angle", csink_angle),
                     ("thread_depth", thread_depth)):
            if v is not None:
                data[k] = _ex(v)
        if size is not None:
            data["size"] = size
        if bodies is not None:
            data["bodies"] = [self.body(b)["id"] for b in bodies]
        if references:
            refs = []
            for r in references:
                if isinstance(r, dict) and "edge" in r and "distance" in r:
                    edge, dist = r["edge"], r["distance"]
                else:
                    edge, dist = r
                refs.append({"edge": _ref1(edge), "distance": _ex(dist)})
            data["references"] = refs
        return self._feature_result(self._add_feature("hole", name, data, after, preview), preview)

    def thread(self, name=None, faces=None, size=None, pitch=None, length=None, offset=None,
               modeled=False, right_handed=True, after=None, preview=False):
        """Thread cylindrical faces (Fusion's Thread): cosmetic (recorded, d.info()['threads'])
        or modeled (the ISO profile is cut, with a run-out where it stops against material). Not modeled, the face is only drawn as threaded;
        d.info()["threads"] says where ("drawn"). size: 'M8' (default: the ISO size that fits). As Fusion's, the face is
        resized to the thread first: a hole to its minor diameter (M6x1: 4.917), a bolt to its major (6), modeled or not
        (data "resize"; threads made before it left the face as it was)."""
        data = {"faces": _refs(faces), "modeled": bool(modeled), "right_handed": bool(right_handed), "resize": True}
        if size is not None:
            data["size"] = size
        for k, v in (("pitch", pitch), ("length", length), ("offset", offset)):
            if v is not None:
                data[k] = _ex(v)
        return self._feature_result(self._add_feature("thread", name, data, after, preview), preview)

    def _profiles(self, sketch, profiles):
        prof = {"sketch": self._ref(sketch)}
        if isinstance(profiles, str):
            prof["select"] = profiles
        else:
            prof["at"] = [_pt(p) for p in profiles]
        return prof

    def _path(self, x):
        """A sweep / pipe path: as _curves, but one sketch curve alone brings the curves joined end to end with it (the
        dialog's chain selection: a line of an L path is the whole L)."""
        out = self._curves(x)
        if len(out) == 1 and out[0].get("curve") not in (None, "helix") and "sketch" in out[0] and any(
                f["id"] == out[0]["sketch"] and f["type"] == "sketch" for f in self._metadata()["features"]):
            try:
                return Sketch(self, out[0]["sketch"]).chain(out[0]["curve"])
            except (KeyError, StopIteration):
                return out
        return out

    def _curves(self, x):
        """A path / rail: sketch refs (s.ref(c)), edges (Elements), or a list of them."""
        if isinstance(x, (dict, Element, str, Sketch)) or isinstance(x, tuple):
            x = [x]
        out = []
        for c in x:
            if isinstance(c, ProjectedCurve):
                out.extend(dict(curve["ref"]) for curve in c.curves)
                continue
            if isinstance(c, str):
                projected = next((f for f in self._metadata()["features"] if f["type"] in ("projected_curve", "curve") and c in (f["id"], f["name"])), None)
                if projected:
                    out.extend(dict(curve["ref"]) for curve in ProjectedCurve(projected["name"], projected["id"], self).curves)
                    continue
            if isinstance(c, Sketch):   # a whole sketch: its curves (not construction), a chain for a path
                out.extend(c.ref(k["id"]) for k in c.curves if not k.get("construction") and not k.get("projected"))
                continue
            helix = None
            if isinstance(c, str) and not isinstance(c, HelixCurve):
                helix = next((f["id"] for f in self._metadata()["features"] if f["type"] == "helix" and c in (f["id"], f["name"])), None)
            if isinstance(c, HelixCurve):
                out.append(c.curve)
            elif helix:
                out.append({"sketch": helix, "curve": "helix"})
            elif isinstance(c, dict) and "sketch" in c:
                out.append(dict(c))
            elif isinstance(c, tuple) and len(c) == 2 and isinstance(c[0], Sketch):
                out.append(c[0].ref(c[1]))
            else:
                out.append(_ref1(c))
        return out

    def revolve(self, name, sketch, axis, angle=None, op="new", direction="one", angle2=None,
                profiles="auto", bodies=None, flip=False, after=None, preview=False):
        """Revolve profiles about an axis ("X" / "Y" / "Z", s.ref(line), an edge, a
        construction axis). angle=None: a full turn. direction: one | symmetric | two."""
        data = {"profiles": self._profiles(sketch, profiles), "axis": self._target(axis), "op": op,
                "direction": direction, "flip": bool(flip),
                "extent": "full" if angle is None else "angle"}
        if angle is not None:
            data["angle"] = _ex(angle)
        if angle2 is not None:
            data["angle2"] = _ex(angle2)
        if bodies is not None:
            data["bodies"] = list(bodies)
        return self._feature_result(self._add_feature("revolve", name, data, after, preview), preview)

    def sweep(self, name, sketch, path, profiles="auto", guide=None, orientation="perpendicular",
              twist=None, op="new", bodies=None, after=None, preview=False):
        """Sweep profiles along a path (connected sketch curves or edges), optionally with a
        guide rail or a twist. orientation: perpendicular (turns with the path) | parallel."""
        data = {"profiles": self._profiles(sketch, profiles), "path": self._path(path),
                "orientation": orientation, "op": op}
        if guide is not None:
            data["guide"] = self._curves(guide)
        if twist is not None:
            data["twist"] = _ex(twist)
        if bodies is not None:
            data["bodies"] = list(bodies)
        return self._feature_result(self._add_feature("sweep", name, data, after, preview), preview)

    def loft(self, name, sections, rails=None, centerline=None, ruled=False, closed=False, op="new",
             bodies=None, after=None, preview=False, guides=None, guide_tolerance=0.01):
        """Loft through sections, in order: a Sketch (its profile), (sketch, (u, v)) for a
        region, a body's face (an Element / selection item of kind 'face': its outline), or a
        point ({'point': ...} / an Element vertex). Guides are curves/chains crossing every
        profile; rails is an alias. A centerline instead defines the section spine."""
        secs = []
        for x in sections:
            if isinstance(x, dict) and (x.get("kind") == "face" or isinstance(x.get("face"), dict)):
                secs.append({"face": _refs(x)[0]})
            elif isinstance(x, Sketch) or isinstance(x, str):
                secs.append({"sketch": self._ref(x), "select": "auto"})
            elif isinstance(x, tuple) and len(x) == 2:
                secs.append({"sketch": self._ref(x[0]), "at": [_pt(x[1])]})
            elif isinstance(x, dict) and "point" in x:
                secs.append({"point": self._target(x["point"])})
            else:
                secs.append({"point": self._target(x)})
        data = {"sections": secs, "ruled": bool(ruled), "closed": bool(closed), "op": op, "common_knots": True}
        self._loft_controls(data, guides, rails, centerline, guide_tolerance)
        if bodies is not None:
            data["bodies"] = list(bodies)
        return self._feature_result(self._add_feature("loft", name, data, after, preview), preview)

    def _loft_controls(self, data, guides, rails, centerline, tolerance):
        if guides is not None and rails is not None:
            raise ValueError("use guides or its rails alias, not both")
        selected = guides if guides is not None else rails
        if selected is not None:
            if isinstance(selected, (dict, Element, str, Sketch, ProjectedCurve, HelixCurve)):
                selected = [selected]
            elif isinstance(selected, tuple) and len(selected) == 2 and isinstance(selected[0], Sketch):
                selected = [selected]
            data["guides"] = [self._curves(g) for g in selected]
            data["guide_tolerance"] = _ex(tolerance)
        if centerline is not None:
            data["centerline"] = self._curves(centerline)

    def fillet(self, name=None, edges=None, radius=None, faces=None, kind="constant", radius2=None,
               points=None, sets=None, rule=None, corners="rolling_ball", after=None, preview=False,
               radii=None, swap_ends=False):
        """Round edges (Fusion's Fillet).

        edges / faces: selection items, Elements (d.edges()...), (body, 'edge', topo) tuples or
            stored references; a face rounds all its edges
        kind: constant | chord (radius = chord length) | variable (radius at the start,
            radius2 at the end, points=[(at 0..1, radius), ...] between, piecewise) | spline (SolidCraft's:
            radius at the start, radii=[r1, r2, r3] its control radii, radius2 at the end: a smooth cubic
            B-spline of two spans along each edge; swap_ends=True starts it at the edges' far ends)
        sets: more [{'edges', 'faces', 'radius', 'kind', ...}] with their own radii
        rule: a rule fillet, re-evaluated every regeneration: 'all', or
            {'type': 'all' | 'between', 'bodies': [...], 'faces': [...], 'features': [...],
             'faces2': [...], 'features2': [...], 'topology': 'all' | 'concave' | 'convex'}
        radius="fit": read off the scan across the edges (cc.scan), kept with its evidence; d.refit"""
        if _is_fit(radius):
            return _fitted(self, "fillet", name, _args(locals()))
        if radius is None:
            raise ValueError("give a radius")
        data = {"radius": _ex(radius), "kind": kind, "corners": corners}
        if edges is not None:
            data["edges"] = _refs(edges)
        if faces is not None:
            data["faces"] = _refs(faces)
        if radius2 is not None:
            data["radius2"] = _ex(radius2)
        if points:
            data["points"] = [{"at": _ex(a), "radius": _ex(r)} for a, r in points]
        if radii is not None:
            data["radii"] = [_ex(r) for r in radii]
        if swap_ends:
            data["swap_ends"] = True
        if sets:
            data["sets"] = [self._edge_set(s_, ("radius", "radius2")) for s_ in sets]
        if rule is not None:
            data["rule"] = self._rule(rule)
        return self._feature_result(self._add_feature("fillet", name, data, after, preview), preview)

    def chamfer(self, name=None, edges=None, distance=None, type="equal", distance2=None, angle=None,
                flip=False, faces=None, sets=None, corners="chamfer", after=None, preview=False):
        """Bevel edges (Fusion's Chamfer). type: equal | two_distances | distance_angle;
        flip puts distance 1 on the edge's other face. distance="fit": read off the scan (cc.scan); d.refit"""
        if _is_fit(distance):
            return _fitted(self, "chamfer", name, _args(locals()))
        if distance is None:
            raise ValueError("give a distance")
        data = {"type": type, "distance": _ex(distance), "flip": bool(flip), "corners": corners}
        if edges is not None:
            data["edges"] = _refs(edges)
        if faces is not None:
            data["faces"] = _refs(faces)
        if distance2 is not None:
            data["distance2"] = _ex(distance2)
        if angle is not None:
            data["angle"] = _ex(angle)
        if sets:
            data["sets"] = [self._edge_set(s_, ("distance", "distance2", "angle")) for s_ in sets]
        return self._feature_result(self._add_feature("chamfer", name, data, after, preview), preview)

    def _edge_set(self, s_, exprs):
        out = dict(s_)
        for k in ("edges", "faces"):
            if k in out:
                out[k] = _refs(out[k])
        for k in exprs:
            if k in out:
                out[k] = _ex(out[k])
        if "points" in out:
            out["points"] = [{"at": _ex(a), "radius": _ex(r)} for a, r in out["points"]]
        if "radii" in out:
            out["radii"] = [_ex(r) for r in out["radii"]]
        return out

    def _rule(self, rule):
        if isinstance(rule, str):
            return {"type": rule}
        out = dict(rule)
        for k in ("faces", "faces2"):
            if k in out:
                out[k] = _refs(out[k])
        for k in ("features", "features2"):
            if k in out:
                out[k] = [self._ref(f) for f in out[k]]
        if "bodies" in out:
            out["bodies"] = [self.body(b)["id"] for b in out["bodies"]]
        return out

    @staticmethod
    def _feature_result(r, preview):
        if preview or r is None:
            return r
        return r.get("summary") or r["name"]

    # ---- body features
    def _bodies(self, bodies):
        if isinstance(bodies, (str, dict)):
            bodies = [bodies]
        index = {}
        rows = json.loads(self._doc.body_index_json())
        for row in rows:
            index.setdefault(row["id"], row["id"])
            index.setdefault(row["name"], row["id"])
        for row in rows:
            for alias in row.get("aliases", []):
                index.setdefault(alias, row["id"])
        out = []
        for b in bodies:
            ref = b if isinstance(b, str) else b["id"]
            if ref not in index:
                raise KeyError("no body %r" % (ref,))
            out.append(index[ref])
        return out

    def _simple(self, type_, name, after, preview, **fields):
        data = {}
        for k, v in fields.items():
            if v is None:
                continue
            if k in ("bodies", "tools_bodies"):
                data["bodies"] = self._bodies(v)
            else:
                data[k] = self._val(k, v)
        return self._feature_result(self._add_feature(type_, name, data, after, preview), preview)

    def shell(self, name=None, faces=None, thickness=None, bodies=None, direction="inside", join="arc",
              after=None, preview=False):
        """Shell (Fusion's): remove `faces` and keep a wall `thickness` thick; with bodies= and
        no faces, hollow them (a closed void). direction: inside | outside."""
        return self._simple("shell", name, after, preview, faces=faces, thickness=thickness, bodies=bodies,
                            direction=direction, join=join)

    def combine(self, name=None, target=None, tools=None, op="join", keep_tools=False, new_body=False,
                after=None, preview=False):
        """Combine bodies: join | cut | intersect the tool bodies with the target."""
        data = {"target": self._bodies(target)[0], "tools": self._bodies(tools), "op": op,
                "keep_tools": bool(keep_tools), "new_body": bool(new_body)}
        return self._feature_result(self._add_feature("combine", name, data, after, preview), preview)

    def _copies(self, data, bodies, features, faces):
        if bodies is not None:
            data["type"] = "bodies"
            data["bodies"] = self._bodies(bodies)
        elif features is not None:
            data["type"] = "features"
            data["features"] = [self._ref(f) for f in features]
        elif faces is not None:
            data["type"] = "faces"
            data["faces"] = _refs(faces)
        else:
            raise ValueError("give bodies=, features= or faces=")

    def mirror(self, name=None, plane=None, bodies=None, features=None, faces=None, op="auto",
               after=None, preview=False, plane2=None):
        """Mirror bodies (new copies, op='new'; joined, op='join'; the default 'auto': joined when every body touches a
        copy of itself, else new), features (their solids again, mirrored) or faces (the features that made them) across
        a plane. op='replace' reflects the selected bodies in place, keeping their IDs and face references instead of
        adding copies (useful in a configuration branch). Replace uses one plane and only accepts bodies.
        plane2: SolidWorks' Secondary Mirror Plane, across it too, the first copy with it (three copies)."""
        data = {"plane": self._target(plane), "op": op}
        if plane2 is not None:
            data["plane2"] = self._target(plane2)
        self._copies(data, bodies, features, faces)
        return self._feature_result(self._add_feature("mirror", name, data, after, preview), preview)

    def rectangular_pattern(self, name=None, direction="X", count=2, spacing=None, direction2=None,
                            count2=None, spacing2=None, bodies=None, features=None, faces=None,
                            distribution="spacing", symmetric=False, skip=None, op="new", after=None,
                            preview=False, flip=False, flip2=False):
        """Rectangular pattern of bodies, features or faces along one or two directions
        ("X", an edge, a plane's normal ...). distribution: spacing | extent (spacing = total).
        flip, flip2: the other way along that direction."""
        data = {"kind": "rectangular", "direction": self._target(direction), "count": _ex(count),
                "distribution": distribution, "symmetric": bool(symmetric), "op": op, "flip": bool(flip), "flip2": bool(flip2)}
        if spacing is not None:
            data["spacing"] = _ex(spacing)
        if direction2 is not None:
            data["direction2"] = self._target(direction2)
            data["count2"] = _ex(count2 if count2 is not None else 2)
            if spacing2 is not None:
                data["spacing2"] = _ex(spacing2)
        if skip:
            data["skip"] = list(skip)
        self._copies(data, bodies, features, faces)
        return self._feature_result(self._add_feature("pattern", name, data, after, preview), preview)

    def circular_pattern(self, name=None, axis="Z", count=4, angle=None, bodies=None, features=None,
                         faces=None, symmetric=False, skip=None, op="new", after=None, preview=False, flip=False):
        """Circular pattern about an axis; angle=None: a full turn (count spread over 360 deg). flip: the other way round.
        symmetric (with an angle): count in all, as Fusion's Quantity, centred on the original over the angle (an even
        count: the extra one the positive way). (Features made before kept the count each side: data "count_total".)"""
        data = {"kind": "circular", "axis": self._target(axis), "count": _ex(count),
                "symmetric": bool(symmetric), "op": op, "flip": bool(flip), "count_total": True}
        if angle is not None:
            data["angle"] = _ex(angle)
        if skip:
            data["skip"] = list(skip)
        self._copies(data, bodies, features, faces)
        return self._feature_result(self._add_feature("pattern", name, data, after, preview), preview)

    def _layout_pattern(self, kind, name, data, bodies, features, anchor, op, after, preview):
        data.update(kind=kind, op=op)
        if anchor is not None: data["anchor"] = self._target(anchor)
        self._copies(data, bodies, features, None)
        return self._feature_result(self._add_feature("pattern", name, data, after, preview), preview)

    def table_pattern(self, name=None, positions=None, plane="XY", bodies=None, features=None, anchor=None, op="new", after=None, preview=False):
        """Place seed copies at XY/XYZ coordinates on plane; the anchor defaults to the seed bounding-box center."""
        if isinstance(positions, (str, os.PathLike)):
            import csv
            with open(positions, newline="", encoding="utf-8-sig") as source:
                sample = source.read(4096); source.seek(0)
                positions = [row for row in csv.reader(source, csv.Sniffer().sniff(sample, delimiters=",\t; ")) if row]
        return self._layout_pattern("table", name, dict(positions=[list(p) for p in positions or []], plane=self._target(plane)), bodies, features, anchor, op, after, preview)

    def sketch_pattern(self, name=None, sketch=None, points=None, bodies=None, features=None, anchor=None, op="new", after=None, preview=False):
        """Associate copies with a sketch's points, or with selected point references."""
        data = {"source": {"sketch": (sketch.id if isinstance(sketch, Sketch) else str(sketch))}} if sketch is not None else {"points": [self._target(p) for p in points or []]}
        return self._layout_pattern("sketch", name, data, bodies, features, anchor, op, after, preview)

    def fill_pattern(self, name=None, boundary=None, spacing=10, spacing2=None, margin=0, stagger=False, bodies=None, features=None, anchor=None, op="new", after=None, preview=False):
        """Fill a planar face with seed copies, reserving a conservative footprint and edge margin."""
        return self._layout_pattern("fill", name, dict(boundary=_ref1(boundary), spacing=_ex(spacing), spacing2=_ex(spacing if spacing2 is None else spacing2),
            margin=_ex(margin), stagger=bool(stagger)), bodies, features, anchor, op, after, preview)

    def variable_pattern(self, name=None, feature=None, instances=None, parameter="distance", bodies=None, after=None, preview=False):
        """Rebuild a seed per instance: rows [dx,dy,dz,value], or {offset, dimensions} dictionaries."""
        data = dict(kind="variable", feature=str(feature), parameter=parameter, instances=list(instances or []))
        if bodies is not None: data["bodies"] = self._bodies(bodies)
        return self._feature_result(self._add_feature("pattern", name, data, after, preview), preview)

    def path_pattern(self, name=None, path=None, count=3, spacing=None, bodies=None, features=None,
                     faces=None, distribution="spacing", orientation="identical", skip=None, op="new",
                     after=None, preview=False):
        """Pattern along a path (sketch curves / edges); spacing=None spreads them over its
        length. orientation: identical | path (turn with the path)."""
        data = {"kind": "path", "path": self._curves(path), "count": _ex(count), "distribution": distribution,
                "orientation": orientation, "op": op}
        if spacing is not None:
            data["spacing"] = _ex(spacing)
        if skip:
            data["skip"] = list(skip)
        self._copies(data, bodies, features, faces)
        return self._feature_result(self._add_feature("pattern", name, data, after, preview), preview)

    def move_body(self, name=None, bodies=None, x=None, y=None, z=None, axis=None, angle=None,
                  from_point=None, to_point=None, rx=None, ry=None, rz=None, center=None, copy=False,
                  after=None, preview=False, matrix=None):
        """Move / copy bodies: translate (x, y, z), rotate (axis, angle), point to point
        (from_point, to_point), free (x, y, z and rx, ry, rz about center), or matrix (12 numbers, a rigid 3x4 row by row)."""
        if matrix is not None:
            data = {"type": "matrix", "matrix": [float(v) for v in matrix], "bodies": self._bodies(bodies), "copy": bool(copy)}
            return self._feature_result(self._add_feature("move", name, data, after, preview), preview)
        if from_point is not None:
            type_ = "point_to_point"
        elif axis is not None:
            type_ = "rotate"
        elif any(v is not None for v in (rx, ry, rz)):
            type_ = "free"
        else:
            type_ = "translate"
        return self._simple("move", name, after, preview, type=type_, bodies=bodies, x=x, y=y, z=z,
                            axis=axis, angle=angle, from_point=from_point, to_point=to_point, rx=rx,
                            ry=ry, rz=rz, center=center, copy=bool(copy))

    def remove(self, name=None, bodies=None, after=None, preview=False):
        """Fusion's Remove: bodies gone from here on in the timeline."""
        return self._simple("remove", name, after, preview, bodies=bodies)

    def scale(self, name=None, bodies=None, factor=None, factors=None, point=None, after=None,
              preview=False):
        """Scale bodies about a point (default the origin): factor, or factors=(x, y, z)."""
        f = [_ex(v) for v in factors] if factors is not None else None
        return self._simple("scale", name, after, preview, bodies=bodies, factor=factor, factors=f,
                            point=point)

    def split_body(self, name=None, bodies=None, tool=None, extend=True, after=None, preview=False):
        """Split bodies with a plane, a face (extended) or another body."""
        return self._simple("split_body", name, after, preview, bodies=bodies,
                            tool=self._target(tool) if not (isinstance(tool, str) and self._is_body(tool)) else self.body(tool)["id"],
                            extend=bool(extend))

    def _is_body(self, ref):
        try:
            self.body(ref)
            return True
        except KeyError:
            return False

    # ---- solids made whole, on a plane (each centred there; op as an extrude's)
    def _primitive(self, kind, name, plane, center, op, after, preview, **sizes):
        data = {"kind": kind, "op": op}
        if plane is not None:
            data["plane"] = self._target(plane)
        if center is not None:
            data["center"] = [_ex(c) for c in center]
        for k, v in sizes.items():
            if isinstance(v, bool):
                data[k] = v
            elif v is not None:
                data[k] = _ex(v)
        return self._feature_result(self._add_feature("primitive", name, data, after, preview), preview)

    def box(self, name=None, length=None, width=None, height=None, plane=None, center=None, op="new", after=None, preview=False):
        """A box on a plane (default XY), centred on center there, rising along its normal."""
        return self._primitive("box", name, plane, center, op, after, preview, length=length, width=width, height=height)

    def cylinder(self, name=None, diameter=None, height=None, plane=None, center=None, op="new", after=None, preview=False):
        """A cylinder standing on a plane."""
        return self._primitive("cylinder", name, plane, center, op, after, preview, diameter=diameter, height=height)

    def sphere(self, name=None, diameter=None, plane=None, center=None, op="new", after=None, preview=False):
        """A sphere centred on a plane."""
        return self._primitive("sphere", name, plane, center, op, after, preview, diameter=diameter)

    def torus(self, name=None, diameter=None, section=None, plane=None, center=None, op="new", after=None, preview=False):
        """A torus: diameter the ring's, centre to centre of its section; section the tube's."""
        return self._primitive("torus", name, plane, center, op, after, preview, diameter=diameter, section=section)

    def coil(self, name=None, diameter=None, pitch=None, revolutions=None, section=None, left_handed=False, plane=None, center=None,
             op="new", after=None, preview=False, height=None, section_shape="circular", section_position="center", taper=None):
        """A coil (Fusion's): a bar wound round the plane's normal, rising `pitch` a turn. Any two of pitch, revolutions and
        height. section: its size; section_shape: "circular" (round, square to the helix) | "square" | "triangle_external"
        (its point outwards) | "triangle_internal" (inwards), these in the plane through the axis (an equilateral triangle
        `section` along its base, the base along the axis). section_position: "center" (on the diameter) | "inside" (its
        outer edge on it) | "outside". taper: an angle, the radius shrinking as it rises (negative: growing). op: new | join
        | cut | intersect, so a square or triangular rib or groove round a drum is one feature. Square and triangular ones
        without taper are built face by face (data "exact"; coils made before it are swept as they were): a side at one
        radius a true cylinder, the others ruled B-spline faces, half a turn a face."""
        data = {"kind": "coil", "op": op, "exact": True}
        if plane is not None:
            data["plane"] = self._target(plane)
        if center is not None:
            data["center"] = [_ex(c) for c in center]
        for k, v in (("diameter", diameter), ("pitch", pitch), ("revolutions", revolutions), ("height", height), ("section", section),
                     ("taper", taper)):
            if v is not None:
                data[k] = _ex(v)
        data["left_handed"] = bool(left_handed)
        if section_shape and section_shape != "circular":
            data["section_shape"] = section_shape
        if section_position and section_position != "center":
            data["section_position"] = section_position
        return self._feature_result(self._add_feature("primitive", name, data, after, preview), preview)

    def helix(self, name=None, axis=None, plane=None, center=None, diameter=None, pitch=None, revolutions=None, height=None,
              left_handed=False, taper=None, start_angle=None, after=None, preview=False):
        """An exact helical curve (a path, nothing solid): round `axis` ("Z", an edge, a construction axis, s.ref(line)) from
        its point, or round the normal of `plane` (default "XY") at `center` on it; it starts on the plane's x (or the
        world's X, square to the axis) turned by start_angle, `diameter` across, rising `pitch` a turn: any two of pitch,
        revolutions and height. taper: the radius shrinks as it rises (an angle; negative grows). Returns its name, whose
        .curve is the path to give d.sweep / d.pipe / d.path_pattern: a sweep along it keeps the profile turned with the
        helix about its axis (every point the same distance from it). d.helices: each one's axis, length, points."""
        data = {"diameter": _ex(diameter), "left_handed": bool(left_handed)}
        if axis is not None:
            data["axis"] = self._target(axis)
        if plane is not None:
            data["plane"] = self._target(plane)
        if center is not None:
            data["center"] = [_ex(c) for c in center]
        for k, v in (("pitch", pitch), ("revolutions", revolutions), ("height", height), ("taper", taper), ("start_angle", start_angle)):
            if v is not None:
                data[k] = _ex(v)
        r = self._add_feature("helix", name, data, after, preview)
        if preview:
            return r
        return HelixCurve(r["name"], r.get("id") or r["name"])

    @property
    def curve_features(self):
        """All generated engineering curves, including projected curves."""
        return self.info().get("curve_features", [])

    def _engineering_curve(self, kind, name, data, after, preview):
        data["kind"] = kind
        result = self._add_feature("curve", name, data, after, preview)
        return result if preview else ProjectedCurve(result["name"], result.get("id") or result["name"], self)

    def equation_curve(self, name=None, x="t", y="0", z="0", start=0, end=1, plane="XY", tolerance=0.01, samples=65, after=None, preview=False):
        """A parametric 3D curve. Formulas use t and document parameters; lengths are mm, trigonometric arguments radians."""
        return self._engineering_curve("equation", name, dict(x=str(x), y=str(y), z=str(z), start=_ex(start), end=_ex(end),
            plane=self._target(plane), tolerance=_ex(tolerance), samples=samples), after, preview)

    def composite_curve(self, name=None, curves=None, after=None, preview=False):
        """One reusable, associative path from connected sketch curves and body edges; geometry is exact."""
        return self._engineering_curve("composite", name, dict(curves=self._curves(curves)), after, preview)

    def curve_through_xyz(self, name=None, points=None, plane="XY", closed=False, interpolation="spline",
                          tolerance=0.01, after=None, preview=False):
        """A spatial spline or polyline through an editable table of XYZ length expressions."""
        return self._engineering_curve("xyz", name, dict(points=[[_ex(v) for v in p] for p in points or []],
            plane=self._target(plane), closed=bool(closed), interpolation=interpolation, tolerance=_ex(tolerance)), after, preview)

    def curve_through_points(self, name=None, points=None, closed=False, interpolation="spline",
                             tolerance=0.01, after=None, preview=False):
        """An associative spatial curve through ordered sketch points, vertices and construction points."""
        return self._engineering_curve("reference_points", name, dict(points=[self._target(p) for p in points or []],
            closed=bool(closed), interpolation=interpolation, tolerance=_ex(tolerance)), after, preview)

    def intersection_curve(self, name=None, faces=None, tools=None, after=None, preview=False):
        """Reusable 3D intersections between two sets of trimmed faces."""
        return self._engineering_curve("intersection", name, dict(faces=_refs(faces), tools=_refs(tools)), after, preview)

    def face_curves(self, name=None, face=None, u_count=4, v_count=4, after=None, preview=False):
        """Trimmed isoparametric curves in the face's U and V directions."""
        return self._engineering_curve("face", name, dict(face=_ref1(face), u_count=u_count, v_count=v_count), after, preview)

    def spline_on_surface(self, name=None, face=None, points=None, tolerance=0.01, after=None, preview=False):
        """A spline through normalized UV pairs, retained on the selected support face."""
        return self._engineering_curve("spline_on_surface", name, dict(face=_ref1(face), points=[list(p) for p in points or []], tolerance=_ex(tolerance)), after, preview)

    def offset_on_surface(self, name=None, face=None, curves=None, distance=1, tolerance=0.01, samples=129, after=None, preview=False):
        """Signed geodesic offset of curves on a face; reverse the distance to change side."""
        return self._engineering_curve("offset_on_surface", name, dict(face=_ref1(face), curves=self._curves(curves), distance=_ex(distance),
            tolerance=_ex(tolerance), samples=samples), after, preview)

    def projected_curve(self, name=None, sketch=None, faces=None, second_sketch=None, direction=None,
                        reverse=False, both_directions=False, after=None, preview=False):
        """Project a whole sketch onto trimmed faces, or combine two sketches on non-parallel planes.

        Specify exactly one of faces or second_sketch. Faces projection defaults to the sketch's positive normal;
        direction takes an axis/plane reference, reverse flips it, and both_directions projects either way.
        The associative result is a 3D curve usable by sweep, pipe and path pattern. Construction curves are omitted.
        Multiple disconnected results are available through result.ref(index) and d.projected_curves.
        """
        if sketch is None or (faces is None) == (second_sketch is None):
            raise ValueError("Give a source sketch and exactly one of faces or second_sketch")
        if second_sketch is not None and (direction is not None or reverse or both_directions):
            raise ValueError("Direction options apply only to sketch-on-faces projection")
        def sketch_ref(value):
            if isinstance(value, dict):
                return dict(value)
            if isinstance(value, Sketch) and value.design is not self:
                raise ValueError("Projected Curve sketches must belong to this design; derive cross-file sketches first")
            feature = self._feature(self._ref(value), sketch=True)
            if feature["type"] != "sketch":
                raise ValueError("Projected Curve requires a planar sketch")
            return {"sketch": feature["id"]}
        data = {"source": sketch_ref(sketch), "mode": "faces" if faces is not None else "sketches"}
        if faces is not None:
            data.update(faces=_refs(faces), reverse=bool(reverse), both_directions=bool(both_directions))
            if direction is not None:
                data["direction"] = self._target(direction)
        else:
            data["target"] = sketch_ref(second_sketch)
        result = self._add_feature("projected_curve", name, data, after, preview)
        return result if preview else ProjectedCurve(result["name"], result.get("id") or result["name"], self)

    @property
    def projected_curves(self):
        """Generated features with their connected curves, refs, lengths and sampled 3D points (mm)."""
        return self.info().get("projected_curves", [])

    def gear(self, name=None, teeth=None, module=None, width=None, pressure_angle="20 deg", helix_angle=0, kind="spur",
             profile_shift=0, backlash=0, root_fillet=None, bore=None, plane=None, center=None, rotation=None, op="new",
             left_handed=None, herringbone=False, rim=None, mesh_with=None, mesh_angle=None, root=None, tip_reduction=None,
             tip_shortening=False, after=None, preview=False):
        """An involute gear (Fusion's Spur Gear script, SolidWorks Toolbox's gears) standing on `plane` (default XY) at
        `center`, `width` up its normal. kind: "spur" | "helical" (helix_angle needed) | "internal" (a ring gear, rim its
        outside diameter). module: a helical gear's normal module, pressure_angle its normal one (20 deg); helix_angle
        (negative or left_handed: left hand); herringbone: two halves of opposite hand. profile_shift in modules (moves the
        tip and root circles and thickens the tooth by 2 x m tan(alpha)); backlash: the pair's play at the pitch circle,
        each gear's teeth thinned by half of it; root_fillet: a radius (0.38 module); bore: a hole's diameter; rotation:
        tooth 0 on the plane's x turned by it. The flanks are exact involutes (B-splines within 1e-8 mm), the root a fillet;
        a helical gear is the profile screwed along the axis. Its sizes are parameters (teeth, module, ...): d.set or d.edit
        regenerates it. mesh_with: another gear (its name): this one placed at the working centre distance in its plane
        (mesh_angle: the direction from it), turned to mesh, its module, pressure angle, helix angle (the hand opposite, or
        the same with an internal gear) taken from it unless given; it follows when that gear changes. op as an extrude's
        ("component": into a new component, for joints). The timeline row's "details"["gear"] has its diameters, tooth
        thickness, lead, centre distance; faces are named "<fid>:gear/bore", ".../t<k>.flank+", ...
        root: "fillet" (default: a round tangent to the root circle and the flank) | "trochoid" (an external gear's root as a hob
        cuts it: the rack's tip round, root_fillet, sweeping trochoids; under 17 teeth at 20 deg undercut comes out of it;
        details["root"]: join_radius, undercut, fit). tip_reduction: k, the tip circle taken in by k modules (a shifted pair's);
        tip_shortening=True with mesh_with: k worked out for the pair (details["tip_reduction"]), as d.gear_pair does."""
        data = {"teeth": _ex(teeth), "width": _ex(width), "op": op}
        if module is not None:
            data["module"] = _ex(module)
        if pressure_angle is not None and (mesh_with is None or pressure_angle != "20 deg"):
            data["pressure_angle"] = _ex(pressure_angle)
        if helix_angle not in (None, 0, "0", "0 deg"):
            data["helix_angle"] = _ex(helix_angle)
        if kind and kind != "spur":
            data["kind"] = kind
        for k, v in (("profile_shift", profile_shift), ("backlash", backlash)):
            if v not in (None, 0, "0"):
                data[k] = _ex(v)
        for k, v in (("root_fillet", root_fillet), ("bore", bore), ("rim", rim), ("rotation", rotation), ("mesh_angle", mesh_angle)):
            if v is not None:
                data[k] = _ex(v)
        if left_handed is not None:
            data["left_handed"] = bool(left_handed)
        if herringbone:
            data["herringbone"] = True
        if root not in (None, "fillet"):
            data["root"] = root
        if tip_reduction not in (None, 0, "0"):
            data["tip_reduction"] = _ex(tip_reduction)
        if tip_shortening:
            data["tip_shortening"] = True
        if plane is not None:
            data["plane"] = self._target(plane)
        if center is not None:
            data["center"] = [_ex(c) for c in center]
        if mesh_with is not None:
            data["mesh_with"] = self._feature(self._ref(str(mesh_with)))["id"]
        return self._feature_result(self._add_feature("gear", name, data, after, preview), preview)

    def gear_pair(self, name=None, teeth=None, module=None, width=None, pressure_angle="20 deg", helix_angle=0, kind="spur",
                  profile_shift=(0, 0), backlash=0, root_fillet=None, bore=(None, None), plane=None, center=None, angle=None,
                  op="new", left_handed=False, herringbone=False, rim=None, root=None, tip_shortening=True):
        'CleanCAD gear pair.'
        z1, z2 = teeth
        if isinstance(name, (tuple, list)):
            n1, n2 = name
        elif name:
            n1, n2 = name + "1", name + "2"
        else:
            n1 = n2 = None
        pair = lambda v: tuple(v) if isinstance(v, (tuple, list)) else (v, v)
        x1, x2 = pair(profile_shift)
        b1, b2 = pair(bore)
        common = dict(width=width, backlash=backlash, root_fillet=root_fillet, op=op, root=root)
        shifted = tip_shortening and any(v not in (None, 0, "0") for v in (x1, x2))
        helical = kind == "helical" or helix_angle not in (None, 0, "0", "0 deg")
        first = self.gear(n1, z1, module, pressure_angle=pressure_angle, helix_angle=helix_angle,
                          kind="helical" if helical else "spur", profile_shift=x1, bore=b1, plane=plane, center=center,
                          left_handed=left_handed, herringbone=herringbone, **common)
        second = self.gear(n2, z2, None, pressure_angle=None, helix_angle=None,
                           kind="internal" if kind == "internal" else "helical" if helical else "spur",
                           profile_shift=x2, bore=b2, herringbone=herringbone, rim=rim, mesh_with=str(first),
                           mesh_angle=angle, tip_shortening=shifted, **common)
        if shifted:
            k = next((g.get("tip_reduction", 0) for g in self.gears if g["name"] == str(second)), 0)
            if k > 1e-12:
                first = self.edit(str(first), tip_reduction=repr(float(k)))
        return first, second

    @property
    def gears(self):
        """The gears: [{"name", "id", ...the timeline row's details["gear"]: "pitch_diameter", "base_diameter", "tip_diameter",
        "root_diameter", "tooth_thickness", "teeth", "rotation", "center_distance"?, ...}]."""
        out = []
        for row in self.info().get("timeline", []):
            g = (row.get("details") or {}).get("gear")
            if g:
                out.append(dict(g, name=row.get("name"), id=row.get("id")))
        return out

    @property
    def helices(self):
        """The helices: [{"id", "name", "origin", "axis", "x", "length", "edges", "curve", "points"}] (mm, world)."""
        return self.info().get("helices", [])

    def pipe(self, name=None, path=None, diameter=None, wall=None, op="new", after=None, preview=False):
        """A round pipe along joined curves (sketch refs or edges); wall= makes it hollow."""
        data = {"kind": "pipe", "op": op, "path": self._path(path), "diameter": _ex(diameter)}
        if wall is not None:
            data["wall"] = _ex(wall)
        return self._feature_result(self._add_feature("primitive", name, data, after, preview), preview)

    def emboss(self, name=None, sketch=None, face=None, depth=None, mode="emboss", profiles="auto", flip=False, after=None, preview=False):
        """A sketch's profiles raised off a face or sunk into it (mode="deboss"), following the face's shape: projected
        along the sketch's normal (flip: the other way first, for a round face marked on its far side)."""
        data = {"profiles": self._profiles(sketch, profiles), "face": _ref1(face), "depth": _ex(depth), "mode": mode, "flip": bool(flip)}
        return self._feature_result(self._add_feature("emboss", name, data, after, preview), preview)

    def align(self, name=None, bodies=None, from_=None, to=None, flip=False, copy=False, after=None, preview=False):
        """Move bodies so one thing lines up with another: planar faces meet (flip: facing the same way), round faces
        and axes share an axis, points meet."""
        data = {"bodies": self._bodies(bodies), "from": self._target(from_), "to": self._target(to), "flip": bool(flip), "copy": bool(copy)}
        return self._feature_result(self._add_feature("align", name, data, after, preview), preview)

    def silhouette_split(self, name=None, direction=None, bodies=None, after=None, preview=False):
        """Cut bodies along the outline they show from a direction (default all bodies)."""
        data = {"direction": self._target(direction)}
        if bodies is not None:
            data["bodies"] = self._bodies(bodies)
        return self._feature_result(self._add_feature("silhouette_split", name, data, after, preview), preview)

    def base_feature(self, name=None, bodies=None):
        """Bodies frozen as they are: a base feature holding them, the originals removed after it, one undo step. Nothing
        upstream reaches them from here on."""
        ids = self._bodies(bodies)
        return json.loads(self._doc.freeze_bodies(json.dumps(ids), name or ""))

    def thicken(self, name=None, faces=None, thickness=None, direction="one", flip=False, op="new",
                after=None, preview=False):
        """Thicken faces into a solid (one side, or symmetric)."""
        return self._simple("thicken", name, after, preview, faces=faces, thickness=thickness,
                            direction=direction, flip=bool(flip), op=op)

    def boundary_fill(self, name=None, tools=None, cells="all", op="new", after=None, preview=False):
        """Boundary fill: the closed cells the tools (planes, faces, bodies) make; cells: 'all'
        or points inside the ones to keep."""
        ts = []
        for t in tools:
            if isinstance(t, str) and self._is_body(t):
                ts.append(self.body(t)["id"])
            else:
                ts.append(self._target(t))
        data = {"tools": ts, "op": op,
                "cells": cells if isinstance(cells, str) else [[_ex(c) for c in p] for p in cells]}
        return self._feature_result(self._add_feature("boundary_fill", name, data, after, preview), preview)

    # ---- face features
    def offset_face(self, name=None, faces=None, distance=None, after=None, preview=False):
        """Offset faces along their normals (planar faces move; neighbours follow)."""
        return self._simple("offset_face", name, after, preview, faces=faces, distance=distance)

    def press_pull(self, name=None, faces=None, distance=None, after=None, preview=False):
        """Press Pull on faces: an offset face (Fusion's does that for faces)."""
        return self.offset_face(name, faces, distance, after, preview)

    def move_face(self, name=None, faces=None, x=None, y=None, z=None, axis=None, angle=None,
                  after=None, preview=False):
        """Move planar faces (translate, or rotate about an axis); the body follows."""
        return self._simple("move_face", name, after, preview, faces=faces, x=x, y=y, z=z, axis=axis,
                            angle=angle)

    def delete_face(self, name=None, faces=None, after=None, preview=False):
        """Delete faces; the neighbours extend to close the gap (fillets, holes, bosses go)."""
        return self._simple("delete_face", name, after, preview, faces=faces)

    def replace_face(self, name=None, faces=None, target=None, after=None, preview=False):
        """Replace faces with a plane (or a planar face's plane)."""
        return self._simple("replace_face", name, after, preview, faces=faces, target=target)

    def draft(self, name=None, faces=None, plane=None, angle=None, flip=False, symmetric=False, after=None, preview=False):
        """Draft faces about a fixed plane (pull direction: its normal; flip reverses). symmetric: both sides of the plane, each away from it.
        angle="fit": read off the scan (cc.scan), kept with its evidence; d.refit"""
        if _is_fit(angle):
            return _fitted(self, "draft", name, _args(locals()))
        return self._simple("draft", name, after, preview, faces=faces, plane=plane, angle=angle,
                            flip=bool(flip), symmetric=bool(symmetric))

    def split_face(self, name=None, faces=None, tool=None, extend=True, after=None, preview=False):
        """Split faces with a plane, a face or a body."""
        t = self.body(tool)["id"] if isinstance(tool, str) and self._is_body(tool) else self._target(tool)
        return self._simple("split_face", name, after, preview, faces=faces, tool=t, extend=bool(extend))

    def rib(self, name=None, sketch=None, thickness=None, curves=None, direction="symmetric", flip=False,
            flip_depth=None, extend=True, bodies=None, after=None, preview=False):
        """Rib from open sketch lines: thick across the sketch plane, filling to the body."""
        data = {"sketch": self._ref(sketch), "thickness": _ex(thickness), "direction": direction,
                "flip": bool(flip), "extend": bool(extend)}
        if curves is not None:
            data["curves"] = [str(c) for c in curves]
        if flip_depth is not None:
            data["flip_depth"] = bool(flip_depth)
        if bodies is not None:
            data["bodies"] = self._bodies(bodies)
        return self._feature_result(self._add_feature("rib", name, data, after, preview), preview)

    def web(self, name=None, sketch=None, thickness=None, depth=None, curves=None, flip=False, extend=True,
            bodies=None, after=None, preview=False):
        """Web from sketch lines: thick in the sketch plane, down (depth, or to the body)."""
        data = {"sketch": self._ref(sketch), "thickness": _ex(thickness), "flip": bool(flip),
                "extend": bool(extend)}
        if depth is not None:
            data["depth"] = _ex(depth)
        if curves is not None:
            data["curves"] = [str(c) for c in curves]
        if bodies is not None:
            data["bodies"] = self._bodies(bodies)
        return self._feature_result(self._add_feature("web", name, data, after, preview), preview)

    def edit(self, feature, **fields):
        """Change a feature's fields: d.edit("plate", distance="t*2", op="join"). Returns its FeatureSummary (what the edit
        changed); in strict mode a failure is undone and raised (FeatureFailed)."""
        self._check_fields(feature, fields)
        if "toward" in fields:
            fields = dict(fields)
            toward = fields.pop("toward")
            f = self._feature(feature)
            if f["type"] != "extrude" or "sketch" not in f["data"].get("profiles", {}):
                raise ValueError("d.edit's toward= is for an extrude of a sketch; else set flip= (or the offset's sign)")
            if (fields.get("direction") or f["data"].get("direction")) == "symmetric":
                raise ValueError("toward=: a symmetric extrude goes both ways, there's no side to choose")
            normal, origin = self._sketch_frame(f["data"]["profiles"]["sketch"])
            fields["flip"] = self._toward_flip(toward, fields.get("flip"), normal, origin,
                                               fields.get("distance", f["data"].get("distance")), "the profile")
        data = {}
        for k, v in fields.items():
            if v is None:
                data[k] = None
            elif k in self._EXPR_KEYS and isinstance(v, (int, float, str)) and not isinstance(v, bool):
                data[k] = _ex(v)
            elif k == "cut" and self._feature(feature)["type"] == "standard_part":
                data[k] = self._standard_cut(v)   # (False: off)
            elif k == "profile":
                data[k] = self._wall_profile(v)
            elif k == "profiles":
                f = self._feature(feature)
                prof = {"sketch": f["data"]["profiles"]["sketch"]}
                if isinstance(v, str):
                    prof["select"] = v
                else:
                    prof["at"] = [_pt(p) for p in v]
                data[k] = prof
            elif k == "limits" and isinstance(v, dict):
                # A joint's {'rotation': (min, max, rest)}, as d.joint takes them (a tuple stored as a list was no limit)
                data[k] = self._limits(v)
            else:
                data[k] = self._val(k, v)
        before = self._state() if self.__dict__.get("_batch") is None else None
        depth = self._doc.undo_depth
        if ("to" in fields or "extent" in fields) and self._feature(feature)["type"] == "hole":
            if fields.get("to") is not None:
                data["to"] = self._target(fields["to"])
                data["extent"] = "to"
            if "extent" in data:
                if data["extent"] != "to":
                    data["to"] = None
                if data["extent"] != "distance":
                    data["depth"] = None
        r = self._op("feature.edit", feature=self._ref(feature), data=data)
        return self._settle(r, before, depth, "edit")

    def _check_fields(self, feature, fields):
        """A field name that's a near miss of one the feature has (or its method takes) is a typo: said, rather than
        stored where nothing reads it (d.edit("E", distanse=...) changed nothing, quietly)."""
        import difflib
        import inspect
        f = self._feature(feature, data=False)
        known = set(f.get("data_keys", [])) | set(self._EXPR_KEYS)
        for typ in (f.get("type"), f.get("data_kind")):
            method = getattr(self, FEATURE_METHODS.get(typ, "") or "", None) if typ else None
            if callable(method):
                try:
                    known |= set(inspect.signature(method).parameters)
                except (TypeError, ValueError):
                    pass
        for k in fields:
            if k in known or k.rstrip("0123456789") in known or k.startswith("_"):   # (a second side's: flip2, extent2)
                continue
            close = difflib.get_close_matches(k, sorted(known), n=1, cutoff=0.75)
            if close:
                raise ValueError("%s has no field %r: did you mean %r?" % (f.get("name", feature), k, close[0]))

    def delete(self, feature):
        self._op("feature.delete", feature=self._ref(feature))

    def rename(self, feature, new_name):
        self._op("feature.rename", feature=self._ref(feature), name=new_name)

    def suppress(self, feature, suppressed=True):
        self._op("feature.suppress", feature=self._ref(feature), suppressed=suppressed)

    def unsuppress(self, feature):
        """Build a suppressed feature again (= suppress(feature, False))."""
        self.suppress(feature, False)

    resume = unsuppress

    def disregard_warning(self, feature, disregard=True):
        """Set a feature's warnings aside, as they read now (the timeline's Disregard Warning): its status is "ok", the
        texts under its info()["timeline"] row's "disregarded". A warning of another text shows again; an error can't be
        disregarded (OpError). disregard=False: shown again. One undo step, saved with the design."""
        self._op("feature.disregard_warning", feature=self._ref(feature), disregard=bool(disregard))

    @property
    def disregarded_warnings(self):
        """{feature name: [warning texts]} the user set aside."""
        definition = self._metadata()
        names = {f["id"]: f["name"] for f in definition["features"]}
        return {names.get(k, k): v for k, v in definition.get("disregardedWarnings", {}).items()}

    def move(self, feature, after):
        """Move a feature to just after another (after=None: to the start)."""
        self._op("feature.move", feature=self._ref(feature), after=self._ref(after))

    def rollback(self, feature=None):
        """Put the timeline marker after `feature` (None: at the end)."""
        self._op("timeline.rollback", to=self._ref(feature))

    def _solid_volume(self):
        """The volume of every solid body now, integrated exactly (d.measure's, not d.bodies' quick one)."""
        return sum(self.measure(b)["volume"] for b in self.bodies if b.get("kind") == "solid")

    def compare_volumes(self, expected, tol=1e-3):
        """Step by step against another CAD's numbers (Fusion's, its marker rolled item by item): expected {feature name:
        volume mm3} or [(name, volume), ...], the volume of all solids with the timeline's marker just after that feature.
        Each is measured so here (d.measure: exact), in the timeline's order, and the marker put back where it was (nothing
        stays: no undo step). ok: within tol of it, relative (to at least 1 mm3). Returns {"steps": [{"feature", "expected",
        "got", "diff" (got - expected), "ok"}], "first_divergence": the first that isn't (a name not in the timeline:
        got None), or None}; printed, a table."""
        items = list(expected.items()) if isinstance(expected, dict) else [tuple(x) for x in expected]
        timeline = self.info()["timeline"]
        order = {f["name"]: i for i, f in enumerate(timeline)}
        ids = {f["name"]: f["id"] for f in timeline}
        known = sorted((it for it in items if it[0] in order), key=lambda it: order[it[0]])
        missing = [it for it in items if it[0] not in order]
        doc = self._doc
        outer = doc.in_transaction
        marker = self._metadata().get("rollback", -1)
        got = {}
        if not outer:
            doc.begin("Compare volumes")
        try:
            for name, _ in known:
                self._op("timeline.rollback", to=ids[name])
                got[name] = self._solid_volume()
        finally:
            if not outer:
                if doc.in_transaction:
                    doc.abort()   # (the marker as it was, no undo step)
            elif marker is None or marker < 0:
                self._op("timeline.rollback", to=None)
            elif marker > 0:
                self._op("timeline.rollback", to=timeline[marker - 1]["id"])
        steps = []
        for name, want in known + missing:
            have = got.get(name)
            diff = None if have is None else have - float(want)
            steps.append({"feature": name, "expected": float(want), "got": have, "diff": diff,
                          "ok": diff is not None and abs(diff) <= tol * max(abs(float(want)), 1.0)})
        first = next((r["feature"] for r in steps if not r["ok"]), None)
        return VolumeSteps(steps=steps, first_divergence=first)

    def refit(self, feature, fields=None):
        """A feature's numbers given as "fit" (radius="fit", ...) read off the scan again: all of them, or `fields`.
        Returns {"fitted": {field: record}, "was": {...}} (cc.scan.refit)."""
        from .scan_sections import refit
        return refit(self, feature, fields)

    def opacity(self, body, value):
        """See-through bodies: 1 = opaque, 0 = invisible (as Fusion's Opacity Control)."""
        b = self.body(body)
        self._op("body.opacity", body=b["id"], opacity=float(value))

    def appearance(self, items, color="#ffffff", name=None, *, roughness=None, metallic=None,
                   texture=None, texture_scale=None, rotation=0, preset=None):
        """How bodies and faces look: a colour "#rrggbb" (None: back to the default), and the name
        it goes by. Items: bodies (names, ids, d.bodies'), faces (Elements, Selections, selection
        items). A face's follows it through upstream edits. d.bodies reports 'color' and 'surface'.

        Finishes: roughness/metallic in [0,1], PNG/JPEG texture embedded in the design,
        texture_scale in mm (one value or width/height), rotation in degrees. Presets:
        polished_steel, brushed_metal, matte_plastic, carbon_fiber. See export_skin and
        import_skin for a whole-body paint template. These are undoable appearance edits.
        """
        if isinstance(items, (str, dict, tuple)) and not (isinstance(items, dict) and "faces" in items and "kind" in items):
            items = [items]
        bodies, faces = [], []
        for it in items:
            if isinstance(it, str):
                bodies.append(self.body(it)["id"])
            elif isinstance(it, dict) and "volume" in it:
                bodies.append(it["id"])
            elif isinstance(it, dict) and it.get("kind") == "body":
                bodies.append(it["body"])
            else:
                faces.append(_ref1(it))
        args = {"bodies": bodies, "faces": faces, "color": color}
        surface = self._surface_data(roughness, metallic, texture, texture_scale, rotation)
        if preset is not None:
            presets = {"polished_steel": ("#b8bdc3", {"roughness": .08, "metallic": 1.0}),
                       "brushed_metal": ("#b8bdc3", {"roughness": .38, "metallic": 1.0}),
                       "matte_plastic": (color, {"roughness": .85, "metallic": 0.0}),
                       "carbon_fiber": ("#ffffff", {"roughness": .24, "metallic": .25,
                                                   "pattern": "carbon_fiber", "scale": [6, 6]})}
            if preset not in presets:
                raise ValueError("unknown appearance preset: " + str(preset))
            args["color"], defaults = presets[preset]
            surface = {**defaults, **surface}
            name = name or preset.replace("_", " ").title()
        if surface:
            if color is None:
                raise ValueError("a finish needs a base color; use appearance(items, None) to clear it")
            args["surface"] = surface
        if name:
            args["name"] = name
        self._op("appearance.set", **args)

    def _surface_data(self, roughness, metallic, texture, texture_scale, rotation):
        surface = {}
        if roughness is not None:
            surface["roughness"] = float(roughness)
        if metallic is not None:
            surface["metallic"] = float(metallic)
        if texture is not None:
            if texture == "carbon_fiber":
                surface["pattern"] = "carbon_fiber"
            else:
                surface["texture"] = self._picture_data(texture)
        if texture is not None or texture_scale is not None:
            if texture_scale is None:
                texture_scale = (10, 10)
            if isinstance(texture_scale, (int, float)):
                texture_scale = (texture_scale, texture_scale)
            surface["scale"] = list(texture_scale)
        if rotation:
            surface["rotation"] = float(rotation)
        return surface

    @property
    def appearances(self):
        """Saved body and persistent face appearances, including embedded image/finish data."""
        definition = self._definition()
        return {"bodies": definition.get("bodyAppearance", {}), "faces": definition.get("faceAppearance", [])}

    def export_skin(self, body, path, resolution=2048):
        """Export a paintable UV skin: PNG, separate wire/labels PNG, OBJ, and .skin.json.

        Paint the PNG in an image editor, keeping its dimensions and orientation, then
        import_skin(body, painted_png, atlas=original_atlas). This is a UV atlas with
        seams and possible curved-face distortion, not a manufacturing flat pattern.
        """
        body = self.body(body if isinstance(body, str) else body["id"])["id"]
        return json.loads(self._doc.export_skin(body, os.fspath(path), int(resolution)))

    def import_skin(self, body, image, atlas=None, *, roughness=.45, metallic=0):
        """Embed a painted skin on the whole body in one undo step, replacing face paint.

        Geometry must match the exported atlas. Image and mapping are stored in the
        design, so the source files are not needed after saving.
        """
        body = self.body(body if isinstance(body, str) else body["id"])["id"]
        if atlas is None:
            atlas = os.path.splitext(os.fspath(image))[0] + ".skin.json"
        if not isinstance(atlas, dict):
            with open(atlas, encoding="utf-8") as f:
                atlas = json.load(f)
        texture = self._picture_data(image)
        if texture["size"] != [atlas.get("resolution"), atlas.get("resolution")]:
            raise ValueError("skin image dimensions must match the exported atlas")
        self._op("appearance.set", bodies=[body], color="#ffffff", name="Body skin", clear_faces=True,
                 surface={"texture": texture, "skin": atlas, "roughness": float(roughness), "metallic": float(metallic)})

    # ---- pictures in the model, and standard parts (features/Picture.cpp)
    def _picture_data(self, image):
        with open(image, "rb") as f:
            raw = f.read()
        return {"image": base64.b64encode(raw).decode("ascii"), "size": list(_image_size(raw, image))}

    def canvas(self, name=None, image=None, plane=None, width=None, center=None, rotation=None, opacity=None, flip=False, after=None, preview=False):
        """A picture on a plane, to trace: PNG or JPEG, its height following its width. Changes no geometry."""
        data = self._picture_data(image)
        data.update({"plane": self._target(plane), "width": _ex(width), "flip": bool(flip)})
        if center is not None:
            data["center"] = [_ex(v) for v in center]
        if rotation is not None:
            data["rotation"] = _ex(rotation)
        if opacity is not None:
            data["opacity"] = _ex(opacity)
        return self._feature_result(self._add_feature("canvas", name, data, after, preview), preview)

    def decal(self, name=None, image=None, face=None, width=None, center=None, rotation=None, opacity=None, flip=False, after=None, preview=False, mapping="surface"):
        """A picture on a face, flat or curved, following it through edits. Changes no geometry."""
        data = self._picture_data(image)
        data.update({"face": _ref1(face), "width": _ex(width), "flip": bool(flip)})
        if mapping not in ("surface", "planar"):
            raise ValueError("decal mapping must be 'surface' or 'planar'")
        data["mapping"] = mapping
        if center is not None:
            data["center"] = [_ex(v) for v in center]
        if rotation is not None:
            data["rotation"] = _ex(rotation)
        if opacity is not None:
            data["opacity"] = _ex(opacity)
        return self._feature_result(self._add_feature("decal", name, data, after, preview), preview)

    @property
    def pictures(self):
        """[{"id", "kind": "canvas" | "decal", "width", "height", "opacity", "origin", "normal", "x", "body"?}]."""
        return json.loads(self._doc.pictures())

    def standard_part(self, name=None, family=None, size=None, length=None, op="component", plane=None, at=None, center=None,
                      rotation=None, sheet=None, cut=None, after=None, preview=False):
        """A part from the library (d.standard_part_sizes(): every family and size; core/doc/src/features/StandardParts.cpp:
        the numbers and their catalogues). Families: socket_head_screw, button_head_screw, flat_head_screw, hex_bolt,
        shoulder_screw (size: the shoulder Ø, length: the shoulder's), hex_nut, washer, heat_set_insert, clinch_nut (PEM S /
        CLS), flush_clinch_nut (PEM F), standoff (F-F), male_female_standoff, ball_bearing ("684", "MR84ZZ", ...),
        flanged_bearing ("MF63ZZ", "F684"), dowel_pin. Screws, standoffs and pins take a length; a clinch nut sheet= (the sheet's
        thickness: picks its shank). On `plane` (default XY), at its origin, or `center`=(u, v) in it, or `at` a point (taken
        square onto it); `rotation` about its normal. A screw's head on the plane, its shank down; a flat head, an insert, a
        flush nut flush; a flanged bearing's flange on it. op: "component" (default) or "new".

        cut: the part also cuts its mounting hole, a Hole feature of its own ("<name> Hole") right after it, in the component
        it's placed from, made with it in one undo step: True (every other solid there), a body / [bodies], or {"bodies",
        "depth": <length> | "all", "fit": close | normal | loose, "hole": clearance | tapped, "counterbore": True (a socket
        head sunk in ISO 4762's counterbore), "clearance": <length> (added to a bore / seat)}. A screw: an ISO 273 clearance
        hole its length deep (a flat head: its 90 deg countersink too; a shoulder screw: the shoulder's bore, then tapped for
        its thread); a nut, washer or F-F standoff: clearance through; an insert: its bore, length + 1 mm deep; a clinch nut:
        its mounting hole (M3: 4.22) through the sheet; a bearing: its seat (outer Ø, its width deep; sunk in it, top flush; a
        flanged one: to the flange); a pin: its bore. The hole follows the part's edits (plane, place, size, length, cut);
        and its occurrence (moved, driven, a drag captured). d.edit(name, cut=None) takes the hole off; deleting the
        part deletes it. counterbore: a socket head's ISO 4762 counterbore, a button head's dk + 1 x k + 0.4."""
        data = {"family": family, "size": str(size), "op": op}
        if length is not None:
            data["length"] = _ex(length)
        if sheet is not None:
            data["sheet"] = _ex(sheet)
        if plane is not None:
            data["plane"] = self._target(plane)
        if at is not None:
            data["at"] = self._target(at)
        if center is not None:
            data["center"] = [_ex(v) for v in center]
        if rotation is not None:
            data["rotation"] = _ex(rotation)
        c = self._standard_cut(cut)
        if c is not None:
            data["cut"] = c
        return self._feature_result(self._add_feature("standard_part", name, data, after, preview), preview)

    def _standard_cut(self, cut):
        """A standard part's cut= as its data has it (None: no cut)."""
        if cut is None or cut is False:
            return None
        if cut is True:
            return True
        if isinstance(cut, dict) and "id" not in cut:
            c = {}
            for k, v in cut.items():
                if v is None:
                    continue
                if k == "bodies":
                    c["bodies"] = self._bodies(v)
                elif k in ("depth", "clearance"):
                    c[k] = "all" if v == "all" else _ex(v)
                elif k == "counterbore":
                    c[k] = bool(v)
                else:
                    c[k] = v
            return c
        return {"bodies": self._bodies(cut)}

    def standard_part_cut(self, part):
        """The Hole feature cutting a standard part's hole (its name), or None."""
        f = self._feature(part, data=False)
        for h in self._features("hole"):
            if h["type"] == "hole" and isinstance(h.get("data"), dict) and h["data"].get("part") == f["id"]:
                return h["name"]
        return None

    @staticmethod
    def standard_part_catalog():
        """{family: {"label", "sizes", "length", "length_label", "sheet"?, "shielded"?, "cut", "seat", "source"}}."""
        return json.loads(_native.standard_part_catalog())

    @staticmethod
    def standard_part_sizes():
        """{family: [sizes]} (a bearing's also take "ZZ" / "2RS" after the number: shielded)."""
        return {k: v["sizes"] for k, v in Design.standard_part_catalog().items()}

    # ---- designs in designs (cc/doc/Project.h)
    def insert_design(self, path, transform=None, name=None, parent=None, grounded=False, configuration=None, flexible=False,
                      simplify=None, mirror=None):
        """Another design as a component: a snapshot of its bodies, linked to the file. A second insert of the same file is
        one more occurrence. Returns its Placed. d.references says when it's out of date, d.update_references brings it up.
        flexible=True (an assembly; SolidWorks' Solve as Flexible): its parts, components and joints come in as this design's
        own, so its joints move here (driven, dragged, in motion studies) where a rigid insert's are frozen as it was saved;
        each part is linked to its own file. Anything else the assembly holds is refused by name (insert it rigid).
        simplify: its snapshot made light (see import_file's simplify; the file keeps the full model, an Update simplifies
        the new snapshot alike); a simplified insert of a file is a component apart from a full one.
        mirror: "XY" | "XZ" | "YZ" | {"plane", "offset"} | {"origin", "normal"} (in the part's own coordinates, before
        transform): its mirror image, a component of its own (named "<part> (Mirror)"), linked to the file as any insert
        (Update brings the source's changes, mirrored); its faces keep their names, so joints on it hold. d.mirror_component
        makes one of an occurrence across an assembly plane."""
        options = {"grounded": bool(grounded)}
        if simplify not in (None, False):
            options["simplify"] = simplify
        if mirror is not None:
            if flexible:
                raise ValueError("a flexible insert can't be mirrored: insert it rigid")
            options["mirror"] = _mirror_spec(mirror)
        if flexible:
            options["flexible"] = True
        if name:
            options["name"] = name
        if configuration:
            options["configuration"] = configuration
        if parent is not None:
            options["parent"] = parent
        if transform is not None:
            options["transform"] = _transform(transform)
        # name: the occurrence's, as given ("Shaft:1"); its component's is that without a trailing ":<n>" (Project.cpp applyInsert).
        r = json.loads(self._doc.insert_design(os.fspath(path), json.dumps(options)))
        return Placed(r["path"], id=r["occurrence"], component=r["component"], name=r["name"])

    def insert_many(self, items):
        """Many designs placed at once: items [(path, transform, name), ...] (transform and name optional, None for none) or
        dicts {"path", "transform"?, "name"?, "grounded"?, "configuration"?, "parent"?, "flexible"?, "simplify"?, "mirror"?}. Each file is read once
        (several side by side); a file inserted already, or a second item of one, is one more occurrence of its component.
        One undo step, one rebuild at the end (inserting them one by one asks for one each). [Placed], in order. A bad item
        (no file, a design that holds this one) raises OpError naming it, and nothing is placed."""
        rows = []
        for it in items:
            if isinstance(it, (str, os.PathLike)):
                it = {"path": it}
            elif not isinstance(it, dict):
                it = dict(zip(("path", "transform", "name", "grounded"), it))
            row = {"path": os.fspath(it["path"])}
            if it.get("transform") is not None:
                row["transform"] = _transform(it["transform"])
            if it.get("name"):
                row["name"] = it["name"]
            for k in ("grounded", "flexible"):
                if it.get(k) is not None:
                    row[k] = bool(it[k])
            if it.get("configuration"):
                row["configuration"] = it["configuration"]
            if it.get("simplify") not in (None, False):
                row["simplify"] = it["simplify"]
            if it.get("mirror") is not None:
                row["mirror"] = _mirror_spec(it["mirror"])
            if it.get("parent") is not None:
                p = it["parent"]
                row["parent"] = p.component if isinstance(p, Placed) else p
            rows.append(row)
        r = json.loads(self._doc.insert_many(json.dumps(rows)))
        return [Placed(x["path"], id=x["occurrence"], component=x["component"], name=x["name"]) for x in r]

    @property
    def references(self):
        """[{"id", "name", "type", "component", "path", "version", "current", "pinned", "pinned_version"?,
        "state": "current" | "out_of_date" | "missing" | "pinned"}]. Looks through the sources' own references too. A sketch
        taken from an assembly: "type": "assembly_sketch", "state": "linked" | "missing" (never out of date)."""
        return json.loads(self._doc.references())

    def rebind_references(self, *, dry_run=False):
        """Accept unique exact geometry matches for joint references in one undo step.

        Returns the affected feature names. Near or ambiguous matches remain
        warnings. dry_run lists candidates without changing the design.
        """
        edits = json.loads(self._doc.rebind_reference_edits_json())
        if edits and not dry_run:
            with self.batch("Rebind exact joint references"):
                for row in edits:
                    self._op("feature.edit", feature=row["id"], data=row["data"])
        return [row["name"] for row in edits]

    def _reference_id(self, ref):
        for r in self.references:
            if ref in (r["id"], r["name"]):
                return r["id"]
        return str(ref)

    @property
    def dependency_tree(self):
        """All linked files recursively: owner, id, name, path, depth, state (found/missing/unreadable)."""
        return json.loads(self._doc.dependency_tree())

    def find_missing_references(self, folder):
        """Search a folder recursively; return unique replacements plus every missing file's candidates. Changes nothing."""
        return json.loads(self._doc.find_missing_references(str(folder)))

    def repair_references(self, replacements):
        """Relink {old_path: new_path} as one undo step, validating every destination first. Geometry is kept until Update."""
        return self._doc.repair_references(json.dumps({str(a): str(b) for a, b in replacements.items()}))

    def portable_copy(self, folder, *, git_project=False):
        """Write the current design and all dependencies into a new folder, using relative links. Originals stay unchanged.
        git_project=True creates a Git-ready working folder with a project manifest, parts and assemblies.
        Git initialization, staging and commits remain explicit.
        Missing/unreadable dependencies and existing destination folders are refused. Returns folder, entry, file count."""
        if git_project:
            return json.loads(self._doc.portable_copy(str(folder), git_project=True))
        return json.loads(self._doc.portable_copy(str(folder)))

    def update_references(self, ref=None, recurse=True, include_sketches=False):
        """A new snapshot of one reference, or of all that aren't pinned. recurse: the sources' own references first (saving
        what changes). Sketches taken from an assembly are left as they are unless include_sketches (or ref names one).
        {"updated": [names], "missing": [names]}. One undo step."""
        return json.loads(self._doc.update_references(self._reference_id(ref) if ref else "", bool(recurse), bool(include_sketches)))

    def update_assembly_sketch(self, sketch):
        """Update from Assembly: a sketch taken from an assembly (d.sketch_from_assembly; its name, id or Sketch) brought to
        the assembly's sketch as it is there now (its projections where the parts stand now), the curves drawn here kept.
        It's never flagged out of date: this is the only way it changes. {"updated": [names], ...}. One undo step."""
        f = self._feature(self._ref(sketch), sketch=True)
        if f["type"] != "sketch" or "from_assembly" not in f.get("data", {}):
            raise ValueError("%s isn't a sketch from an assembly" % f["name"])
        return json.loads(self._doc.update_references(f["id"], True, True))

    def pin_reference(self, ref, pinned=True, version=None):
        """Held as it is until unpinned. version: to that project version of its file."""
        self._doc.pin_reference(self._reference_id(ref), bool(pinned), int(version) if version else 0)

    def break_reference(self, ref):
        """Keeps the geometry, forgets the file."""
        self._doc.break_reference(self._reference_id(ref))

    def mirror_component(self, occurrence, plane="YZ", name=None):
        """Fusion's assembly Mirror / SolidWorks' Mirror Components: the mirror image of an inserted design's occurrence
        across `plane` (a mirror spec as insert_design's, in this design's coordinates), a component of its own placed where
        the mirror puts it, linked to the same file (Update follows it). Mirroring a mirrored one gives the plain part back.
        Returns its Placed."""
        occ = next((o for o in self.occurrences if occurrence in (o["path"], o["id"], o["name"])), None)
        if occ is None:
            raise KeyError("no occurrence %r" % (occurrence,))
        # (cc::doc::planMirrorOccurrence / applyMirrorOccurrence: the window's Mirror Component does the same)
        r = json.loads(self._doc.mirror_occurrence(occ["path"], json.dumps(_mirror_spec(plane))))
        placed = Placed(r["path"], id=r["occurrence"], component=r["component"], name=r["name"])
        if name:
            self.rename_occurrence(placed, name)
        return placed

    def derive(self, path, bodies=None, params=None, sketches=None, name=None, mirror=None):
        """Chosen things from another design, into the active component: bodies (names; default all, [] none), parameters
        (added or set, by value), sketches (ordinary sketches here, where they stood). Follows the file as an insert does.
        mirror: the bodies mirrored ("XY" | "XZ" | "YZ" | {"plane", "offset"} | {"origin", "normal"}; SolidWorks' Mirror
        Part): an Update brings the source's changes, mirrored, and their faces keep their names, so what's built on them
        holds (the parameters and sketches come as they are). Returns {"feature", "bodies", "params", "sketches"}."""
        options = {}
        if mirror is not None:
            options["mirror"] = _mirror_spec(mirror)
            if not name:
                name = "Mirror " + os.path.splitext(os.path.basename(os.fspath(path)))[0]
        if bodies is not None or (params is None and sketches is None):
            if bodies is not None:
                options["bodies"] = list(bodies)
        if params is not None:
            options["params"] = list(params)
        if sketches is not None:
            options["sketches"] = list(sketches)
        if name:
            options["name"] = name
        return json.loads(self._doc.derive(os.fspath(path), json.dumps(options)))

    def sketch_of(self, name):
        """A sketch already in the design, by name or id, to draw on or read."""
        f = json.loads(self._doc.feature_json(name, True, False))
        if f is not None and f["type"] == "sketch":
            return Sketch(self, f["id"])
        raise KeyError("no sketch %r" % (name,))

    # ---- the Sheet Metal tab (features/SheetMetal.cpp)
    def sheet_rule(self, name=None, thickness=None, bend_radius=None, k_factor=None, after=None, preview=False, checks=None):
        """What the sheet metal after it is made by: expressions, so a parameter can drive them. Bend radius: default the
        thickness. K factor: where the neutral surface lies across the sheet (default 0.44).
        checks: d.sheet_check's rules for parts made by it, kept with the rule (so they travel with the design): {rule:
        limit} as SHEET_CHECK_RULES names them, each an expression in t (thickness) and r (bend radius) or mm ("2*t + r",
        1.5, "3 mm"), None / False: not checked. Left out: the defaults."""
        data = {}
        if thickness is not None:
            data["thickness"] = _ex(thickness)
        if bend_radius is not None:
            data["bend_radius"] = _ex(bend_radius)
        if k_factor is not None:
            data["k_factor"] = _ex(k_factor)
        if checks is not None:
            data["checks"] = _sheet_check_rules(checks)
        return self._feature_result(self._add_feature("sheet_rule", name, data, after, preview), preview)

    def sheet_check_rules(self, rules=None):
        """The rules d.sheet_check uses: the defaults (SHEET_CHECK_RULES), the active sheet rule's checks= over them, then
        `rules` over those: {rule: expression | None}."""
        out = {k: v[0] for k, v in SHEET_CHECK_RULES.items()}
        for f in self._features("sheet_rule"):
            if f["type"] == "sheet_rule" and not f.get("suppressed") and isinstance(f["data"].get("checks"), dict):
                out.update(f["data"]["checks"])
        if rules:
            out.update(_sheet_check_rules(rules))
        return out

    def sheet_check(self, body=None, rules=None):
        """Design-for-manufacture checks on sheet metal parts (Inspect > Sheet Metal Check): every sheet body (flat
        patterns left out) or `body`. On the flat pattern: hole size, hole to edge, hole to hole, hole to bend (to where
        the bend starts: its tangent line), slot and tab widths, flange length, bend relief, holes in ears. Rules:
        SHEET_CHECK_RULES (defaults from common sheet metal practice), the sheet rule's checks= over them, rules= over
        those ({rule: expression in t and r, or None to skip}). Returns a SheetFindings list, worst first: {"rule",
        "message", "value", "limit", "expression", "severity" ("error": overlapping / missing; else "warning"),
        "body" (its name), "at" (on the part, mm), "flat_at" (on the flat, as export_flat draws it), "faces", "edges"
        (topology indices), "items" (for cc.app.select)}."""
        if body is None:
            names = []
            for b in self.bodies:
                info = self.sheet_info(b["name"])
                if info is not None and not info.get("pattern"):
                    names.append(b["name"])
        else:
            names = [body] if isinstance(body, str) or not isinstance(body, (list, tuple)) else list(body)
        exprs = self.sheet_check_rules(rules)
        limits = {}
        for k, e in exprs.items():
            if e is None or e is False:
                continue
            if k not in SHEET_CHECK_RULES:
                raise ValueError("sheet_check: no rule %r (the rules: %s)" % (k, ", ".join(SHEET_CHECK_RULES)))
            limits[k] = _linear_limit(k, e)
        out = SheetFindings()
        for name in names:
            b = self.body(name)
            rows = json.loads(self._doc.sheet_check(b["id"], json.dumps(limits)))
            for row in rows:
                row["body"] = b["name"]
                row["expression"] = str(exprs[row["rule"]])
                row["items"] = ([{"body": b["id"], "kind": "face", "index": i, "topo": i} for i in row["faces"]] +
                                [{"body": b["id"], "kind": "edge", "index": i, "topo": i} for i in row["edges"]])
                out.append(row)
        out.sort(key=lambda r: (r["severity"] != "error", (r["value"] / r["limit"]) if r["limit"] else 0))
        return out

    def flange(self, name=None, sketch=None, edges=None, height=None, angle=None, flip=False, datum="tangent", radius=None,
               extent=None, width=None, offset1=None, offset2=None, other_end=False, after=None, preview=False, toward=None,
               profile=None, to=None, position=None, align_to=None, align=None, relief=None, relief_width=None, relief_depth=None):
        """With a sketch: a flat plate from its regions. With edges: a wall of height on each straight edge, with its bend;
        height runs from the bend's end (datum="tangent", Fusion's Tangent to side faces) or from a virtual sharp, where the
        faces would meet were the corner sharp ("inside": the inner faces', "outside": the outer faces'), along the wall.
        profile: the wall's own outline instead of a rectangle (Fusion's flange from a profile, SolidWorks' Edit Flange
        Profile): a Sketch (its regions, "auto"), (sketch, [(u, v), ...]) for chosen regions, or a sketch's profile dict.
        Drawn in a sketch on the sheet's plane, the wall is folded down flat over its edge: the distance out from the edge
        is the height from the datum (so a tapered leg is drawn as you'd see it unbent). Drawn on a plane parallel to the
        wall (e.g. the edge's end face), it's the wall as it stands. Below where the bend ends is left out; the bend runs
        along the edge wherever the outline meets it, each stretch its own bend; holes in the outline are holes in the wall.
        Editing the sketch reshapes the wall. height, extent and corner trims don't apply.
        to: the wall up to a plane or flat face (Fusion's To Object), instead of height: the middle of its end lands on it.
        position (Fusion's Bend Position, SolidWorks' Flange Position): "adjacent" (default: the bend starts at the edge),
        "inside" (the wall's outside face where the edge was: the sheet cut back by the bend), "outside" (its inside face
        there). align_to: a plane or face parallel to the wall, align: "outside" (default) | "inside": the bend moved along
        the sheet (cut back, or carried on flat) till that face of the wall lies on it (a foot set down on a plate).
        relief="rectangular" (Fusion's bend relief): where a bend stops short of its edge's end (an extent, a profile, a corner),
        a notch relief_width wide (default T) beside it, relief_depth (default R + T) into the sheet past where the bend
        starts, so it doesn't tear there (d.sheet_check flags a bend ending against material without one).
        Where each wall's faces land: the summary's .details["walls"] and d.sheet_info(body)["walls"].
        extent, how much of each edge (Fusion's / Inventor's width extents): "full" (the default); "symmetric": width
        centred on the edge; "offsets": offset1 in from the edge's first end, offset2 from its last; "from_end": width
        at offset1 (default 0) from the first end. other_end: measured from the other end. Without extent: width alone
        is "symmetric", offsets alone "offsets", width with offset1 "from_end".
        toward: the side it goes, instead of a flip to try: a direction ("+Z", "-X", (x, y, z)) or a place ({"point":
        (x, y, z)}, a body, face, vertex: the side it's on). A plate: the side of the sketch's plane its thickness goes; a
        wall: the side of the sheet it stands up on (each edge's sheet face, out of the body; edges that would need
        different flips: ValueError, make them two flanges). Worked out before the op, nothing tried and undone."""
        if toward is not None:
            if flip:
                raise ValueError("give flip= or toward=, not both")
            if sketch is not None:
                normal, origin = self._sketch_frame(sketch)
                flip = self._toward(toward, normal, origin, "the sketch") < 0
            else:
                sides = {self._toward(toward, n, o, "edge %s's sheet face" % e["topo"]) < 0
                         for e, n, o in self._flange_edge_sides(edges)}
                if len(sides) > 1:
                    raise ValueError("toward=%r: these edges' walls go up on different sides of it (the sheet faces "
                                     "point opposite ways): make them two flanges" % (toward,))
                flip = sides.pop()
        data = {"flip": bool(flip)}
        if sketch is not None:
            data["profiles"] = self._profiles(sketch, "auto")
        else:
            data["edges"] = _refs(edges)
            if height is None and profile is None and to is None:
                raise ValueError("a wall needs height=, to= or profile=")
            if height is not None:
                data["height"] = _ex(height)
            data["datum"] = datum
            if profile is not None:
                data["profile"] = self._wall_profile(profile)
            if to is not None:
                data["to"] = self._target(to)
            if position not in (None, "adjacent", "inside", "outside"):
                raise ValueError("position: 'adjacent', 'inside' or 'outside'")
            if position not in (None, "adjacent"):
                data["position"] = position
            if align_to is not None:
                if position not in (None, "adjacent"):
                    raise ValueError("give position= or align_to=, not both")
                data["align_to"] = self._target(align_to)
                data["align"] = align or "outside"
            elif align is not None:
                raise ValueError("align= says which face lands on align_to=: give align_to too")
            if relief not in (None, "none", "rectangular"):
                raise ValueError("relief: 'none' or 'rectangular'")
            if relief == "rectangular":
                data["relief"] = relief
                for k, v in (("relief_width", relief_width), ("relief_depth", relief_depth)):
                    if v is not None:
                        data[k] = _ex(v)
            if angle is not None:
                data["angle"] = _ex(angle)
            if radius is not None:
                data["radius"] = _ex(radius)
            if extent is None:
                extent = ("from_end" if offset1 is not None else "symmetric") if width is not None else \
                         "offsets" if (offset1 is not None or offset2 is not None) else "full"
            if extent not in ("full", "symmetric", "offsets", "from_end"):
                raise ValueError("extent: 'full', 'symmetric', 'offsets' or 'from_end'")
            if extent != "full":
                data["extent"] = extent
                if extent in ("symmetric", "from_end"):
                    if width is None:
                        raise ValueError("extent=%r needs width=" % extent)
                    data["width"] = _ex(width)
                for k, v in (("offset1", offset1), ("offset2", offset2 if extent == "offsets" else None)):
                    if v is not None and extent != "symmetric":
                        data[k] = _ex(v)
                if other_end:
                    data["other_end"] = True
        return self._feature_result(self._add_feature("sheet_flange", name, data, after, preview), preview)

    def _wall_profile(self, profile):
        """A flange wall's outline: a Sketch (its regions, as "auto" picks them), (sketch, [(u, v), ...]) (the regions at
        those points), (sketch, "all"), or a profile dict ({"sketch", "select" | "at" | "regions"}) as it is."""
        if isinstance(profile, dict) and "sketch" in profile:
            return dict(profile)
        if isinstance(profile, tuple) and len(profile) == 2:
            return self._profiles(profile[0], profile[1])
        return self._profiles(profile, "auto")

    def _flange_edge_sides(self, edges):
        """For each edge a flange goes on: (the edge, the outward normal of its sheet face, a point on the edge). The sheet
        face is the larger of its two flat faces, as the flange feature takes it (SheetMetal.cpp wallFrame): its wall stands up
        along that normal, flip=True the other way."""
        out = []
        for ref in _refs(edges) or []:
            if not (isinstance(ref, dict) and "body" in ref and "topo" in ref):
                raise ValueError("toward= with edges: give the edges as elements or selection items (d.edges(...)), not "
                                 "stored references")
            body = ref["body"]
            edge = next((e for e in self.edges(body) if e["topo"] == ref["topo"]), None)
            if edge is None:
                raise ValueError("toward=: no edge %s on %s" % (ref["topo"], body))
            faces = [f for f in self.faces(body) if f["topo"] in edge.get("faces", []) and f["type"] == "plane"]
            if len(faces) != 2:
                raise ValueError("toward=: edge %s isn't between two flat faces (a flange goes on such an edge)" % ref["topo"])
            sheet = max(faces, key=lambda f: f.get("size", 0))
            m = self.measure(sheet)
            if "normal" not in m:
                raise ValueError("toward=: edge %s's sheet face has no normal" % ref["topo"])
            out.append((edge, m["normal"], edge["c"]))
        if not out:
            raise ValueError("toward=: no edges given")
        return out

    def contour_flange(self, name=None, curves=None, width=None, flip=False, radius=None, after=None, preview=False):
        """An open chain of sketch lines thickened by the rule and drawn out to width; its corners are the bends."""
        data = {"curves": self._curves(curves), "width": _ex(width), "flip": bool(flip)}
        if radius is not None:
            data["radius"] = _ex(radius)
        return self._feature_result(self._add_feature("sheet_contour", name, data, after, preview), preview)

    def sheet_bend(self, name=None, face=None, line=None, angle=None, radius=None, flip=False, other_side=False, at="start",
                   after=None, preview=False, toward=None):
        """A plate bent along a sketch line on its face; the part beyond the line moves (other_side: the part before it).
        The unfolded length stays what it was. at: where the line is in the bend's flat length (its allowance): "start"
        (the flat stays up to the line), "center" (a flat pattern's bend line: Fusion's DXF "BEND" layer, its
        "BEND_EXTENT" lines either side) or "end". toward: the side of the face the bent part goes up to (a direction or a
        place, as flange's), instead of flip."""
        if at not in ("start", "center", "end"):
            raise ValueError("at: 'start', 'center' or 'end'")
        if toward is not None:
            if flip:
                raise ValueError("give flip= or toward=, not both")
            m = self.measure(face)
            if "normal" not in m:
                raise ValueError("toward=: the bend's face isn't flat")
            flip = self._toward(toward, m["normal"], m["centroid"], "the bend's face") < 0
        data = {"face": _ref1(face), "line": self._curves(line), "flip": bool(flip), "other_side": bool(other_side)}
        if at != "start":
            data["at"] = at
        if angle is not None:
            data["angle"] = _ex(angle)
        if radius is not None:
            data["radius"] = _ex(radius)
        return self._feature_result(self._add_feature("sheet_bend", name, data, after, preview), preview)

    def unfold(self, name=None, face=None, bodies=None, after=None, preview=False):
        """Flat, with `face` (default the largest flat one) staying where it is. Works on any even solid with round bends."""
        data = {}
        if face is not None:
            data["face"] = _ref1(face)
        if bodies is not None:
            data["bodies"] = self._bodies(bodies)
        return self._feature_result(self._add_feature("sheet_unfold", name, data, after, preview), preview)

    def refold(self, name=None, bodies=None, after=None, preview=False):
        """Folded again. What was cut on a flat stretch goes back with it; what was cut across a bend doesn't, and it says so."""
        data = {}
        if bodies is not None:
            data["bodies"] = self._bodies(bodies)
        return self._feature_result(self._add_feature("sheet_refold", name, data, after, preview), preview)

    def flat_pattern(self, name=None, face=None, bodies=None, after=None, preview=False):
        """A flat copy as a new body, with its bend lines; the folded part stays. d.export_flat writes it."""
        data = {}
        if face is not None:
            data["face"] = _ref1(face)
        if bodies is not None:
            data["bodies"] = self._bodies(bodies)
        return self._feature_result(self._add_feature("sheet_flat_pattern", name, data, after, preview), preview)

    def sheet_info(self, body):
        """{"thickness", "radius", "k", "flat", "pattern", "bends": [{"a", "b", "angle", "radius"}], "walls": [...]}, or None.
        walls: each edge flange's wall on it as its flange built it ({"feature", "body", "edge", "bend_start" (where the bend
        starts, out from the edge: 0 adjacent, below 0 cut back), "inner" / "outer" / "top": {"point", "normal"} (the faces,
        where the wall starts / at its end), "spans" (along the edge), "top_above_sheet": {"inside", "outside"} (its end above
        the sheet's two faces), "past_edge": {"inner", "outer"} (square walls: how far past the edge each face is)})."""
        bid = self.body(body)["id"]
        info = json.loads(self._doc.sheet_info(bid))
        if info is not None:
            info["walls"] = [dict(w, feature=row["name"]) for row in self.info()["timeline"]
                             if row.get("status") not in ("suppressed", "rolled back", "other branch")
                             for w in (row.get("details") or {}).get("walls", []) if w.get("body") == bid]
        return info

    def export_flat(self, path, body):
        """A flat part's outline and holes as DXF, its bend lines on the layer BEND."""
        self._doc.export_flat(os.fspath(path), self.body(body)["id"])

    # ---- the Surface tab (features/Surface.cpp)
    def _surface(self, kind, name, after, preview, data):
        data["kind"] = kind
        return self._feature_result(self._add_feature("surface", name, data, after, preview), preview)

    def _advanced_surface(self, kind, name, data, after, preview):
        data["kind"] = kind
        return self._feature_result(self._add_feature("surface_advanced", name, data, after, preview), preview)

    def boundary_surface(self, name=None, direction1=None, direction2=None, supports=None, continuity="position", tolerance=0.01, after=None, preview=False):
        """Surface constrained by two ordered curve families; first/last curves bound each direction."""
        data = dict(direction1=self._curves(direction1), direction2=self._curves(direction2), continuity=continuity, tolerance=_ex(tolerance))
        if supports is not None: data["supports"] = _refs(supports)
        return self._advanced_surface("boundary", name, data, after, preview)

    def ruled_surface(self, name=None, curves=None, distance=10, mode="normal", face=None, direction="Z", angle=0, reverse=False, after=None, preview=False):
        """Extend edges with normal, tangent, tapered, or fixed-vector generators."""
        data = dict(curves=self._curves(curves), distance=_ex(distance), mode=mode, direction=self._target(direction), angle=_ex(angle), reverse=bool(reverse))
        if face is not None: data["face"] = _ref1(face)
        return self._advanced_surface("ruled", name, data, after, preview)

    def surface_flatten(self, name=None, face=None, tolerance=0.1, iterations=600, after=None, preview=False):
        """Flatten one trimmed face to a planar template. Timeline details report residual edge strain."""
        return self._advanced_surface("flatten", name, dict(face=_ref1(face), tolerance=_ex(tolerance), iterations=iterations), after, preview)

    def freeform(self, name=None, face=None, controls=None, continuity="tangent", tolerance=0.01, after=None, preview=False):
        """Reshape a face using [u,v,dx,dy,dz] control rows; normalized UV, displacements in mm."""
        return self._advanced_surface("freeform", name, dict(face=_ref1(face), controls=[list(p) for p in controls or []], continuity=continuity, tolerance=_ex(tolerance)), after, preview)

    def _shape_tool(self, kind, name, data, after, preview):
        data["kind"] = kind
        return self._feature_result(self._add_feature("shape_tools", name, data, after, preview), preview)

    def flex(self, name=None, bodies=None, mode="bend", plane="XY", start=0, end=20, angle=45, amount=0, factor=1, tolerance=0.01, after=None, preview=False):
        """Bend/twist/taper/stretch along the coordinate plane's Z axis between start and end."""
        return self._shape_tool("flex", name, dict(bodies=self._bodies(self.bodies if bodies is None else bodies), mode=mode, plane=self._target(plane), start=_ex(start), end=_ex(end),
            angle=_ex(angle), amount=_ex(amount), factor=_ex(factor), tolerance=_ex(tolerance)), after, preview)

    def indent(self, name=None, target=None, tools=None, clearance=0.2, mode="cut", thickness=1, after=None, preview=False):
        """Form a tool-shaped recess, optionally adding a surrounding pocket wall."""
        return self._shape_tool("indent", name, dict(target=self._bodies(target)[0], tools=self._bodies(tools), clearance=_ex(clearance), mode=mode, thickness=_ex(thickness)), after, preview)

    def dome(self, name=None, face=None, height=2, tolerance=0.01, after=None, preview=False):
        """Bulge a face's center while preserving its boundary; negative height makes a dish."""
        return self._shape_tool("dome", name, dict(face=_ref1(face), height=_ex(height), tolerance=_ex(tolerance)), after, preview)

    def _enclosure(self, kind, name, data, after, preview):
        data["kind"] = kind
        return self._feature_result(self._add_feature("enclosure", name, data, after, preview), preview)

    def mounting_boss(self, name=None, plane="XY", center=(0,0), height=10, diameter=8, bore=3, ribs=4, rib_width=1.2, rib_length=5, draft=0, bodies=None, op="join", after=None, preview=False):
        """Screw or locating boss with an optional bore, draft, and radial reinforcing ribs."""
        data=dict(plane=self._target(plane), center=[_ex(v) for v in center], height=_ex(height), diameter=_ex(diameter), bore=_ex(bore), ribs=ribs,
            rib_width=_ex(rib_width), rib_length=_ex(rib_length), draft=_ex(draft), op=op)
        if bodies is not None: data["bodies"]=self._bodies(bodies)
        return self._enclosure("mounting_boss", name, data, after, preview)

    def snap_hook(self, name=None, plane="XY", center=(0,0), height=12, width=6, thickness=1.5, overhang=1, head_height=3, draft=0, receiver=None, clearance=0.2, bodies=None, op="join", after=None, preview=False):
        """Cantilever snap hook; optionally cut a matching pocket in receiver."""
        data=dict(plane=self._target(plane), center=[_ex(v) for v in center], height=_ex(height), width=_ex(width), thickness=_ex(thickness), overhang=_ex(overhang),
            head_height=_ex(head_height), draft=_ex(draft), clearance=_ex(clearance), op=op)
        if receiver is not None: data["receiver"]=self._bodies(receiver)[0]
        if bodies is not None: data["bodies"]=self._bodies(bodies)
        return self._enclosure("snap_hook", name, data, after, preview)

    def lip_groove(self, name=None, curves=None, lip_body=None, groove_body=None, width=1.5, height=2, clearance=0.2, draft=0, reverse=False, after=None, preview=False):
        """Matching rim and recess along a closed planar edge/curve loop."""
        data=dict(curves=self._curves(curves), width=_ex(width), height=_ex(height), clearance=_ex(clearance), draft=_ex(draft), reverse=bool(reverse))
        if lip_body is not None: data["lip_body"]=self._bodies(lip_body)[0]
        if groove_body is not None: data["groove_body"]=self._bodies(groove_body)[0]
        return self._enclosure("lip_groove", name, data, after, preview)

    def vent(self, name=None, boundary=None, depth=3, ribs=4, spars=2, rib_width=1.5, spar_width=1.5, frame_width=2, bodies=None, reverse=False, after=None, preview=False):
        """Cut a grille inside a planar face; details report open area and open fraction."""
        data=dict(boundary=_ref1(boundary), depth=_ex(depth), ribs=ribs, spars=spars, rib_width=_ex(rib_width), spar_width=_ex(spar_width), frame_width=_ex(frame_width), reverse=bool(reverse))
        if bodies is not None: data["bodies"]=self._bodies(bodies)
        return self._enclosure("vent", name, data, after, preview)

    def surface_extrude(self, name=None, curves=None, distance=None, direction="one", distance2=None, along=None, flip=False, after=None, preview=False,
                        toward=None):
        """Curves drawn out into a surface: along their sketch's normal, or along=. direction: one | symmetric | two.
        toward: the side it goes to, as d.extrude's (sets flip from the first curve's sketch's normal)."""
        data = {"curves": self._curves(curves), "distance": _ex(distance), "direction": direction, "flip": bool(flip)}
        if toward is not None:
            if direction == "symmetric" or along is not None:
                raise ValueError("toward=: not with a symmetric surface extrude or along=")
            first = data["curves"][0] if data["curves"] else {}
            if not isinstance(first, dict) or "sketch" not in first:
                raise ValueError("toward=: the curves have no sketch plane to go by")
            normal, origin = self._sketch_frame(first["sketch"])
            data["flip"] = self._toward_flip(toward, flip, normal, origin, distance, "the curves' sketch")
        if distance2 is not None:
            data["distance2"] = _ex(distance2)
        if along is not None:
            data["along"] = self._target(along)
        return self._surface("extrude", name, after, preview, data)

    def surface_revolve(self, name=None, curves=None, axis=None, angle=None, flip=False, after=None, preview=False):
        """Curves turned about an axis into a surface (no angle: all the way round)."""
        data = {"curves": self._curves(curves), "axis": self._ref(axis) if isinstance(axis, str) else self._target(axis), "flip": bool(flip)}
        if angle is not None:
            data["angle"] = _ex(angle)
        return self._surface("revolve", name, after, preview, data)

    def surface_sweep(self, name=None, curves=None, path=None, after=None, preview=False):
        """Curves carried along a path into a surface."""
        return self._surface("sweep", name, after, preview, {"curves": self._curves(curves), "path": self._curves(path)})

    def surface_loft(self, name=None, sections=None, ruled=False, closed=False, fit=None, after=None, preview=False,
                     guides=None, centerline=None, guide_tolerance=0.01, rails=None):
        """A surface through sections, each a chain of curves: [[c1], [c2], ...]. fit="0.05 mm": refitted as a smooth surface
        with as few control points as passing within that of the sections' points takes (a loft of scan sections: hundreds
        of points a section, and every cut through it slow); its timeline row's "details" say how many and how far it is
        from the exact loft."""
        data = {"sections": [self._curves(s) for s in sections], "ruled": bool(ruled), "closed": bool(closed), "common_knots": True}
        self._loft_controls(data, guides, rails, centerline, guide_tolerance)
        if fit is not None:
            data["fit"] = _ex(fit)
        return self._surface("loft", name, after, preview, data)

    def patch(self, name=None, curves=None, after=None, preview=False):
        """A closed chain filled with a surface: flat if it lies in a plane, else smooth."""
        return self._surface("patch", name, after, preview, {"curves": self._curves(curves)})

    def surface_offset(self, name=None, faces=None, distance=None, after=None, preview=False):
        """A surface copied from faces, that far along their normals."""
        return self._surface("offset", name, after, preview, {"faces": _refs(faces), "distance": _ex(distance)})

    def surface_trim(self, name=None, bodies=None, tool=None, tool_bodies=None, curves=None, keep="larger", remove=None, after=None, preview=False):
        """Surfaces cut by a plane or face (tool=), bodies (tool_bodies=) or curves drawn along their sketch's normal
        (curves=). Keeps the larger piece (keep="smaller": the rest), or remove=[(x, y, z), ...] takes the pieces nearest."""
        data = {"bodies": self._bodies(bodies), "keep": keep}
        if tool is not None:
            data["tool"] = self._target(tool)
        if tool_bodies is not None:
            data["tool_bodies"] = self._bodies(tool_bodies)
        if curves is not None:
            data["curves"] = self._curves(curves)
        if remove is not None:
            data["remove"] = [[float(v) for v in p] for p in remove]
        return self._feature_result(self._add_feature("surface_trim", name, data, after, preview), preview)

    def untrim(self, name=None, faces=None, mode="holes", after=None, preview=False):
        """mode="holes": a face's holes filled. mode="all": its outline too, back out on its surface."""
        return self._feature_result(self._add_feature("surface_untrim", name, {"faces": _refs(faces), "mode": mode}, after, preview), preview)

    def surface_extend(self, name=None, edges=None, distance=None, after=None, preview=False):
        """Free edges of a surface carried on along it."""
        return self._feature_result(self._add_feature("surface_extend", name, {"edges": _refs(edges), "distance": _ex(distance)}, after, preview), preview)

    def stitch(self, name=None, bodies=None, tolerance=None, after=None, preview=False):
        """Surfaces joined where their edges meet, as one body; what closes is a solid."""
        data = {"bodies": self._bodies(bodies)}
        if tolerance is not None:
            data["tolerance"] = _ex(tolerance)
        return self._feature_result(self._add_feature("surface_stitch", name, data, after, preview), preview)

    def unstitch(self, name=None, bodies=None, after=None, preview=False):
        """Each face a surface body of its own."""
        return self._feature_result(self._add_feature("surface_unstitch", name, {"bodies": self._bodies(bodies)}, after, preview), preview)

    # ---- the Mesh tab (cc/kernel/MeshOps.h)
    def _mesh_feature(self, type_, name, bodies, after, preview, data):
        if bodies is not None:
            data["bodies"] = self._bodies(bodies)
        return self._feature_result(self._add_feature(type_, name, data, after, preview), preview)

    def mesh_info(self, body):
        """{"points", "triangles", "boundary_edges", "non_manifold_edges", "components", "holes", "closed", "consistent",
        "area", "volume", "is_mesh"}: a mesh body's, or how a B-rep one would mesh."""
        return json.loads(self._doc.mesh_info(self.body(body)["id"]))

    def tessellate(self, name=None, bodies=None, deflection=None, angle=None, after=None, preview=False):
        """B-rep bodies as mesh bodies. deflection: chord error; angle: between neighbouring normals."""
        data = {}
        if deflection is not None:
            data["deflection"] = _ex(deflection)
        if angle is not None:
            data["angle"] = _ex(angle)
        return self._mesh_feature("mesh_tessellate", name, bodies, after, preview, data)

    def mesh_repair(self, name=None, bodies=None, fill_holes=True, orient=True, remove_small=0, after=None, preview=False):
        """Welds, drops triangles with no area and repeats, winds them all one way, fills holes, turns closed pieces
        outwards. remove_small: pieces with fewer triangles than this go."""
        return self._mesh_feature("mesh_repair", name, bodies, after, preview,
                                  {"fill_holes": bool(fill_holes), "orient": bool(orient), "remove_small": int(remove_small)})

    def mesh_reduce(self, name=None, bodies=None, ratio=None, triangles=None, after=None, preview=False):
        """Fewer triangles, keeping the shape: ratio of what's there (default 0.5), or a count."""
        data = {}
        if triangles is not None:
            data["triangles"] = int(triangles)
        elif ratio is not None:
            data["ratio"] = float(ratio)
        return self._mesh_feature("mesh_reduce", name, bodies, after, preview, data)

    def mesh_remesh(self, name=None, bodies=None, edge_length=None, iterations=5, after=None, preview=False):
        """Even triangles of about edge_length (default the mean edge now); sharp edges stay."""
        data = {"iterations": int(iterations)}
        if edge_length is not None:
            data["edge_length"] = _ex(edge_length)
        return self._mesh_feature("mesh_remesh", name, bodies, after, preview, data)

    def mesh_face_groups(self, name=None, bodies=None, angle=None, after=None, preview=False):
        """Regions divided where the surface turns by more than angle (default 20 deg), each picked as a face."""
        data = {}
        if angle is not None:
            data["angle"] = _ex(angle)
        return self._mesh_feature("mesh_face_groups", name, bodies, after, preview, data)

    def mesh_plane_cut(self, name=None, plane=None, bodies=None, offset=None, mode="trim", flip=False, cap=True, after=None, preview=False):
        """Trim: keeps the side the plane's normal points to (flip: the other). Split: both, as two bodies. cap: closed flat."""
        data = {"plane": self._target(plane), "mode": mode, "flip": bool(flip), "cap": bool(cap)}
        if offset is not None:
            data["offset"] = _ex(offset)
        return self._mesh_feature("mesh_plane_cut", name, bodies, after, preview, data)

    def mesh_convert(self, name=None, bodies=None, mode="prismatic", after=None, preview=False):
        """A mesh as a real body. faceted: a flat face per triangle. prismatic: coplanar triangles merged. An open mesh gives
        a surface body."""
        return self._mesh_feature("mesh_convert", name, bodies, after, preview, {"mode": mode})

    # ---- contact sets (cc/doc/Contact.h)
    def contact_sets(self, enabled=True, occurrences=None):
        """Parts stop at each other while they're driven or dragged (Fusion's Contact Sets, SolidWorks' collision
        detection). occurrences: paths; default all. Faces that only touch don't count, nor do parts already overlapping."""
        self._op("contact.set", enabled=bool(enabled), occurrences=[str(o) for o in (occurrences or [])])

    @property
    def contact_enabled(self):
        return self._doc.contact_enabled

    # ---- joint origins
    def joint_origin(self, name=None, item=None, snap=None, offset=None, angle=None, flip=False, after=None, normal=None):
        """A named place on a part for joints to use: a face / edge / vertex (or an origin from d.origin), offset [x, y, z]
        in its frame, turned by angle about its z, flipped (its normal axis the other way). normal: which of its axes takes
        the snap's direction, "z" (default), "x" or "y" (d.origin's). Use it with d.origin(joint_origin=name). Returns its id."""
        origin = item if isinstance(item, dict) and "body" not in item and any(k in item for k in _ORIGIN_KEYS) else self.origin(item, snap=snap)
        if normal is not None:
            origin = self.origin(origin, normal=normal)
        data = {"origin": origin, "flip": bool(flip)}
        if offset is not None:
            data["offset"] = [_ex(v) for v in offset]
        if angle is not None:
            data["angle"] = _ex(angle)
        return self._add_feature("joint_origin", name, data, after)["id"]

    @property
    def joint_origins(self):
        """[{"id", "name", "position", "z", "x"}]: where each stands now and how it's turned, in its component."""
        return json.loads(self._doc.joint_origins())

    # ---- selection sets
    def selection_set(self, name, items):
        """Remembers what's selected under a name: bodies (names / ids) and faces, edges, vertices (kept as persistent
        references, so they follow the model). Saving under a name it has replaces it."""
        out = []
        for it in items if isinstance(items, (list, tuple)) else [items]:
            if isinstance(it, str):
                out.append(self.body(it)["id"])
            elif isinstance(it, dict) and "volume" in it:
                out.append(it["id"])
            elif isinstance(it, dict) and it.get("kind") == "body":
                out.append(it["body"])
            else:
                out.append(_ref1(it))
        self._op("selection_set.add", name=name, items=out)

    @property
    def selection_sets(self):
        return [{"name": s["name"], "count": len(s["items"])} for s in self._metadata().get("selectionSets", [])]

    def selection_set_items(self, name):
        """What a set holds now: [{"kind", "body", "topo"?}], as cc.app.select takes them."""
        return json.loads(self._doc.selection_set_items(name))

    def delete_selection_set(self, name):
        self._op("selection_set.delete", name=name)

    # ---- materials
    @property
    def materials(self):
        """[{"name", "density" (g/cm3), "color", "own"}]: the design's own materials, then the library."""
        return json.loads(self._doc.materials())

    def material(self, bodies, name, appearance=True):
        """What bodies are made of (None: nothing), from d.materials: gives them a mass and the material's colour, as
        Fusion's Physical Material does: a body's own appearance is dropped so the material's shows (faces painted on
        their own keep theirs). appearance=False: a body's own appearance kept over the material's colour. A material
        redefined (d.define_material again, a new colour) recolours every body made of it. d.bodies has each body's
        'material' and 'display_color'."""
        try:
            args = {"bodies": self._bodies(bodies), "name": name}
            if appearance and name is not None:
                args["appearance"] = True
            self._op("material.set", **args)
        except Exception as e:
            names = [m["name"] for m in self.materials] if name is not None else []
            if name is None or name in names or "no material" not in str(e):
                raise
            import difflib
            like = [n for n in names if name.lower() in n.lower()] or difflib.get_close_matches(name, names, n=3, cutoff=0.5)
            raise ValueError("no material %r%s (d.materials lists them; d.define_material makes one)"
                             % (name, ": did you mean " + " / ".join(repr(n) for n in like[:4]) if like else "")) from None

    def define_material(self, name, density, color="#b3b8bf", *, roughness=None, metallic=None,
                        texture=None, texture_scale=None, rotation=0):
        """A material of the design's own (density in g/cm3). Defining it again changes it."""
        self._op("material.define", name=name, density=density, color=color,
                 surface=self._surface_data(roughness, metallic, texture, texture_scale, rotation))

    def undefine_material(self, name):
        self._op("material.undefine", name=name)

    def mass_properties(self, bodies=None, fallback=1.0):
        """{"volume", "area", "mass" (g), "center": [x, y, z], "inertia": 3 x 3 (g mm2, about the centre of mass), "bodies": n,
        "assumed": [ids with no material, taken as `fallback` g/cm3]}: of bodies (default all), where they're placed."""
        ids = self._bodies(bodies) if bodies is not None else []
        return json.loads(self._doc.mass_properties(json.dumps(ids), float(fallback)))

    def rename_body(self, body, name):
        b = self.body(body)
        self._op("body.rename", body=b["id"], name=name)

    def datum_extent(self, feature, extent):
        """How big a construction plane ([u0, u1, v0, v1] in its frame) or axis ([t0, t1] along
        it) is drawn, in mm: what dragging its handles in the view sets."""
        self._op("datum.extent", feature=self._ref(feature), extent=[float(x) for x in extent])

    # ---- components and occurrences
    def _assembly_info(self):
        info = json.loads(self._doc.assembly_json())
        if info is None:
            return {"components": [{"id": "", "name": "Root", "active": True, "occurrences": [""]}],
                    "occurrences": [], "joints": [], "active": "", "dof": 0, "loops": 0, "blocks": 0,
                    "clusters": 1, "parts": 1, "solve_ms": 0.0}
        return info

    def assembly(self):
        """The assembly as it stands now, live: {'components', 'occurrences', 'joints', 'active',
        'dof' (its free values), 'loops', 'blocks', 'clusters', 'parts', 'solve_ms'}."""
        return self._assembly_info()

    @property
    def components(self):
        """[{'id', 'name', 'active', 'occurrences': [paths]}], the root ("") first."""
        return self._assembly_info()["components"]

    @property
    def active_component(self):
        """The component new features build into: its id ("" is the root)."""
        return self._doc.active_component

    def component(self, name=None, parent=None, activate=True, transform=None):
        """A new empty component, placed once inside `parent` (default: the active one), and
        active (as Fusion's New Component). Returns its Placed (a str: the occurrence's path; .id,
        .component, .name)."""
        args = {"activate": bool(activate)}
        if name:
            args["name"] = name
        if parent is not None:
            args["parent"] = parent
        if transform is not None:
            args["transform"] = _transform(transform)
        r = self._op("component.create", **args)
        return Placed(r["path"], id=r["occurrence"], component=r["id"], name=r["name"])

    def activate(self, component=None):
        """New features build into this component (None: the root)."""
        self._op("component.activate", component=self._component_of(component))

    def _component_of(self, x):
        """A component's id from what names it: d.component()'s result, its id or name, or an occurrence of it (its
        path or name: "o1", "Base:1")."""
        if x is None or isinstance(x, Placed):
            return x.component if isinstance(x, Placed) else x
        x = str(x)
        comps = self.components
        if any(c["id"] == x for c in comps):
            return x
        named = [c["id"] for c in comps if c["name"] == x]
        if len(named) == 1:
            return named[0]
        for o in self.occurrences:
            if x in (o["path"], o["name"]):
                return o["component"]
        return x   # the op says what's wrong with it

    def rename_component(self, component, name):
        self._op("component.rename", component=self._component_of(component), name=name)

    def delete_component(self, component):
        """Deletes it: its features, its occurrences everywhere, and the joints on them."""
        self._op("component.delete", component=self._component_of(component))

    def components_from_bodies(self, bodies, names=None):
        """Fusion's Create Components from Bodies: each body into a component of its own. Returns
        a Placed for each."""
        if isinstance(bodies, (str, dict)):
            bodies = [bodies]
        ids = [b["id"] if isinstance(b, dict) else b for b in bodies]
        args = {"bodies": ids}
        if names:
            args["names"] = list(names)
        r = self._op("component.from_bodies", **args)
        return [Placed(c["path"], id=c["occurrence"], component=c["id"], name=c["name"], body=c["body"])
                for c in r["components"]]

    @property
    def occurrences(self):
        """[{'path', 'id', 'name', 'component', 'component_name', 'parent', 'grounded', 'transform'
        (world, 12 numbers row-major), 'local' (in its parent)}], live."""
        return self._assembly_info()["occurrences"]

    def occurrence(self, component, parent=None, transform=None, name=None, grounded=False):
        """Places a component (once more): a Placed. Copies share its geometry; each has its own
        transform: 12 numbers, or {'x', 'y', 'z', 'rx', 'ry', 'rz'} (mm, degrees), or (x, y, z)."""
        c = component.component if isinstance(component, Placed) else component
        args = {"component": c, "grounded": bool(grounded)}
        if parent is not None:
            args["parent"] = parent.component if isinstance(parent, Placed) else parent
        if transform is not None:
            args["transform"] = _transform(transform)
        if name:
            args["name"] = name
        r = self._op("occurrence.add", **args)
        return Placed(r["path"], id=r["id"], component=c, name=r["name"])

    def copy_occurrence(self, occurrence, transform=None, name=None):
        """A copy of an occurrence beside it (it shares the component's geometry): a Placed."""
        args = {"occurrence": str(occurrence)}
        if transform is not None:
            args["transform"] = _transform(transform)
        if name:
            args["name"] = name
        r = self._op("occurrence.copy", **args)
        return Placed(r["path"], id=r["id"], name=r["name"])

    def move_occurrence(self, occurrence, transform=None, relative=False, **kw):
        """Where it sits in its parent: transform=, or x=, y=, z=, rx=, ry=, rz= (mm, degrees);
        relative: on top of where it is. A move regenerates no geometry."""
        args = {"occurrence": str(occurrence), "relative": bool(relative)}
        args["transform"] = _transform(transform if transform is not None else kw)
        self._op("occurrence.move", **args)

    def replace_occurrence(self, occurrence, path, all=False, configuration=None):
        """Fusion's Replace Component: the occurrence (a path or name) shows the design at `path` from now on, its name,
        place and grounding kept; the joints on it find what they can on the new part. all: every occurrence of its
        component (also when it's the only one: its inserted design swapped in place). One undo step, one rebuild.
        {"occurrence", "path", "component", "feature", "joints", "moved"} (as update_references says them)."""
        return json.loads(self._doc.replace_occurrence(str(occurrence), os.fspath(path), configuration or "", bool(all)))

    def rename_occurrence(self, occurrence, name):
        self._op("occurrence.rename", occurrence=str(occurrence), name=name)

    def delete_occurrence(self, occurrence):
        """Deletes it and the joints on it (the last one of a component takes the component too)."""
        self._op("occurrence.delete", occurrence=str(occurrence))

    def ground(self, occurrence, grounded=True):
        """Fixed where it stands (nested: to its parent, Fusion's Ground to Parent)."""
        self._op("occurrence.ground", occurrence=str(occurrence), grounded=bool(grounded))

    def world(self, occurrence):
        """Where an occurrence is now: its 12 numbers (row-major 3x4)."""
        for o in self.occurrences:
            if o["path"] == str(occurrence) or o["name"] == str(occurrence):
                return o["transform"]
        raise KeyError("no occurrence %r" % (occurrence,))

    def world_point(self, occurrence, point=(0, 0, 0)):
        """A point of an occurrence's component (its coordinates), in the world now."""
        return _apply(self.world(occurrence), point)

    # ---- joints
    def origin(self, item=None, snap=None, point=None, z=None, x=None, geometry=None, joint_origin=None, at=None,
               between=None, edges=None, normal=None):
        """(See _origin.) normal: which of the origin's axes takes the snap's direction (the face normal, hole axis, edge
        direction that is otherwise its z): "z" (default), "x" or "y"; the frame turned so its axes go round cyclically,
        right-handed ("x": x' = z, y' = x, z' = y; "y": x' = y, y' = z, z' = x). A joint built on it moves in the turned
        frame (a revolute about its z). item may be an origin already (d.origin(d.origin(face), normal="x"))."""
        if isinstance(item, dict) and "body" not in item and any(k in item for k in _ORIGIN_KEYS) and snap is None \
                and all(v is None for v in (point, z, x, geometry, joint_origin, at, between, edges)):
            o = dict(item)
        else:
            o = self._origin(item, snap=snap, point=point, z=z, x=x, geometry=geometry, joint_origin=joint_origin, at=at,
                             between=between, edges=edges)
        if normal is not None:
            n = str(normal).lower()
            if n not in ("x", "y", "z"):
                raise ValueError("normal: x, y or z (got %r)" % (normal,))
            o = dict(o)
            if n == "z":
                o.pop("normal", None)
            else:
                o["normal"] = n
        return o

    def _origin(self, item=None, snap=None, point=None, z=None, x=None, geometry=None, joint_origin=None, at=None,
                between=None, edges=None):
        """A joint origin (Fusion's snap points): item= a face / edge / vertex (with snap: "center",
        "start", "end", "middle"), or a body's id for its centre; point=(x, y, z) with z= and x=
        directions; geometry= "XY", "Z", "O", a construction feature, ...; joint_origin= a Joint Origin
        feature (d.joint_origin).
        at= with a face (Fusion's Ctrl-held snap points on a face): the place is `at` (a vertex, an edge (its middle, a
        circle's centre) or another origin, e.g. d.origin(edge, snap="middle")), turned as the face is.
        between=(face_a, face_b) (Fusion's Between Two Faces): the place (item / snap / point / geometry, default face_a's
        centre) taken square onto the plane midway between two flat faces.
        edges=(e1, e2) (Fusion's Two Edge Intersection): where the edges' lines meet (skew: midway along their closest
        approach), z square to both, x along e1. All stored as persistent references."""
        if between is not None:
            fa, fb = between
            o = {"between": [_ref1(fa), _ref1(fb)]}
            if item is not None or point is not None or geometry is not None or at is not None:
                o["at"] = self.origin(item, snap=snap, point=point, z=z, x=x, geometry=geometry, at=at)
            return o
        if edges is not None:
            e1, e2 = edges
            return {"edges": [_ref1(e1), _ref1(e2)]}
        if at is not None:
            inner = at if isinstance(at, dict) and "body" not in at and any(k in at for k in _ORIGIN_KEYS) else self.origin(at)
            if item is None:
                return inner
            o = self.origin(item, snap=snap)
            o["at"] = inner
            return o
        if joint_origin is not None:
            return {"joint_origin": str(joint_origin)}
        if point is not None:
            o = {"point": [_ex(v) for v in point]}
            if z is not None:
                o["z"] = [float(v) for v in z]
            if x is not None:
                o["x"] = [float(v) for v in x]
            return o
        if geometry is not None:
            return {"geometry": self._ref(geometry)}
        if isinstance(item, str):
            return {"body": self.body(item)["id"]}
        o = {"ref": _ref1(item)}
        if snap:
            o["snap"] = snap
        return o

    def _side(self, x):
        """A joint's side: a path / Placed (its component's origin), a face / edge / vertex, (path,
        item-or-origin), or {'occurrence', 'origin'}."""
        if isinstance(x, dict) and ("origin" in x or ("occurrence" in x and "topo" not in x)):
            return dict(x)
        if isinstance(x, dict) and "body" not in x and any(k in x for k in _ORIGIN_KEYS):
            return {"origin": x}   # d.origin(...): which occurrence it's on is worked out from it
        if isinstance(x, Selection):
            x = x.first
        if isinstance(x, str):
            return {"occurrence": str(x), "origin": {"point": ["0", "0", "0"]}}
        if isinstance(x, tuple) and len(x) == 2:
            path, what = x
            origin = what if isinstance(what, dict) and any(k in what for k in _ORIGIN_KEYS + ("snap",)) \
                else self.origin(what)
            return {"occurrence": str(path), "origin": origin}
        side = {"origin": self.origin(x)}
        if isinstance(x, dict) and x.get("occurrence"):
            side["occurrence"] = x["occurrence"]
        return side

    @staticmethod
    def _limits(limits):
        """{'rotation': (min, max) | (min, max, rest) | {'min', 'max', 'rest'}} in expressions."""
        out = {}
        for name, v in (limits or {}).items():
            if isinstance(v, dict):
                out[name] = {k: _ex(w) for k, w in v.items() if w is not None}
            else:
                keys = ("min", "max", "rest")
                out[name] = {k: _ex(w) for k, w in zip(keys, v) if w is not None}
        return out

    def _joint_args(self, type, limits, values, axis, slide, offset, angle, flip):
        data = {"type": type}
        if limits:
            data["limits"] = self._limits(limits)
        if values:
            data["values"] = {k: _ex(v) for k, v in values.items()}
        if axis is not None:
            data["axis"] = axis if isinstance(axis, str) else [float(v) for v in axis]
        if slide is not None:
            data["slide"] = slide if isinstance(slide, str) else [float(v) for v in slide]
        if offset is not None:
            data["offset"] = [_ex(v) for v in offset] if isinstance(offset, (list, tuple)) else _ex(offset)
        if angle is not None:
            data["angle"] = _ex(angle)
        if flip:
            data["flip"] = True
        return data

    def joint(self, name=None, type="revolute", a=None, b=None, axis=None, slide=None, offset=None,
              angle=None, flip=False, limits=None, values=None, after=None, preview=False, mate=False):
        """A joint (on the timeline): b is placed on a. type: rigid, revolute, slider, cylindrical,
        pin_slot, planar, ball. a, b: a face / edge / vertex (snapped: d.origin(face, snap="end")
        for another point), (occurrence, that), or an occurrence alone (its component's origin).
        axis: x, y, z or a direction in the origin's frame; slide: a pin_slot's or planar's first
        direction; offset, angle, flip: b's origin against a's. limits: {'rotation': ('-90 deg',
        '90 deg', '0 deg')} (min, max, rest); values: where it starts. preview: what it would do,
        uncommitted (d.info()'s form). mate=True: as the Joint dialog makes them (Fusion's), the picks
        meet face to face, out of the material each side (an underside onto a top sits on it); without
        it b's z lines up with a's (two outward faces: flip=True). Check d.errors: what can't hold turns it red."""
        data = self._joint_args(type, limits, values, axis, slide, offset, angle, flip)
        if mate:
            data["mate"] = True
        data["a"] = self._side(a)
        data["b"] = self._side(b)
        return self._add_feature("joint", name, data, after, preview)

    def as_built_joint(self, name=None, type="revolute", a=None, b=None, origin=None, on="a", axis=None,
                       slide=None, limits=None, values=None, after=None, preview=False):
        """A joint about where things are now: nothing moves. a, b: occurrences; origin: where it sits, as it is now:
        a face / edge / vertex of either part (in that part's own place), or d.origin(point=(x, y, z), z=, x=) / the
        origin's planes and axes in the joint's component's coordinates (at the top level: the world). `on`: the side
        the joint's place rides with. (Joints made before 2026-11-14 read a numeric origin in `on`'s own coordinates,
        and still do.)"""
        if origin is None:
            raise ValueError("as_built_joint needs origin=d.origin(...): where the joint sits (a face / edge / vertex of the `on` "
                             "side, d.origin(point=(x, y, z)), or a joint origin)")
        data = self._joint_args(type, limits, values, axis, slide, None, None, False)
        data["as_built"] = True
        data["on"] = on
        data["a"] = {"occurrence": str(a)}
        data["b"] = {"occurrence": str(b)}
        data["origin"] = origin if isinstance(origin, dict) and any(k in origin for k in _ORIGIN_KEYS) \
            else self.origin(origin)
        return self._add_feature("joint", name, data, after, preview)

    def rigid_group(self, name=None, occurrences=None, after=None, preview=False):
        """These occurrences keep to one another as they are now."""
        data = {"occurrences": [str(o) for o in occurrences]}
        return self._add_feature("rigid_group", name, data, after, preview)

    def motion_link(self, name=None, a=None, b=None, ratio=None, a_amount=None, b_amount=None, a_value=None,
                    b_value=None, offset=None, a_in=None, b_in=None, after=None, preview=False):
        """One joint's motion drives another's: b = ratio * a + offset (radians and mm), or
        a_amount='360 deg', b_amount='10 mm'. a_value, b_value: which of a joint's values (default
        its first). a_in, b_in: the occurrence whose joint it is, when it's a joint of a
        sub-assembly placed here (one link per occurrence)."""
        data = {"a": _jid(a), "b": _jid(b)}
        if a_in:
            data["a_in"] = str(a_in)
        if b_in:
            data["b_in"] = str(b_in)
        if ratio is not None:
            data["ratio"] = _ex(ratio)
        if a_amount is not None:
            data["a_amount"] = _ex(a_amount)
            data["b_amount"] = _ex(b_amount)
        if a_value:
            data["a_value"] = a_value
        if b_value:
            data["b_value"] = b_value
        if offset is not None:
            data["offset"] = _ex(offset)
        return self._add_feature("motion_link", name, data, after, preview)

    @property
    def joints(self):
        """[{'id', 'key', 'name', 'type', 'a', 'b', 'values', 'limits', 'at_limit', 'ok', 'message',
        'in_loop', 'locked'}], live; values and limits in degrees and mm."""
        return self._assembly_info()["joints"]

    def joint_value(self, joint, value=None):
        """A joint's value now (degrees or mm), its first unless `value` names one."""
        name = _jid(joint)
        for j in self.joints:
            if name in (j["id"], j["key"], j["name"]):
                return j["values"][value] if value else next(iter(j["values"].values()))
        raise KeyError("no joint %r" % (joint,))

    # ---- moving things: solved at once, on this thread; nothing regenerated
    def lock_joint(self, joint, locked=True):
        """Lock or unlock a joint at its current values. One undo step, no geometry rebuilt.

        Holds its current live values; unrelated moves stay pending. Undo toggles the lock at the same visible position.
        """
        return self._op("joint.lock", joint=_jid(joint), locked=bool(locked))

    def drive(self, joint, value, prefix="", commit=True):
        """A joint to a value (a number in degrees or mm, an expression, or {'rotation': v, ...});
        everything that depends on it follows. Past a limit it stops there, and a loop that can't
        get there stops where it can. commit: one undo step; False: only live, and cheap (a
        frame's worth; d.commit_pose() keeps it, anything else that changes the design drops it).
        Returns {'ok', 'limited', 'values', 'message', 'iterations', 'ms'}."""
        r = json.loads(self._doc.assembly_drive(_jid(joint), json.dumps(value), prefix))
        if commit:
            self._doc.assembly_commit("Drive " + _jid(joint))
        return r

    def drag(self, occurrence, to, grab=None, commit=False):
        """Pulls an occurrence (at `grab`, a world point; default its origin) towards `to` as far
        as its joints and limits let it; loops follow. A free one moves with whatever is jointed
        to it. Live until d.commit_pose() (commit=True: at once). Returns {'ok', 'limited',
        'reached', 'gap', 'iterations', 'ms'}."""
        g = "" if grab is None else json.dumps([float(v) for v in grab])
        r = json.loads(self._doc.assembly_drag(str(occurrence), json.dumps([float(v) for v in to]), g))
        if commit:
            self.commit_pose("Drag")
        return r

    def end_drag(self, commit=True):
        """The drag is over: the next one grabs afresh. commit: keep where it ended."""
        self._doc.assembly_end_drag()
        if commit:
            self.commit_pose("Drag")

    def rest(self, commit=True):
        """Settle joint rests together. Return ok, limited and unresolved joint keys."""
        result = json.loads(self._doc.assembly_rest())
        if commit:
            self.commit_pose("To rest")
        return result

    def commit_pose(self, label="Move"):
        """Keeps where the live assembly is (one undo step). False: nothing had moved."""
        return self._doc.assembly_commit(label)

    # ---- positions not captured (Fusion's Capture Position / Revert)
    @property
    def position_pending(self):
        """True while parts have been moved live (a drag, a jog, a drive or a motion not committed) and not captured."""
        return bool(self._doc.position_pending())

    @property
    def position_moved(self):
        """The occurrences' paths that stand somewhere else than the design has them (moved, not captured)."""
        return list(self._doc.position_moved())

    def capture_position(self):
        """Keeps every pending move as a Position feature on the timeline (Fusion's: "Position1", ...; at the marker): one undo
        step, "Capture Position" (undo takes it out). Rolled back past, suppressed or deleted, the parts stand as before it;
        nothing is rebuilt either way. Returns the feature's name (a str), or False: nothing pending."""
        name = self._doc.capture_position()
        return name if name else False

    def revert_position(self):
        """Every part moved and not captured back where the design has it (the latest Position on the timeline, else the
        stored placements). False: nothing pending."""
        return bool(self._doc.revert_position())

    @property
    def positions(self):
        """The Position features (captured positions) in timeline order: [{"name", "id", "occurrences": [paths], "joints":
        {joint key: [deg | mm, ...]}, "status"}] (status as d.timeline() says it: ok | suppressed | rolled back | ...)."""
        status = {t[0]: t[2] for t in self.timeline()}
        features = self._features("position", "joint")
        by_id = {f["id"]: f for f in features}
        out = []
        for f in features:
            if f.get("type") != "position":
                continue
            data = f.get("data", {})
            joints = {}
            for key, q in data.get("values", {}).items():
                jf = by_id.get(key.split("@")[0], {})
                names = _JOINT_VALUE_NAMES.get(jf.get("data", {}).get("type", ""), [])
                joints[key] = [x if (k < len(names) and names[k].startswith("slide")) else math.degrees(x) for k, x in enumerate(q)]
            out.append({"name": f.get("name"), "id": f.get("id"), "occurrences": list(data.get("poses", {})), "joints": joints,
                        "status": status.get(f.get("name"))})
        return out

    # ---- named poses: an assembly's joint values kept by name ("closed", "open 90"); switching moves through the joints
    def save_pose(self, name):
        """Where everything stands now (moves not captured included) kept as `name` (again: replaced): every joint's values,
        and the placements of parts no joint or ground places (the rest follow from the values). One undo step."""
        self._op("pose.save", name=name)

    def pose(self, name):
        """Goes to pose `name` through the joints, as the mechanism would move there: every joint's values from where they
        stand to the pose's, together, in small steps, each solved (closed loops held all the way, limits kept); parts no
        joint places carried to the pose's placements. Lands on the pose itself (the result is what stepping gives).
        Nothing is rebuilt. One undo step. Returns what the pose has that's no longer here (paths, joint keys), a list
        with .ok (False: a step couldn't be taken, it stopped there), .limited and .message."""
        r = self._op("pose.activate", name=name)
        out = PoseResult(r.get("missing", []))
        out.ok = bool(r.get("ok", True))
        out.limited = bool(r.get("limited", False))
        out.message = r.get("message", "")
        return out

    @property
    def poses(self):
        """[{"name", "occurrences": n (the free parts' placements it keeps), "joints": {joint key: [deg | mm, ...]}}], in the
        order saved."""
        out = []
        for p in self._metadata().get("namedPoses", []):
            out.append({"name": p["name"], "occurrences": len(p.get("poses", {})),
                        "joints": {k: [math.degrees(x) for x in v] for k, v in p.get("values", {}).items()}})
        return out

    def pose_path(self, name, frames=20, sample=None):
        """The way d.pose(name) would go from where everything stands now, nothing moved: `frames` steps along it, each
        {"at" (fraction), "ok", "limited", "gap" (mm), "angle_gap" (deg): the worst loop joint's then, "values": {joint key:
        [deg | mm]}, "poses": {path: 12 numbers, world} for the occurrences in `sample`}."""
        s = json.dumps([str(p) for p in sample]) if sample else ""
        return json.loads(self._doc.assembly_pose_path(name, int(frames), s))

    def rename_pose(self, name, to):
        self._op("pose.rename", name=name, to=to)

    def delete_pose(self, name):
        self._op("pose.delete", name=name)

    def motion(self, joint=None, value=None, from_=None, to=None, values=None, drives=None, duration=2.0,
               fps=60, mode="once", sample=None, prefix=None, commit=False, notify=False):
        """Motion study: plays a joint through its range (from_, to: default its limits; a full
        turn if it has none) or through values=[(seconds, value), ...], or several at once
        (drives=[{'joint', 'from', 'to', ...}]); the rest follows through the solver. mode: once,
        ping_pong, loop (one period here). sample: occurrences to trace. Runs flat out, undrawn
        (notify: tell the window each frame; cc.app.play plays it in real time): {'frames',
        'ms_mean', 'ms_max', 'stuck', 'limited', 'values', 'trace'}."""
        spec = {"duration": duration, "fps": fps, "mode": mode}
        if joint is not None:
            spec["joint"] = _jid(joint)
        if value:
            spec["value"] = value
        if from_ is not None:
            spec["from"] = from_
        if to is not None:
            spec["to"] = to
        if values is not None:
            spec["values"] = [list(v) for v in values]
        if drives is not None:
            spec["drives"] = [dict(x, joint=_jid(x["joint"])) for x in drives]
        if sample:
            spec["sample"] = [str(s) for s in sample]
        if prefix:
            spec["prefix"] = prefix
        r = json.loads(self._doc.assembly_motion(json.dumps(spec), bool(notify)))
        if commit:
            self.commit_pose("Motion")
        return r

    # ---- browser folders
    @property
    def folders(self):
        """The browser's folders: [{'id', 'name', 'kind', 'parent', 'items'}]."""
        d = self._metadata()
        held = {}
        for key, fid in d.get("folderOf", {}).items():
            held.setdefault(fid, []).append(key)
        return [dict(f, items=sorted(held.get(f["id"], []))) for f in d.get("folders", [])]

    def folder(self, kind, name=None, parent=None):
        """A browser folder for "bodies", "sketches" or "components", optionally inside
        another (`parent`: its name or id). Returns its id."""
        args = {"kind": kind}
        if name:
            args["name"] = name
        if parent:
            args["parent"] = parent
        return self._op("folder.create", **args)["id"]

    def move_to_folder(self, items, folder=None):
        """Files bodies, sketches or folders (names or ids) in `folder` (None: back to the top)."""
        if isinstance(items, (str, dict)):
            items = [items]
        folders = {f["id"]: f for f in self.folders}
        names = {f["name"]: f["id"] for f in self.folders}
        keys = []
        for it in items:
            if isinstance(it, dict):
                it = it.get("id", it.get("name"))
            if it in folders or it in names:
                keys.append("folder:" + (it if it in folders else names[it]))
                continue
            try:
                f = self._feature(it)
                if f["type"] == "sketch":
                    keys.append("sketch:" + f["id"])
                    continue
            except KeyError:
                pass
            keys.append("body:" + self.body(it)["id"])
        self._op("folder.move", items=keys, folder=folder or "")

    def rename_folder(self, folder, name):
        self._op("folder.rename", folder=folder, name=name)

    def delete_folder(self, folder):
        """Removes the folder; what it held moves up a level."""
        self._op("folder.delete", folder=folder)

    # ---- undo / transactions
    def undo(self):
        return self._doc.undo()

    def redo(self):
        return self._doc.redo()

    @contextlib.contextmanager
    def transaction(self, label="Edit"):
        """Groups everything inside into one undo step; an exception undoes all of it."""
        self._doc.begin(label)
        try:
            yield self
        except BaseException:
            # An inner transaction may already have aborted the entire group.
            batch = self.__dict__.get("_batch")
            if batch is not None:
                batch._failed = True
            if self._doc.in_transaction:
                self._doc.abort()
            raise
        else:
            self._doc.commit()

    def batch(self, label="Batch edit", strict=None):
        """Defer compatible rebuilds and feature summaries, one undo step. Geometry reads/picks build when needed;
        exit builds the final model. Exceptions roll back the batch. strict=None follows d.strict; True also refuses
        new downstream errors at the final checkpoint. Nested batches join the outer batch (its strict policy applies).
        Use `with d.batch() as b: ...`, then b.report for elapsed time, rebuild/cache counts and slow features.
        Returned feature names/ids/params work immediately; reading summary fields flushes. Their status is then current,
        measured=False (no per-call volume delta); b.changes gives the net body/volume changes across the whole batch.
        Sketch construction should still use s.batch() to combine its solves. Saving or querying geometry is a checkpoint,
        so put those after your edits when possible. File writes themselves are not undone on a later exception.
        """
        from .batch import DesignBatch
        return DesignBatch(self, label, strict)

    def build_stats(self):
        """Cumulative rebuild/cache counts, phase milliseconds and feature costs; never waits. Includes previews and
        cancelled work; a fork sharing this design's cache shares its counters. Subtract snapshots to time an operation.
        """
        return json.loads(self._doc.build_stats_json())

    # ---- results
    def info(self, wait=True):
        """Everything about the current result: timeline, parameters, bodies, sketches."""
        return json.loads(self._doc.result_json(wait))

    def timeline(self):
        """[(name, type, status, messages)] in timeline order."""
        return [(f["name"], f["type"], f["status"], f["messages"]) for f in json.loads(self._doc.timeline_json())]

    @property
    def errors(self):
        """{feature name: messages} for features that failed or warned."""
        return {f["name"]: f["messages"] for f in json.loads(self._doc.timeline_json())
                if f["status"] in ("error", "warning")}

    @property
    def bodies(self):
        return self.info()["bodies"]

    def body(self, ref):
        bodies = self.bodies
        for b in bodies:
            if b["id"] == ref or b["name"] == ref:
                return b
        for b in bodies:
            if ref in b.get("aliases", []):
                return b
        raise KeyError("no body %r" % (ref,))

    def volume(self):
        return sum(b["volume"] for b in self.bodies)

    # ---- files
    def save(self, path):
        # Native save waits for the built state; no need to describe/serialize the whole model merely to wait for it.
        batch = self.__dict__.get("_batch")
        if batch is not None and batch.strict:
            batch.flush()   # a strict batch must not save a failed intermediate model
        self._doc.save(str(path))

    def import_file(self, path, name=None, scale=1.0, as_assembly=False, folder=None, transform=None, grounded=False, colors=True,
                    simplify=None):
        """Bring a file into the design as a base feature (kept whole, nothing refers back to the file): STEP, IGES,
        BREP as solids; STL, OBJ, 3MF as mesh bodies. scale: millimetres per file unit, for meshes (which carry
        none). Returns {"feature", "bodies": [ids]}. Body names and colours come from the file if it has them.

        as_assembly=True (a STEP): its product tree kept, a component per product (named for it), an occurrence per instance
        (its name and placement), a product used several times one component placed again. In a part each part product's
        bodies are a base feature in its component; in an assembly each is written as a part file of its own in `folder`
        (default: beside the assembly, which must be saved then) and inserted. One top product is the component that comes
        in (name: its occurrence's name), several go under one named for the file. transform / grounded: that top occurrence's.
        Returns {"component", "occurrence", "path", "components": {id: product}, "products", "files": [part files written]}.

        colors=False: a STEP's colours (its presentation styles) aren't read at all.
        simplify (a bought part made light for assemblies, cc/kernel/Simplify.h): True / "default", "hidden" (only bodies no
        ray from outside reaches: what's inside a case), or {"hidden", "detail", "fillet_max" (mm, 1), "hole_max" (mm, 0: none),
        "threads" (modelled ones), "face_area" (mm², 0.05), "max_volume_change" (0.05), "thread_volume_max" (0.15: a thread fill adding more of the body is refused; grooves aren't held to max_volume_change), "seconds" (per body, 5), "total_seconds" (60)}. The file's
        own bodies come in too, as "<name> (full)", suppressed, and a design without configurations gets "Default" (the light
        one) and "Full" (for drawings; insert_design(path, configuration="Full") places the full one). The result has
        "simplified": {"faces_in", "faces_out", "bodies_in", "bodies_out", "hidden", "removed", "ms", ...}. As an assembly:
        each part product's bodies (written part files hold both and the two configurations)."""
        extra = {}
        if not colors:
            extra["colors"] = False
        if simplify not in (None, False):
            extra["simplify"] = simplify
        if as_assembly:
            options = dict(extra, grounded=bool(grounded))
            if name:
                options["name"] = name
            if folder is not None:
                options["folder"] = os.fspath(folder)
            if transform is not None:
                options["transform"] = _transform(transform)
            return json.loads(self._doc.import_assembly(os.fspath(path), json.dumps(options)))
        return json.loads(self._doc.import_file(str(path), float(scale), name or "", False, json.dumps(extra) if extra else ""))

    def export(self, path, bodies=None, deflection=0, angle=0.35, scale=1.0, binary=True, as_assembly=False):
        """Write the design's bodies to a file, by its extension: STEP, IGES, BREP, STL, OBJ, 3MF. An assembly's
        bodies go where they're placed. bodies: names or ids, default all that are built. deflection (mm) and angle
        (radians) are a mesh's fineness; scale is file units per millimetre for meshes; binary: STL's form.
        as_assembly=True (STEP): the component tree as STEP products, a product per component placed by its occurrences
        (one product however many times it's placed), as Fusion writes an assembly; import_file(as_assembly=True) reads it back."""
        if as_assembly:
            if not str(path).lower().endswith((".step", ".stp")):
                raise ValueError("as_assembly: a .step file")
            self._doc.export_file(str(path), json.dumps({"assembly": True}))
            return str(path)
        spec = {"deflection": float(deflection), "angle": float(angle), "scale": float(scale), "binary": bool(binary)}
        if bodies is not None:
            spec["bodies"] = self._bodies(bodies)
        self._doc.export_file(str(path), json.dumps(spec))
        return str(path)

    @property
    def path(self):
        return self._doc.path or None

    @property
    def name(self):
        return self._doc.name

    def __repr__(self):
        d = json.loads(self._doc.summary_json())
        return "<Design %r: %d parameters, %d features>" % (d["name"], d["parameters"], d["features"])


def _image_size(raw, name):
    """A PNG's or JPEG's width and height, from its header."""
    if raw[:8] == b"\x89PNG\r\n\x1a\n" and len(raw) > 24:
        return int.from_bytes(raw[16:20], "big"), int.from_bytes(raw[20:24], "big")
    if raw[:2] == b"\xff\xd8":
        i = 2
        while i + 9 < len(raw):
            if raw[i] != 0xff:
                i += 1
                continue
            marker = raw[i + 1]
            if marker in (0xc0, 0xc1, 0xc2):
                return int.from_bytes(raw[i + 7:i + 9], "big"), int.from_bytes(raw[i + 5:i + 7], "big")
            i += 2 + int.from_bytes(raw[i + 2:i + 4], "big")
    raise ValueError("%s isn't a PNG or JPEG" % (name,))


def open_design(path, show=True):
    """Open a .ccd file."""
    # (Shown in the window: meshed as it's built, so the window doesn't wait for a second rebuild to mesh it; headless, never.)
    shown = bool(show) and _native.app_available()
    return Design(_doc=_native.Document.open(str(path), tessellate=shown), show=show)


def describe_design(path):
    """What a .ccd offers Derive: {"bodies": [names], "params": [{"name", "expression", "value"}], "sketches": [names]}."""
    return json.loads(_native.describe_design(os.fspath(path)))


class Project:
    """A folder of designs, parts (.ccd) and assemblies (.cca), each save kept as a version (.versions/<name>/v<n>.ccd or .cca)."""

    def __init__(self, folder):
        self.folder = os.fspath(folder)

    @property
    def designs(self):
        """[{"name", "path", "kind": "part" | "assembly", "modified", "size", "thumbnail"?, "versions": [{"n", "path", "modified", "comment"?}]}], newest first."""
        return json.loads(_native.project_list(self.folder))

    def save(self, design, name=None, comment=""):
        """Saves as <folder>/<name>.ccd (an assembly: .cca) and keeps it as the next version. Returns that version's number.
        A name is one design: a part and an assembly can't share it."""
        return design._doc.save_to_project(self.folder, name or design.name, comment)

    def rename(self, name, new_name):
        """A design, with its versions and thumbnail. The designs in the project that use it are pointed at it under its new name
        (a design open in the window: relink it, or it'll find the file missing). Returns the files changed."""
        return json.loads(_native.project_rename(self.folder, name, new_name))

    def delete(self, name):
        """A design, with its versions and thumbnail."""
        _native.project_delete(self.folder, name)

    def promote(self, name, version):
        """An old version made current, as a new version on top: nothing's lost. Returns that version's number."""
        return _native.project_promote(self.folder, name, int(version))

    def path_of(self, name, version=None):
        file = _native.project_file(self.folder, name)
        return _native.project_version_path(file, int(version)) if version else file

    def open(self, name, version=None, show=True):
        return open_design(self.path_of(name, version), show=show)

    def __repr__(self):
        return "<Project %s>" % self.folder

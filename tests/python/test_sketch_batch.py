"""with s.batch(): ... — a sketch's additions gathered into one sketch.edit op (one solve, one undo step)."""
import time

import pytest

import cleancad as cc
from cleancad.design import OpError, _Batch


def ops_counter(d, monkeypatch):
    sent = []
    real = d._op

    def counting(op, **args):
        if op == "sketch.edit":
            sent.append(args)
        return real(op, **args)

    monkeypatch.setattr(d, "_op", counting)
    return sent


def test_a_batch_is_one_op_and_one_undo_step(monkeypatch):
    d = cc.Design("batch", show=False)
    s = d.sketch("S", "XY")
    sent = ops_counter(d, monkeypatch)
    with s.batch() as b:
        lines = s.polyline((0, 0), (40, 0), (40, 20), (0, 20), closed=True)
        s.horizontal(lines[0])
        s.vertical(lines[1])
        s.horizontal(lines[2])
        s.vertical(lines[3])
        w = s.distance(lines[0], None, "40 mm")
        h = s.distance(lines[1], None, "20 mm")
        c = s.circle(("20 mm", "10 mm"), d="8 mm")
        assert s.points.keys() == {"O"}, "inside, the sketch is as it was"
    assert len(sent) == 1 and b.ops == 1
    assert b.id(w).startswith("d") and b.id(h).startswith("d") and b.id(w) != b.id(h), (b.id(w), b.id(h))
    assert b.id(c) in [x["id"] for x in s.curves]
    st = s.status()
    assert st["fully_constrained"], st
    assert len(s.curves) == 5
    # The provisional ids still work after it, in this sketch's calls.
    s.fillet(lines[1].p1, "2 mm")
    assert len(s.curves) == 6
    d.undo()
    d.undo()
    assert s.curves == [], "the whole batch was one undo step"


def test_what_a_batch_refuses_is_named_and_nothing_is_added():
    d = cc.Design("batch", show=False)
    s = d.sketch("S", "XY")
    with pytest.raises(OpError, match=r"call 4 of 5 \(Dimension"):
        with s.batch():
            l = s.line((0, 0), (40, 0))
            s.horizontal(l)
            s.distance(l, None, "40 mm")
            s.distance(l.p0, l.p1, "30 mm", orient="horizontal")   # (the same length, another value: a conflict)
            s.circle((60, 0), r=5)
    assert s.curves == [], "nothing of it is added"


def test_drop_leaves_out_what_is_refused_and_keeps_the_rest():
    d = cc.Design("batch", show=False)
    s = d.sketch("S", "XY")
    with s.batch() as b:
        rect = s.polyline((0, 0), (40, 0), (40, 20), (0, 20), closed=True)
    with s.batch(drop=True) as b:
        s.horizontal(rect[0])
        s.vertical(rect[1])
        s.horizontal(rect[2])
        s.vertical(rect[3])
        s.distance(rect[0], None, "40 mm")
        s.distance(rect[2], None, "35 mm")          # refused: the opposite side is 40
        s.distance(rect[1], None, "20 mm")
        s.perpendicular(rect[0], rect[1])          # redundant, but holds: kept, as outside a batch
        s.parallel(rect[0], rect[1])               # refused: it's perpendicular
    assert [x["index"] for x in b.dropped] == [6, 9], b.dropped
    assert "35 mm" in b.dropped[0]["call"] and "over-constrain" in b.dropped[0]["error"], b.dropped
    assert b.ops > 1
    st = s.status()
    assert st["solved"] and st["dof"] == 0, st   # (its first corner is the origin)
    lengths = sorted(round(k["value"], 6) for k in s.dimensions)
    assert lengths == [20, 40]


def test_a_call_using_what_a_dropped_call_made_goes_too():
    d = cc.Design("batch", show=False)
    s = d.sketch("S", "XY")
    l = s.line((0, 0), (40, 0))
    s.horizontal(l)
    s.distance(l, None, "40 mm")
    with s.batch(drop=True) as b:
        made = _Batch(s)
        p = made.tmp("p")
        made.points[p] = [50.0, 0.0]
        bad = made.curve("line", p0=p, p1="p999")   # a point that isn't there: refused
        made.send("Line")
        s.vertical(bad)
        s.circle((80, 0), r=3)
    assert [x["index"] for x in b.dropped] == [1, 2], b.dropped
    assert "left out" in b.dropped[1]["error"]
    assert b.id(bad) is None
    assert len(s.curves) == 2


def test_a_make_tool_inside_sends_whats_gathered_first(monkeypatch):
    d = cc.Design("batch", show=False)
    s = d.sketch("S", "XY")
    with s.batch() as b:
        lines = s.polyline((0, 0), (30, 0), (30, 30), closed=False)
        s.fillet(lines[0].p1, "3 mm")         # a make tool: needs the lines there
        s.horizontal(lines[0])
    assert b.ops == 2, "the lines went before the fillet (an op of its own), the constraint after it"
    assert any(c["type"] == "arc" for c in s.curves)
    d.undo()
    assert s.curves == [], "still one undo step"


def test_an_exception_inside_adds_nothing():
    d = cc.Design("batch", show=False)
    s = d.sketch("S", "XY")
    with pytest.raises(ZeroDivisionError):
        with s.batch():
            s.line((0, 0), (10, 0))
            1 / 0
    assert s.curves == []


def test_a_big_sketch_batched_is_much_faster():
    def draw(s, n):
        prev = None
        for i in range(n):
            l = s.line((i * 10, 0), (i * 10 + 8, 0))
            s.horizontal(l)
            s.distance(l, None, "8 mm")
            if prev is not None:
                s.distance(prev.p1, l.p0, "2 mm", orient="horizontal")
            prev = l
        s.coincident(prev.p1, "X")

    d = cc.Design("plain", show=False)
    t = time.perf_counter()
    draw(d.sketch("S", "XY"), 15)
    plain = time.perf_counter() - t
    d2 = cc.Design("batched", show=False)
    s2 = d2.sketch("S", "XY")
    t = time.perf_counter()
    with s2.batch() as b:
        draw(s2, 15)
    batched = time.perf_counter() - t
    assert b.ops == 1
    assert len(s2.curves) == 15
    assert batched < plain / 3, (plain, batched)

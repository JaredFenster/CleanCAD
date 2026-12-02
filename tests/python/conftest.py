"""CLEANCAD_SWEEP=1: after each test, every design it made must survive being saved and opened, and undone and redone all the way.

Slower than the suite alone, and a net under all of it rather than a test of anything in particular: whatever a test builds, however odd, has to come back the same."""
import json
import os
import tempfile

import pytest

SWEEP = os.environ.get("CLEANCAD_SWEEP") == "1"


def _state(d):
    """What must come back: each body's size and shape, and how each feature went."""
    bodies = []
    for b in d.bodies:
        bodies.append((b["name"], round(b.get("volume", 0), 3), round(b.get("area", 0), 2), b.get("faces"), b.get("edges")))
    return {"bodies": sorted(bodies, key=str), "timeline": [(t[0], t[1], t[2]) for t in d.timeline()], "params": {k: round(v, 6) for k, v in d.params.items()}}


def _differences(a, b):
    out = []
    if a["timeline"] != b["timeline"]:
        out.append("timeline %s != %s" % ([x for x in a["timeline"] if x not in b["timeline"]][:3], [x for x in b["timeline"] if x not in a["timeline"]][:3]))
    if a["params"] != b["params"]:
        out.append("params %s" % ({k: (a["params"].get(k), b["params"].get(k)) for k in set(a["params"]) | set(b["params"]) if a["params"].get(k) != b["params"].get(k)},))
    if len(a["bodies"]) != len(b["bodies"]):
        out.append("%d bodies != %d" % (len(a["bodies"]), len(b["bodies"])))
    else:
        for x, y in zip(a["bodies"], b["bodies"]):
            if x[0] != y[0] or x[3] != y[3] or x[4] != y[4] or abs(x[1] - y[1]) > 1e-3 * max(1, abs(x[1])) or abs(x[2] - y[2]) > 1e-3 * max(1, abs(x[2])):
                out.append("body %s != %s" % (x, y))
    return out


def _sweep(d, cc):
    problems = []
    try:
        before = _state(d)
    except Exception as e:
        return ["its state can't be read: %r" % (e,)]
    if not before["timeline"]:
        return []
    with tempfile.TemporaryDirectory() as folder:
        # Saved and opened: a fresh build from the file alone.
        path = os.path.join(folder, "x" + getattr(d, "extension", ".ccd"))   # (an assembly is a .cca)
        try:
            d.save(path)
            again = cc.open(path, show=False) if "show" in cc.open.__code__.co_varnames else cc.open(path)
            problems += ["reopened: " + p for p in _differences(before, _state(again))]
        except Exception as e:
            problems.append("save and open raised %r" % (e,))
    # All the way back, and all the way forward.
    try:
        steps = 0
        while d._doc.can_undo and steps < 2000:
            d.undo()
            steps += 1
        while d._doc.can_redo and steps > 0:
            d.redo()
            steps -= 1
        problems += ["undo all, redo all: " + p for p in _differences(before, _state(d))]
    except Exception as e:
        problems.append("undo and redo raised %r" % (e,))
    return problems


@pytest.fixture(autouse=True)
def _round_trips(request):
    if not SWEEP:
        yield
        return
    import cleancad as cc
    from cleancad import design as design_module
    made = []
    original = design_module.Design.__init__

    def init(self, *args, **kwargs):
        original(self, *args, **kwargs)
        made.append(self)

    design_module.Design.__init__ = init
    try:
        yield
    finally:
        design_module.Design.__init__ = original
    seen = set()
    report = []
    for d in made:
        if id(d._doc) in seen:
            continue
        seen.add(id(d._doc))
        for p in _sweep(d, cc):
            report.append({"test": request.node.nodeid, "design": d.name, "problem": p})
    with open(os.environ.get("CLEANCAD_SWEEP_LOG", "/tmp/sweep.jsonl") + ".count", "a", encoding="utf-8") as f:
        f.write(str(len(seen)) + chr(10))
    if report:
        with open(os.environ.get("CLEANCAD_SWEEP_LOG", "/tmp/sweep.jsonl"), "a", encoding="utf-8") as f:
            for r in report:
                f.write(json.dumps(r) + "\n")

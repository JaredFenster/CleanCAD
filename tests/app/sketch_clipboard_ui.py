"""Sketch clipboard placement, cancellation, independent dimensions and cross-file paste."""
import json
import math
import os
from pathlib import Path
import traceback

import cleancad as cc

checks = {}
shots = Path(os.environ["CLEANCAD_SHOTS"])


def check(label, ok, detail=None):
    checks[label] = bool(ok)
    print("CHECK", label, bool(ok), "" if ok else str(detail)[:450], flush=True)


def state():
    return cc.app.ui_state()["sketch_editor"]


def key(name):
    cc.app.key(name)
    cc.app.wait(160)


def mouse(action, x, y, mods=""):
    cc.app.mouse(action, *cc.app.project(world(x, y)), modifiers=mods)


def select(a, b):
    mouse("move", *a)
    mouse("press", *a)
    mouse("drag", *b)
    mouse("release", *b)
    cc.app.wait(100)


def place(x, y):
    mouse("move", x, y)
    mouse("click", x, y)
    cc.app.wait(250)


def begin(s, view="top"):
    cc.app.view(view)
    cc.app.edit_sketch(s)
    cc.app.wait(580)
    cc.app.view(view)
    cc.app.sketch_tool("select")
    cc.app.wait(160)


def copied(s):
    return [c for c in s._data()["curves"] if c["type"] == "circle"]


try:
    cc.app.projection("orthographic")
    world = lambda x, y: (x, y, 0)
    d = cc.Design("Clipboard source")
    s = d.sketch("Profile", "XY")
    ln = s.line((-30, 6), (-14, 6))
    arc = s.arc((-14, 12), ln.p1, (-8, 12))
    s.tangent(ln, arc)
    s.horizontal(ln)
    circle = s.circle((-22, 17), d=6, construction=True)
    size = s.dimensions[-1]["param"]
    s.fix(ln.p0)
    s.line((-44, -27), (-32, -23))
    s.point((-55, -40))
    s.point((55, 40))
    begin(s)
    for i in range(3):
        cc.app.sketch_tool("tangent")
        first, second = (-23, 6), (-14+6/math.sqrt(2), 12-6/math.sqrt(2))
        if i % 2:
            first, second = second, first
        place(*first)
        place(*second)
        cc.app.sketch_tool("select")
    check("repeated tangent picks leave a single relation",
          sum(k["type"] == "tangent" for k in s._data()["constraints"]) == 1, s._data())
    select((-33, 24), (-5, 2))
    check("window selects line, arc and circle", {str(ln), str(arc), str(circle)} <= set(state()["selection"]), state())
    key("Ctrl+C")
    key("Ctrl+V")
    mouse("move", 12, -12)
    cc.app.wait(110)
    st = state()
    check("live preview has all three curves", st.get("paste", {}).get("strokes") == 3, st)
    check("preview has not changed source", len(s.curves) == 4)
    cc.app.screenshot(str(shots / "paste-preview.png"))
    key("Escape")
    check("cancel leaves source and selection intact", "paste" not in state() and len(s.curves) == 4 and
          str(ln) in state()["selection"])
    key("Ctrl+V")
    place(20, -12)
    after = s._data()
    check("paste exactly selected curves", len(s.curves) == 7 and len(copied(s)) == 2, after)
    check("only new entities selected", len(state()["selection"]) >= 3 and not {str(ln),str(arc),str(circle)}.intersection(state()["selection"]))
    check("copy is independently dimensioned", len(s.dimensions) == 2 and s.dimensions[-1]["param"] != size, s.dimensions)
    check("construction flag preserved", copied(s)[-1]["construction"])
    kinds = [c["type"] for c in after["constraints"]]
    check("internal tangency and horizontal retained, fix omitted", kinds.count("tangent") == kinds.count("horizontal") == 2 and kinds.count("fix") == 1, kinds)
    new_line, new_arc = [next(c for c in after["curves"] if c["type"] == t and c["id"] in state()["selection"]) for t in ("line","arc")]
    check("joined endpoint shared", new_line["p1"] == new_arc["start"])
    a = s.points[new_line["p0"]]
    check("preview follows mouse", math.dist(a, (9,-19)) < .3, a)
    key("Ctrl+Z")
    check("one undo removes the whole copy", len(s.curves) == 4 and len(s.dimensions) == 1, s._data())
    key("Ctrl+Y")
    check("redo restores complete group", len(s.curves) == 7 and len(s.dimensions) == 2)
    cc.app.finish_sketch()
    cc.app.wait(240)
    s.set_dimension(size, "8 mm")
    check("source edit leaves copy unchanged", [round(dm["value"], 4) for dm in s.dimensions] == [8, 6], s.dimensions)
    d.save(str(shots/"Source.ccd"))

    # An empty sketch in another file, with a different plane and local ids.
    target = cc.Design("Clipboard destination")
    dest = target.sketch("Other", "XZ")
    target.save(str(shots/"Other.ccd"))
    world = lambda x, y: (x, 0, y)
    begin(dest, "front")
    key("Ctrl+V")
    mouse("move", 0, 0)
    cc.app.wait(100)
    check("preview snaps to origin in another document", (state().get("snap") or {}).get("point") == "O", state())
    key("Return")
    cc.app.wait(180)
    data = dest._data()
    check("cross-file paste is solved", len(dest.curves) == 3 and dest.status()["solved"], data)
    check("snapshot survives source changes", len(dest.dimensions) == 1 and abs(dest.dimensions[0]["value"]-6) < 1e-6)
    check("only local references", all(set(c["refs"]) <= (set(data["points"]) | {cv["id"] for cv in data["curves"]})
                                      for c in data["constraints"] + data["dimensions"]))
    start = dest.points
    first = next(c for c in data["curves"] if c["type"] == "line")["p0"]
    check("placed on local plane", math.dist(start[first], (-11,-7)) < .15, start)
    mouse("move", *start[first])
    mouse("press", *start[first])
    mouse("drag", 2, -1, "alt")
    cc.app.wait(130)
    check("immediately draggable as a group", state().get("group_drag"), state())
    mouse("release", 2, -1, "alt")
    cc.app.wait(200)
    end = dest.points
    check("all copied points move together", all(math.dist(end[k], (x+13, y+6)) < .25 for k,(x,y) in start.items() if k != "O"), end)
    key("Ctrl+V")
    place(-21, -18)
    check("repeat paste makes fresh ids", len(dest.curves) == 6 and len(dest.dimensions) == 2 and dest.status()["solved"])
    cc.app.finish_sketch()
    cc.app.wait(250)
    target.save(str(shots/"Result.ccd"))
    reopened = cc.open(str(shots/"Result.ccd"), show=False).sketch_of("Other")
    check("save and reopen", len(reopened.curves) == 6 and reopened.status()["solved"])
except Exception:
    traceback.print_exc()
    checks["completed"] = False
print("RESULT "+json.dumps(dict(ok=all(checks.values()), checks=len(checks), failed=[k for k,v in checks.items() if not v])))
cc.app.quit()

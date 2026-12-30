"""Pick linked face edges directly from sketch constraints and dimensions."""
import json
import math
import os
from pathlib import Path
import traceback

import cleancad as cc


checks = {}
shots = Path(os.environ["CLEANCAD_SHOTS"])


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, bool(ok), "" if ok else str(detail)[:600], flush=True)


def state():
    return cc.app.ui_state()["sketch_editor"]


def move(x, y, z=10):
    pt = cc.app.project((x, y, z))
    cc.app.mouse("move", *pt)
    cc.app.wait(45)
    return pt


def click(*p, action="click"):
    cc.app.mouse(action, *move(*p))
    cc.app.wait(140)


def drag(start, end):
    src = move(*start)
    dst = cc.app.project((*end, 10))
    cc.app.mouse("press", *src)
    cc.app.mouse("drag", *dst)
    cc.app.wait(90)
    cc.app.mouse("release", *dst)
    cc.app.wait(190)


def tool(name):
    cc.app.sketch_tool(name)
    cc.app.wait(60)


def begin(s):
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.wait(450)
    print("FRAME", state().get("frame"), flush=True)


def finish():
    tool("select")
    cc.app.finish_sketch()
    cc.app.wait(150)


def support(s, kind, item):
    return [r["refs"] for r in s._data().get("constraints", []) if r["type"] == kind and
            str(item) in r["refs"] and any(i.startswith("__support_") for i in r["refs"])]


def projections(s):
    return s._data().get("projections", [])


def wall(name):
    d = cc.Design(name)
    d.param("R", "10 mm")
    d.param("width", "80 mm")
    d.box("Wall", "width", 50, 10)
    corner = d.edges().parallel("Z").max("X").max("Y").first
    d.fillet("Corner", [corner], "R")
    s = d.sketch("On wall", d.faces().normal("+Z").max("Z").first)
    return d, s


try:
    cc.app.projection("orthographic")
    d, s = wall("Corner snaps")
    p = s.point((-16, 7))
    q = s.point((12, -6))
    r = s.point((20, 10))
    begin(s)
    check("five distinct corners", state()["support_vertices"] == 5, state())
    tool("coincident")
    click(-16, 7)
    move(-39.6, 24.7)
    hover = state()["hover_id"]
    check("corner highlights", hover.startswith("__support_") and "_v" in hover, hover)
    cc.app.screenshot(str(shots / "corner-hover.png"))
    click(-39.6, 24.7)
    check("point to corner", support(s, "coincident", p) and math.dist(s.points[p], (-40, 25)) < 1e-5,
          s._data())
    check("only vertex linked", len(projections(s)) == 1 and "vertices" in projections(s)[0], projections(s))
    click(30.3, 24.7)
    click(20, 10)
    check("fillet endpoint first", support(s, "coincident", r) and math.dist(s.points[r], (30, 25)) < 1e-5,
          s._data())
    tool("point")
    move(-39.6, -24.5)
    sn = state()["snap"]
    check("point snaps to vertex", sn and sn["label"] == "Vertex" and
          math.dist((sn["u"], sn["v"]), (-40, -25)) < 1e-5, sn)
    click(-39.6, -24.5)
    added = set(s._data()["points"]) - {p, q, r}
    placed = next(iter(added), "")
    check("placed point attached", len(added) == 1 and support(s, "coincident", placed) and
          math.dist(s.points[placed], (-40, -25)) < 1e-5, s._data())
    tool("select")
    drag((12, -6), (39.5, -24.6))
    check("dragged point attached", support(s, "coincident", q) and math.dist(s.points[q], (40, -25)) < 1e-5,
          s._data())
    finish()
    check("no extra profiles", not s.profiles() and s.status()["fully_constrained"], s.status())
    d.set(width="96 mm", R="12 mm")
    expected = {p: (-48, 25), q: (48, -25), r: (36, 25), placed: (-48, -25)}
    check("corners follow width and radius", all(key in s.points and math.dist(s.points[key], xy) < 1e-5
                                                 for key, xy in expected.items()), s.points)

    file = str(shots / "linked-corners.ccd")
    d.save(file)
    again = cc.open(file, show=False)
    again.set(width="84 mm", R="9 mm")
    restored = cc.Sketch(again, s.id)
    check("saved corner stays linked", math.dist(restored.points[r], (33, 25)) < 1e-5, restored.points)

    d, s = wall("Corner priority")
    # A stroke continues across the corner, so it would otherwise take this click.
    s.line((-46, -25), (-30, -25))
    begin(s)
    tool("line")
    click(-39.6, -24.8)
    click(39.7, 14.8)
    finish()
    line = s._data()["curves"][-1]
    check("both new line ends attached", len(projections(s)) == 2 and
          all(support(s, "coincident", line[end]) for end in ("p0", "p1")), s._data())
    d.set(width="90 mm")
    check("line follows corners", math.dist(s.points[line["p0"]], (-45, -25)) < 1e-5 and
          math.dist(s.points[line["p1"]], (45, 15)) < 1e-5, s.points)

    d, s = wall("Slide to corner")
    begin(s)
    tool("point")
    click(-39.8, 6)
    slider = next(iter(s._data()["points"]))
    tool("select")
    drag((-40, 6), (-39.7, 24.7))
    finish()
    check("edge point locks at corner", s.status()["fully_constrained"] and
          math.dist(s.points[slider], (-40, 25)) < 1e-5, (s.status(), s._data()))

    d, s = wall("Vertex dimension")
    p = s.point((-14, 8))
    begin(s)
    tool("dimension")
    click(-14, 8)
    click(-39.6, 24.8)
    preview = state()["dimension_preview"]
    check("point to corner dimension", preview and preview["type"] == "distance" and
          any("_v" in ref for ref in preview["refs"]), preview)
    click(-25, 34)
    cc.app.type("24")
    cc.app.key("Return")
    cc.app.wait(250)
    finish()
    check("dimension linked to vertex", len(projections(s)) == 1 and "vertices" in projections(s)[0] and
          abs(s.points[p][0] + 16) < 1e-5, s._data())

    d = cc.Design("Circular face")
    d.cylinder("Disk", diameter=60, height=10)
    s = d.sketch("On disk", d.faces().normal("+Z").max("Z").first)
    begin(s)
    tool("point")
    move(29.7, 0.2)
    check("no vertex at circle seam", state()["support_vertices"] == 0 and state()["snap"]["label"] == "Edge",
          state()["snap"])
    finish()

    d, s = wall("Round corner")
    circle = s.circle((24, 9), r=4)
    arc = s.arc((-15, 12), (-10, 12), (-20, 12))
    begin(s)
    check("five available edges", state()["support_edges"] == 5, state())
    fillet = (30 + 10 / math.sqrt(2), 15 + 10 / math.sqrt(2))
    tool("concentric")
    click(*fillet)
    check("pick the fillet first", len(state()["picked_ids"]) == 1, state())
    cc.app.key("Escape")
    cc.app.wait(100)
    check("cancel leaves no projection", not projections(s), projections(s))

    tool("concentric")
    click(28, 9)
    check("circle picked", state()["picked_ids"] == [str(circle)], state())
    move(*fillet)
    hover = state()["hover_id"]
    check("fillet highlights", hover.startswith("__support_"), hover)
    cc.app.screenshot(str(shots / "fillet-hover.png"))
    click(*fillet)
    check("circle concentric to linked arc", support(s, "concentric", circle) and
          math.dist(s.points[circle.center], (30, 15)) < 1e-5, s._data())
    check("just the used edge", len(projections(s)) == 1, projections(s))
    tool("tangent")
    click(-15, 17)
    move(-15, 25)
    check("straight edge highlights", state()["hover_id"].startswith("__support_"), state())
    cc.app.screenshot(str(shots / "tangent-hover.png"))
    click(-15, 25)
    finish()
    check("arc tangent to linked line", bool(support(s, "tangent", arc)), s._data())
    center = s.points[arc.center]
    check("tangent geometry", abs(center[1] + math.dist(center, s.points[arc.start]) - 25) < 1e-5, s.points)
    check("two linked edges", len(projections(s)) == 2, projections(s))
    check("references add no profiles", len(s.profiles()) == 1 and s.status()["solved"], s.profiles())
    d.set(R="14 mm")
    check("circle follows changed fillet", math.dist(s.points[circle.center], (26, 11)) < 1e-5, s.points)

    d, s = wall("Preselection")
    circle = s.circle((14, 8), r=4)
    line = s.line((-21, -9), (-7, -5))
    begin(s)
    click(18, 8)
    tool("concentric")
    check("preselection retained", state()["picked_ids"] == [str(circle)], state())
    click(*fillet)
    check("preselected circle constrained", bool(support(s, "concentric", circle)), s._data())
    tool("parallel")
    click(0, -25)
    click(-14, -7)
    finish()
    check("body first then sketch line", support(s, "parallel", line) and
          abs(s.points[line.p0][1] - s.points[line.p1][1]) < 1e-5, s._data())
    d.undo()
    check("undo removes relation and edge together", len(projections(s)) == 1 and not support(s, "parallel", line), s._data())
    d.redo()
    check("redo restores relation", len(projections(s)) == 2 and support(s, "parallel", line), s._data())

    d, s = wall("Distance to edge")
    p = s.point((10, 5))
    begin(s)
    tool("dimension")
    click(10, 5)
    click(10, -20)
    check("missed second target keeps first point", state()["picked_ids"] == [str(p)], state())
    click(10, -25)
    st = state()
    check("dimension to edge previews", st["dimension_preview"] and
          st["dimension_preview"]["type"] == "distance", st)
    click(19, -10)
    cc.app.type("27")
    cc.app.key("Return")
    cc.app.wait(280)
    finish()
    check("distance to face edge drives point", len(projections(s)) == 1 and abs(s.points[p][1]-2) < 1e-5, s._data())

    d = cc.Design("Pick tolerance")
    s = d.sketch("Picks", "XY")
    a = s.line((-36, 12), (36, 12))
    b = s.line((-36, -12), (36, -12))
    s.point((-50, -35))
    s.point((50, 35))
    begin(s)
    tool("dimension")
    x, y = move(0, 12, 0)
    cc.app.mouse("press", x, y)
    cc.app.mouse("drag", x+4, y+6)
    cc.app.mouse("release", x+5, y+10)
    cc.app.wait(80)
    check("press survives drift", state()["picked_ids"] == [str(a)], state())
    click(0, -12, 0)
    st = state()
    check("second pick immediately previews", st["dimension_preview"] and
          st["dimension_preview"]["refs"] == [str(a), str(b)], st)
    click(20, 12, 0)
    cc.app.key("Return")
    cc.app.wait(240)
    check("third click on geometry places dimension", len(s.dimensions) == 1, s._data())
    finish()
    d = cc.Design("Line order")
    s = d.sketch("Overlap", "XY")
    base = s.line((-22, 0), (22, 0))
    covering = s.line((-45, 15), (45, 15))
    s.point((50, 35))
    s.point((-50, -35))
    s.distance(base, driven=True)
    dim = s._data()["dimensions"][-1]
    s._edit("Place", patch={dim["id"]: {"at": [0, 15], "off": None}})
    begin(s)
    move(-33, 15, 0)
    shot = shots / "overlap.png"
    cc.app.screenshot(str(shot))
    w, h = cc.app.view_size()

    def colors(x):
        u, v = cc.app.project((x, 15, 0))
        return [cc.app.image_pixel(str(shot), u/w, (v+i)/h) for i in (-1, 0, 1)]

    clear, overlap = colors(31), colors(14)
    print("STROKE", clear, overlap, flush=True)
    check("sketch stroke in front of dimension", max(abs(a-b) for row, other in zip(clear, overlap)
          for a, b in zip(row, other)) < 5, (clear, overlap))
    tool("dimension")
    click(0, 15, 0)
    check("click through overlapping dimension value", state()["picked_ids"] == [str(covering)], state())
    cc.app.key("Escape")
    tool("select")
    click(13, 15, 0)
    tool("dimension")
    check("dimension honors preselection", state()["picked_ids"] == [str(covering)], state())
    finish()

    d, s = wall("Edge reuse")
    c1 = s.circle((18, 12), r=3)
    c2 = s.circle((5, 6), r=5)
    begin(s)
    tool("concentric")
    click(*fillet)
    click(21, 12)
    check("body arc picked before circle", bool(support(s, "concentric", c1)), s._data())
    click(10, 6)
    click(*fillet)
    finish()
    check("two relations reuse one edge", len(projections(s)) == 1 and support(s, "concentric", c2), s._data())
    file = str(shots / "linked-edges.ccd")
    d.save(file)
    again = cc.open(file, show=False)
    again.set(R="12 mm")
    reopened = cc.Sketch(again, s.id)
    check("saved references follow changed body", all(math.dist(reopened.points[c.center], (28, 13)) < 1e-5
                                                      for c in (c1, c2)), reopened.points)

    d, s = wall("Round tangent")
    a = s.arc((42, 27), (37, 27), (42, 22))
    begin(s)
    tool("tangent")
    click(42 - 5/math.sqrt(2), 27 - 5/math.sqrt(2))
    click(*fillet)
    finish()
    check("arc tangent to fillet", support(s, "tangent", a) and s.status()["solved"], s._data())

except Exception:
    traceback.print_exc()
    checks["completed"] = False

print("RESULT", json.dumps({"ok": all(checks.values()), "checks": len(checks),
                            "failed": [k for k,v in checks.items() if not v]}))
cc.app.quit()

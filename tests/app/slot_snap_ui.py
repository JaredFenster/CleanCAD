"""Slot placements keep the relationships shown at each click."""
import json
import math
import traceback

import cleancad as cc


checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, bool(ok), "" if ok else str(detail)[:850], flush=True)


def start(name):
    d = cc.Design(name)
    s = d.sketch("Slot", "XY")
    s.point((-50, -36))
    s.point((50, 36))
    return d, s


def draw(s, tool, *picks, label=None):
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.wait(420)
    cc.app.sketch_tool(tool)
    for p in picks:
        xy = cc.app.project(p if len(p) == 3 else (*p, 0))
        cc.app.mouse("move", *xy)
        cc.app.wait(50)
        print("SNAP", p, cc.app.ui_state()["sketch_editor"]["snap"], flush=True)
        cc.app.mouse("click", *xy)
        cc.app.wait(140)
    cc.app.key("Escape")
    cc.app.finish_sketch()
    cc.app.wait(160)
    check((label or tool) + " solves", s.status()["solved"], s.status())


def relations(s, kind):
    return [k["refs"] for k in s._data().get("constraints", []) if k["type"] == kind]


def joined(s, a, b, kind="coincident"):
    return any(set(refs) == {str(a), str(b)} for refs in relations(s, kind))


def centers(s):
    return [c["center"] for c in s.curves if c["type"] == "arc"]


def axis(s):
    return next(c for c in reversed(s.curves) if c.get("construction"))


try:
    cc.app.projection("orthographic")
    d, s = start("Endpoints")
    left = s.line((-30, -20), (-30, 30))
    right = s.line((20, -18), (20, 18))
    width = s.point((4, 6))
    draw(s, "slot", (-30, 0), (20, 0), (4, 6))
    a = axis(s)
    check("axis start follows its edge", joined(s, a["p0"], left), s._data())
    check("axis end follows its midpoint", joined(s, a["p1"], right, "midpoint"), s._data())
    check("slot side through width target", any(joined(s, width, c["id"]) for c in s.curves if c["type"] == "line"))
    s.drag(right.p0, (26, -18))
    p = s.points
    check("midpoint follows after drag", math.dist(p[a["p1"]], [(x+y)/2 for x,y in zip(p[right.p0],p[right.p1])]) < 1e-5, p)

    d, s = start("Centered")
    center = s.line((-17, 4), (17, 4))
    circle = s.circle((25, 14), r=10)
    rim = s.point((30, 4))
    draw(s, "slot_center", (0, 4), (25, 4), (30, 4))
    a = axis(s)
    cap = next(c for c in s.curves if c["type"] == "arc" and c["center"] == a["p1"])
    check("center held at midpoint", any(joined(s, r[0],center,"midpoint") for r in relations(s,"midpoint") if a["id"] in r))
    check("end held to quadrant", joined(s,a["p1"],circle) and joined(s,a["p1"],circle.center,"vertical"), s._data())
    check("end cap through width point", joined(s,rim,cap["id"]) and abs(cap["radius"]-5)<1e-6, cap)

    d, s = start("Overall")
    p, q = s.point((-26, 8)), s.point((26, 8))
    draw(s, "slot_overall", (-26, 8), (26, 8), (2, 14))
    a = axis(s)
    for name, tip, center in [("left",p,a["p0"]), ("right",q,a["p1"])]:
        arc = next(c for c in s.curves if c["type"] == "arc" and c["center"] == center)
        check("overall "+name+" tip", joined(s,tip,a["id"]) and joined(s,tip,arc["id"]), s._data())
    d.undo()
    check("one undo removes the whole slot", not s.curves and p in s.points and q in s.points, s.curves)
    d.redo()
    check("redo restores tip snaps", joined(s,p,a["id"]) and joined(s,q,a["id"]))

    d, s = start("Arc by center")
    c = s.point((4, 3))
    p = s.point((24, 3))
    target = s.line((-6, 9), (-6, 33))
    width = s.point((4, 28))
    draw(s, "slot_arc_center", (4, 3), (24, 3), (-6, 20.7), (4, 28))
    a = axis(s)
    check("center and start attached", joined(s,c,a["center"]) and joined(s,p,a["start"]), s._data())
    check("sweep lands on segment at the original radius", joined(s,target,a["end"]) and
          abs(s.points[a["end"]][0] + 6) < 1e-6 and abs(a["radius"] - 20) < 1e-6, s._data())
    check("outer arc through width point", any(joined(s,width,k["id"]) for k in s.curves if k["type"] == "arc" and k["radius"] > 24.9))

    d, s = start("Arc endpoint")
    end = s.point((0, 20.35))
    draw(s, "slot_arc_center", (0, 0), (20, 0), (0, 20.35), (17, 17), label="free arc start")
    a = axis(s)
    check("free radius reaches endpoint", a["center"] == "O" and joined(s,end,a["end"]) and
          abs(a["radius"] - 20.35) < 1e-6, s._data())

    d, s = start("Crossing")
    row = s.line((-38, 9), (6, 9), construction=True)
    col = s.line((-26, -15), (-26, 21), construction=True)
    draw(s, "slot", (-26, 9), (15, 9), (2, 15), label="intersection")
    a = axis(s)
    check("crossing holds both references", joined(s,a["p0"],row) and joined(s,a["p0"],col), s._data())

    d, s = start("Three point arc")
    p, q, m = s.point((-20, 0)), s.point((20, 0)), s.point((0, 20))
    draw(s, "slot_arc3", (-20, 0), (20, 0), (0, 20), (0, 15))
    a = axis(s)
    check("clockwise arc endpoints", joined(s,p,a["end"]) and joined(s,q,a["start"]), s._data())
    check("middle point on path arc", joined(s,m,a["id"]), s._data())
    check("five complete arcs", len(centers(s)) == 5 and len(s.profiles()) == 1, s.profiles())

    d, s = start("Tangent end")
    p, q = s.point((-18, 5)), s.point((18, 5))
    stop = s.line((23, -30), (23, 15), construction=True)
    draw(s, "slot", (-18, 5), (18, 5), (23, 5.35), label="near tangent")
    a = axis(s)
    cap = next(c for c in s.curves if c["type"] == "arc" and c["center"] == a["p1"])
    check("cap tangent to vertical line", joined(s, cap["id"], stop, "tangent"), s._data())

    d, s = start("Reuse a slot")
    s.slot((-20, 0), (20, 0), width=8)
    a = axis(s)
    cap = next(c for c in s.curves if c["type"] == "arc" and c["center"] == a["p1"])
    draw(s, "line", (24, 0), (24, 24))
    line = s.curves[-1]
    check("line starts at right cap quadrant", joined(s, line["p0"], cap["id"]) and
          joined(s, line["p0"], a["p1"], "horizontal"), s._data())
    draw(s, "circle", (-20, 0), (-20, 10))
    check("circle uses slot center", s.curves[-1]["center"] == a["p0"] or
          joined(s, s.curves[-1]["center"], a["p0"]), s._data())

    for grab, x in [("center", 20), ("cap", 24), ("tangent", 24), ("on point", 24), ("on circle", 24)]:
        d, s = start("Drag " + grab)
        rim = grab in ("tangent", "on point", "on circle")
        tx = 31 if rim else 27
        if grab == "on point":
            target = s.point((tx, 0))
        elif grab == "on circle":
            target = s.circle((tx+5, 0), r=5)
        else:
            target = s.line((tx, -18), (tx, 34))
        s.slot((-20, 0), (20, 0), width=8)
        a = axis(s)
        cap = next(c for c in s.curves if c["type"] == "arc" and c["center"] == a["p1"])
        cc.app.view("top")
        cc.app.fit()
        cc.app.edit_sketch(s)
        cc.app.wait(420)
        xy = cc.app.project((x, 0, 0))
        cc.app.mouse("move", *xy)
        cc.app.mouse("press", *xy)
        dest = cc.app.project((x+6.65, 0, 0))
        cc.app.mouse("drag", *dest)
        cc.app.wait(130)
        preview = cc.app.ui_state()["sketch_editor"].get("drag_points", {})
        cc.app.mouse("release", *dest)
        cc.app.wait(220)
        cc.app.finish_sketch()
        cc.app.wait(140)
        item = cap["id"] if rim else a["p1"]
        kind = "tangent" if grab in ("tangent", "on circle") else "coincident"
        check("drag "+grab+" joins target", joined(s, item, target, kind) and
              abs(s.points[a["p1"]][0]-27) < 1e-5, (preview, s._data()))
        check("drag "+grab+" holds after release", bool(preview) and
              all(math.dist(s.points[k], v) < 1e-5 for k,v in preview.items() if k in s.points), (preview, s.points))

    d = cc.Design("Face reference")
    d.param("width", "60 mm")
    d.box("Block", "width", 40, 10)
    s = d.sketch("On face", d.faces().normal("+Z").max("Z").first)
    draw(s, "slot", (-30, 7, 10), (30, 7, 10), (10, 12, 10), label="on face")
    a = axis(s)
    check("only two support references", len(s._data().get("projections", [])) == 2, s._data())
    d.set(width="72 mm")
    check("slot follows resized face", abs(s.points[a["p1"]][0]-36) < 1e-5 and abs(s.points[a["p0"]][0]+36) < 1e-5, s.points)
    d = cc.Design("Circular face")
    d.cylinder("Drum", diameter=60, height=10)
    s = d.sketch("On drum", d.faces().normal("+Z").max("Z").first)
    x = (30**2 - 20**2 + 15**2) / 30
    y = math.sqrt(30**2 - x**2)
    draw(s, "slot_arc_center", (15, 0, 10), (15, 20, 10), (x+.15, y-.12, 10), (19, 15, 10),
         label="round support")
    a = axis(s)
    check("sweep touches true circular face edge", len(s._data().get("projections", [])) == 1 and
          min(abs(math.hypot(*s.points[a[k]]) - 30) for k in ("start", "end")) < 1e-5 and
          abs(a["radius"] - 20) < 1e-4, s._data())
except Exception:
    traceback.print_exc()
    checks["completed"] = False
print("RESULT", json.dumps({"ok": all(checks.values()), "checks": len(checks), "failed": [k for k,v in checks.items() if not v]}))
cc.app.quit()

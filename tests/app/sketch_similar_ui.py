"""Sketch fillet recommendations follow the perimeter of a native center rectangle."""
import json
import math
import os
import tempfile
import traceback

import cleancad as cc


checks = {}


def click(xy):
    x, y = cc.app.project((*xy, 0))
    cc.app.mouse("move", x, y)
    cc.app.wait(45)
    cc.app.mouse("click", x, y)
    cc.app.wait(90)


def preview():
    return cc.app.ui_state()["sketch_editor"].get("fillet_preview", {})


def key(name):
    cc.app.key(name)
    cc.app.wait(90)


try:
    d = cc.Design("Similar corners")
    s = d.sketch("Outline", "XY")
    # Another profile with a concave right angle and a short construction line at an outer corner.
    other = s.polyline((32, -29), (48, -29), (48, 5), (40, 5), (40, 27), (32, 27), closed=True)
    guide = s.line(other[0].p0, (30, -31), construction=True)
    s.point((-48, 29))
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.command("snap_to_grid")
    cc.app.wait(450)
    cc.app.sketch_tool("center_rectangle")
    click((0, 0))
    click((25, 15))
    cc.app.sketch_tool("select")
    sides = [c for c in s.curves if c["type"] == "line" and not c.get("construction")][-4:]
    diagonal, = [c for c in s.curves if c.get("construction") and c["id"] != guide]
    corners = [c["p0"] for c in sides]
    points = s.points
    checks["native diagonal"] = {diagonal["p0"], diagonal["p1"]} == {corners[0], corners[2]}
    cc.app.sketch_tool("fillet")
    click(points[other[0].p0])
    checks["short guide does not shrink the suggested radius"] = preview().get("radius") == 2.5
    checks["inside corner excluded"] = set(preview().get("similar", [])) == {
        other[i].p0 for i in (1, 2, 4, 5)}
    key("Escape")
    for i, corner in enumerate(corners):
        cc.app.sketch_tool("fillet")
        click(points[corner])
        p = preview()
        checks[f"corner {i} offers only the other three"] = (
            p.get("point") == corner and set(p.get("similar", [])) == set(corners) - {corner})
        if i == 0:
            cc.app.screenshot(os.path.join(os.environ.get("CLEANCAD_SHOTS", tempfile.gettempdir()), "similar.png"))
            key("Tab")
            checks["Tab selects three"] = set(preview().get("selected", [])) == set(corners) - {corner}
            key("Tab")
            checks["Tab again clears the extra corners"] = preview().get("selected") == []
        key("Escape")

    # The two-side selection path should give the same suggestions at a diagonal endpoint.
    cc.app.sketch_tool("fillet")
    for side in (sides[0], sides[-1]):
        a, b = points[side["p0"]], points[side["p1"]]
        click(((a[0] + b[0]) / 2, (a[1] + b[1]) / 2))
    checks["two picked sides"] = set(preview().get("similar", [])) == set(corners[1:])
    cc.app.type("2")
    key("Tab")
    key("Return")
    cc.app.wait(200)
    arcs = [c for c in s.curves if c["type"] == "arc"]
    radii = [v for v in s.dimensions if v["type"] == "radius"]
    checks["four fillets with one radius"] = len(arcs) == 4 and len(radii) == 1 and not d.errors
    checks["diagonal still centered"] = (
        diagonal in s.curves and
        any(c["type"] == "midpoint" and diagonal["id"] in c["refs"] for c in s._data()["constraints"]) and
        all(math.dist(points[p], s.points[p]) < 1e-5 for p in (diagonal["p0"], diagonal["p1"])))
    if radii:
        d.set(**{radii[0]["param"]: "3 mm"})
        pts = s.points
        checks["editing the shared radius changes all four"] = len(arcs) == 4 and all(
            abs(math.dist(pts[c["start"]], pts[c["center"]]) - 3) < 1e-5 for c in arcs)
except Exception:
    traceback.print_exc()
    checks["completed"] = False

print("RESULT " + json.dumps({"ok": all(checks.values()), "checks": checks}), flush=True)
cc.app.quit()

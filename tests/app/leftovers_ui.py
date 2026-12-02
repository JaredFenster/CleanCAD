"""Named views, timeline groups, no history, arrows on a moved occurrence, in the window. cleancad --no-recover --size 1400x900 --python <this>"""
import json
import math
import os
import tempfile
import traceback

import cleancad as cc

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), str(detail)))
    if not ok:
        print("FAILED", name, detail, flush=True)


def main():
    d = cc.Design("views")
    s = d.sketch("sk", "XY")
    s.rect_center((0, 0), 60, 40)
    d.extrude("E", s, 10)
    d.fillet("F", d.edges().parallel("Z"), "3 mm")
    d.chamfer("C", d.edges().max("Z"), "1 mm")
    cc.app.wait(300)

    # A named view: saved where the camera is, and back there.
    cc.app.view("top")
    cc.app.wait(100)
    at_top = cc.app.project((30, 20, 10))
    cc.app.save_view("Looking down")
    check("it's in the design", d.named_views[0]["name"] == "Looking down", d.named_views)
    cc.app.view("home")
    cc.app.wait(100)
    check("the camera moved", cc.app.project((30, 20, 10)) != at_top)
    cc.app.view("Looking down")
    cc.app.wait(100)
    now = cc.app.project((30, 20, 10))
    check("and back", math.dist(now, at_top) < 2, (now, at_top))

    # Timeline groups: four cells, two made one when collapsed.
    def cell_x(i):
        return 20 + 30 * i

    cc.app.mouse("click", cell_x(2), 18, widget="timeline")
    cc.app.mouse("click", cell_x(3), 18, modifiers="shift", widget="timeline")
    cc.app.wait(60)
    g = d.timeline_group("Finish", ["F", "C"])
    cc.app.wait(150)
    check("a group changes no feature", [t[2] for t in d.timeline()] == ["ok"] * 4, d.timeline())
    d.collapse_group(g)
    cc.app.wait(150)
    # The sketch at 0, the extrude at 1, the group at 2, and nothing at 3 now.
    cc.app.mouse("double", cell_x(2), 18, widget="timeline")
    cc.app.wait(200)
    check("double-clicking it opens it", d.timeline_groups[0]["collapsed"] is False, d.timeline_groups)
    check("no dialog came up for it", not cc.app.visible_widget("command:panel"))
    d.collapse_group(g)
    cc.app.wait(100)
    d.ungroup(g)
    cc.app.wait(100)
    check("ungrouped", d.timeline_groups == [])

    # Do Not Capture Design History.
    volume = d.bodies[0]["volume"]
    cc.app.command("do_not_capture_design_history")
    cc.app.wait(300)
    check("flattened", [t[1] for t in d.timeline()] == ["base_feature"], d.timeline())
    check("the same body", abs(d.bodies[0]["volume"] - volume) < 1e-6 * volume)
    d.undo()
    cc.app.wait(200)
    check("undo brings it back", len(d.timeline()) == 4, d.timeline())

    # Import from Fusion, from an export already in a folder.
    folder = tempfile.mkdtemp()
    x, y = 30, 20
    export = {"format": "cleancad-fusion-export", "version": 1, "name": "FromFusion", "units": "mm", "parameters": [], "occurrences": [],
              "final": {"bodies": [{"name": "Body1", "volume": 60 * 40 * 7, "area": 0, "component": "FromFusion"}]},
              "timeline": [{"index": 0, "name": "Sketch1", "type": "sketch", "fusion_type": "Sketch", "sketch": {
                  "frame": {"origin": [0, 0, 0], "x": [1, 0, 0], "y": [0, 1, 0], "normal": [0, 0, 1]},
                  "points": {"p1": {"at": [-x, -y]}, "p2": {"at": [x, -y]}, "p3": {"at": [x, y]}, "p4": {"at": [-x, y]}},
                  "curves": [{"id": "c1", "type": "line", "p0": "p1", "p1": "p2"}, {"id": "c2", "type": "line", "p0": "p2", "p1": "p3"},
                             {"id": "c3", "type": "line", "p0": "p3", "p1": "p4"}, {"id": "c4", "type": "line", "p0": "p4", "p1": "p1"}],
                  "loose": [], "texts": [], "dropped": [], "constraints": [], "dimensions": []}},
                  {"index": 1, "name": "Extrude1", "type": "extrude", "fusion_type": "ExtrudeFeature", "data": {
                      "profiles": [{"sketch": "Sketch1", "area": 2400, "centroid": [0, 0]}], "op": "new", "direction": "one",
                      "side1": {"kind": "distance", "value": 7.0, "param": "d1", "expression": "7 mm", "unit": "mm"}}}]}
    with open(os.path.join(folder, "export.json"), "w", encoding="utf-8") as f:
        json.dump(export, f)
    cc.app.next_folder(folder)
    cc.app.command("import_from_fusion")
    cc.app.wait(400)
    brought = cc.app.design()
    check("it's the design in the window", brought._definition()["name"] == "FromFusion", brought._definition()["name"])
    check("rebuilt", abs(brought.bodies[0]["volume"] - 60 * 40 * 7) < 1e-3, brought.bodies)
    # An empty folder, with no add-in running: said, and nothing breaks.
    before = cc.app.design()._definition()["uuid"]
    os.environ["APPDATA"] = tempfile.mkdtemp()
    cc.app.next_folder(tempfile.mkdtemp())
    cc.app.command("import_from_fusion")
    cc.app.wait(200)
    check("no add-in: nothing happens but a message", cc.app.design()._definition()["uuid"] == before)

    # An arrow on a moved occurrence is where the sketch is shown.
    a = cc.Design("assy")
    q = a.component("Moved", transform=(200, 30, 0))
    base = a.sketch("base", "XY")
    base.rect_center((0, 0), 80, 80)
    a.extrude("Plate", base, 5)
    k = a.sketch("sk", "XY")
    k.rect_center((0, 0), 40, 40)
    cc.app.show("sk")
    cc.app.wait(300)
    cc.app.view("top")
    cc.app.wait(200)
    cc.app.command("extrude")
    cc.app.wait(200)
    x, y = cc.app.project((200, 30, 0))
    print("target", x, y, cc.app.view_size(), flush=True)
    cc.app.mouse("move", x, y)
    cc.app.wait(50)
    cc.app.mouse("click", x, y)
    cc.app.wait(400)
    arrow = cc.app.arrow("command:value_box")
    print("arrow", arrow, (x, y), flush=True)
    check("an arrow", arrow is not None and len(arrow) >= 2, arrow)
    if arrow:
        pts = arrow if isinstance(arrow[0], (int, float)) is False else [arrow[:2], arrow[2:4]]
        nearest = min(math.dist(p, (x, y)) for p in pts)
        check("at the moved sketch, not at its component's origin", nearest < 140, (arrow, (x, y)))
        ox, oy = cc.app.project((0, 0, 0))
        check("not back at the world's origin", min(math.dist(p, (ox, oy)) for p in pts) > nearest, (arrow, (ox, oy)))
    cc.app.key("Escape")
    cc.app.wait(100)


try:
    main()
except Exception:
    traceback.print_exc()
    check("ran through", False, traceback.format_exc()[-500:])
ok = all(r[1] for r in results)
print("RESULT", json.dumps({"passed": sum(1 for r in results if r[1]), "total": len(results), "ok": ok}), flush=True)
cc.app.quit()

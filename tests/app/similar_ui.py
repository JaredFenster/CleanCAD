"""Select Similar: the right edges (convex apart from concave), and at once on a body with hundreds of edges (it ran a
point-in-solid test on every edge: seconds, the window frozen).

    cleancad --no-recover --size 1400x900 --python tests/app/similar_ui.py

Prints RESULT {..., "ok": true|false}."""
import json
import time

import cleancad as cc

checks = {}


def picks():
    # The edges field's box head: "<n> edges" or the like; count the rows' x buttons instead (one a pick), its compact
    # field's picks folded out first.
    if cc.app.visible_widget("command:edges_faces:list") and not cc.app.visible_widget("command:edges_faces:rows"):
        cc.app.mouse("click", 5, 5, widget="command:edges_faces:list")
        cc.app.wait(100)
    n = 0
    while cc.app.visible_widget("command:remove_edges_%d" % n):
        n += 1
    return n


def similar_from(d, edge):
    cc.app.select([{"body": d.bodies[0]["id"], "kind": "edge", "index": edge, "topo": edge}])
    cc.app.command("fillet")
    cc.app.wait(300)
    t = time.perf_counter()
    cc.app.key("Tab")
    dt = time.perf_counter() - t
    cc.app.wait(100)
    n = picks()
    cc.app.key("Escape")
    cc.app.wait(150)
    return n, dt


try:
    # An L block: six edges along Z, all 30 long and square, five convex and one concave (the inside corner).
    d = cc.Design("similar")
    s = d.sketch("s", "XY")
    s.polyline((0, 0), (40, 0), (40, 10), (10, 10), (10, 30), (0, 30), closed=True)
    d.extrude("L", s, 30)
    cc.app.view("iso")
    cc.app.fit()
    cc.app.wait(200)
    edges = d.topology("Body1")["edges"]
    along_z = [e for e in edges if e["type"] == "line" and abs(abs(e["dir"][2]) - 1) < 1e-9]
    inside = [e for e in along_z if abs(e["c"][0] - 10) < 1e-6 and abs(e["c"][1] - 10) < 1e-6][0]
    outside = [e for e in along_z if abs(e["c"][0]) < 1e-6 and abs(e["c"][1]) < 1e-6][0]
    n, _ = similar_from(d, outside["topo"])
    # (Every convex square edge 30 long: the other four along Z and four of the outline's, top and bottom; the concave
    # corner, the tenth, left out.)
    checks["a convex edge: the eight other convex ones like it, not the concave one"] = n == 9
    print("convex picks", n)
    n, _ = similar_from(d, inside["topo"])
    checks["the concave edge: none like it"] = n == 1
    print("concave picks", n)
    # A plate with a grid of holes: hundreds of edges, at once.
    p = cc.Design("many")
    s = p.sketch("s", "XY")
    s.rect_center((0, 0), 200, 200)
    for i in range(8):
        for j in range(8):
            s.circle((-84 + 24 * i, -84 + 24 * j), d="6 mm")
    p.extrude("Plate", s, 5)
    cc.app.wait(300)
    count = p.bodies[0]["edges"]
    rim = [e for e in p.topology("Body1")["edges"] if e["type"] == "circle" and e["c"][2] > 4.9][0]
    n, dt = similar_from(p, rim["topo"])
    print("many edges", count, "picks", n, "seconds", round(dt, 3))
    checks["a hole's rim: all 128 rims (top and bottom are alike)"] = n == 128
    checks["at once on %d edges (%.3f s)" % (count, dt)] = dt < 0.25
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT", json.dumps({"checks": checks, "ok": all(checks.values())}))
cc.app.quit()

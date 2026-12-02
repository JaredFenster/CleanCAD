"""Mirror Component in the window (Fusion's assembly Mirror): an inserted part's occurrence mirrored across a plane, from the
browser's right-click ("Mirror Component...") and ASSEMBLE > Insert's menu ("mirror_component"), the plane asked
("mirror:yz" / "mirror:xz" / "mirror:xy", or "mirror:selected" for a construction plane selected in the view;
cc.app.next_answer). Each a component of its own, placed where the mirror puts it; mirrored again, the plain part.
cleancad --no-recover --size 1400x900 --python <this>
"""
import json
import math
import os
import tempfile
import traceback

import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if ok or detail is None else ascii(detail)[:500], flush=True)


def wait_for(fn, ms=15000):
    for _ in range(ms // 100):
        try:
            if fn():
                return True
        except Exception:
            pass
        cc.app.wait(100)
    return False


def bracket(path):
    d = cc.Design("bracket", show=False)
    s = d.sketch("sk", "XY")
    s.polyline((0, 0), (60, 0), (60, 15), (20, 15), (20, 40), (0, 40), closed=True)
    s.circle((8, 30), d=5)
    d.extrude("Plate", s, 6)
    d.bodies
    d.save(path)


def body_at(a, path):
    occ = [o for o in a.occurrences if o["path"] == path][0]
    return [b for b in a.bodies if b["owner"] == occ["component"]][0]["id"] + "@" + path


def run():
    folder = tempfile.mkdtemp()
    path = os.path.join(folder, "bracket.ccd")
    bracket(path)
    a = cc.Design("asm", kind="assembly")
    cc.app.wait(300)
    q = a.insert_design(path, transform={"x": 30, "y": 5, "rz": 20})
    cc.app.wait(500)
    c, s = math.cos(math.radians(20)), math.sin(math.radians(20))
    world = lambda p: (30 + c * p[0] - s * p[1], 5 + s * p[0] + c * p[1], p[2])
    inside_pts, hole = [(40, 7, 3), (10, 35, 3), (55, 10, 1)], (8, 30, 3)

    def mirrored_ok(path_, mirror):
        b = body_at(a, path_)
        return all(a.inside(b, mirror(world(p))) for p in inside_pts) and not a.inside(b, mirror(world(hole)))

    # ---- The browser's right-click, across XZ.
    before = len(a.occurrences)
    cc.app.next_answer("XZ")
    offered = cc.app.context_menu("browser:tree", row="occurrence:" + q, entry="Mirror Component...")
    check("the occurrence's menu offers Mirror Component...", "Mirror Component..." in json.dumps(offered), offered)
    check("a new occurrence comes in", wait_for(lambda: len(a.occurrences) == before + 1), a.occurrences)
    m1 = a.occurrences[-1]
    comps = {x["id"]: x["name"] for x in a.components}
    check("a component of its own, named for its mirror", comps.get(m1["component"]) == "bracket (Mirror)", comps)
    check("placed where the mirror across XZ puts it", mirrored_ok(m1["path"], lambda p: (p[0], -p[1], p[2])))

    # ---- ASSEMBLE's menu, on the selected component, across YZ.
    cc.app.select([{"kind": "body", "body": [b for b in a.bodies if b["owner"] == q.component][0]["id"], "occurrence": q}])
    cc.app.wait(200)
    cc.app.next_answer("YZ")
    cc.app.command("mirror_component")
    check("from the menu, another", wait_for(lambda: len(a.occurrences) == before + 2), len(a.occurrences))
    m2 = a.occurrences[-1]
    check("the mirrored component placed again, not a new one", m2["component"] == m1["component"])
    check("placed where the mirror across YZ puts it", mirrored_ok(m2["path"], lambda p: (-p[0], p[1], p[2])))

    # ---- A construction plane selected in the view: x = 80.
    a.plane("Mid", base="YZ", offset=80)
    cc.app.wait(500)
    pid = [f for f in a._definition()["features"] if f["name"] == "Mid"][0]["id"]
    cc.app.select([{"kind": "body", "body": [b for b in a.bodies if b["owner"] == q.component][0]["id"], "occurrence": q},
                   {"kind": "reference", "id": "plane:" + pid}])
    cc.app.wait(200)
    cc.app.next_answer("selected")
    cc.app.command("mirror_component")
    check("across the selected plane, another", wait_for(lambda: len(a.occurrences) == before + 3), len(a.occurrences))
    m3 = a.occurrences[-1]
    check("placed where the mirror across x = 80 puts it", mirrored_ok(m3["path"], lambda p: (160 - p[0], p[1], p[2])))

    # ---- Mirrored again across the same plane: the plain part, where it started.
    cc.app.next_answer("XZ")
    cc.app.context_menu("browser:tree", row="occurrence:" + m1["path"], entry="Mirror Component...")
    check("mirroring the mirror comes in", wait_for(lambda: len(a.occurrences) == before + 4), len(a.occurrences))
    back = a.occurrences[-1]
    check("the plain part, one more occurrence of it", back["component"] == q.component)
    w0 = [o for o in a.occurrences if o["path"] == q][0]["transform"]
    check("where the original stands", all(abs(x - y) < 1e-9 for x, y in zip(back["transform"], w0)), (back["transform"], w0))

    # ---- Cancelled at the plane: nothing; nothing selected: said.
    cc.app.next_answer("cancel")
    cc.app.context_menu("browser:tree", row="occurrence:" + q, entry="Mirror Component...")
    cc.app.wait(1000)
    check("cancelled, nothing comes in", len(a.occurrences) == before + 4)
    cc.app.select([])
    cc.app.command("mirror_component")
    cc.app.wait(300)
    check("nothing selected: the status line says what to select", "select a component" in (cc.app.widget_text("prompt:text") or ""),
          cc.app.widget_text("prompt:text"))
    check("nothing red", not a.errors, a.errors)


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

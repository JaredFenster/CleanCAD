"""Reference sketches: drawn in an assembly (Assemble > Reference Sketch), taken into a part where they stand relative to it
(Insert > Insert Sketch from Assembly), their lines fixed and not deletable there, the part's own drawn beside them, and
linked, never flagged out of date: Update All leaves it, the Reference Manager's Update (its row chosen) brings it to the
assembly's sketch as it is now.

    cleancad --no-recover --size 1400x900 --python tests/app/assembly_sketch_ui.py

Prints RESULT {..., "ok": true|false}."""
import json, os, shutil, tempfile, traceback

import cleancad as cc

out = {}
checks = {}
SHOTS = os.environ.get("CLEANCAD_SHOTS", tempfile.gettempdir())
D = tempfile.mkdtemp(prefix="ccasmsk")


def click(p):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(150)


def features(design):
    return json.loads(design._doc.definition_json())["features"]


try:
    plate = cc.Design("Plate", show=False)
    s = plate.sketch("sk", "XY")
    s.rect_center((0, 0), 40, 20)
    plate.extrude("E", s, 5)
    plate_path = os.path.join(D, "Plate.ccd")
    plate.save(plate_path)

    # 1. The assembly: the plate placed, and a reference sketch drawn on XY as a user would.
    asm = cc.Design("Rig", kind="assembly")
    asm.insert_design(plate_path, transform={"x": 30, "y": 20, "rz": 90})
    cc.app.view("top")
    cc.app.fit()
    cc.app.wait(300)
    out["reference_sketch_enabled"] = [r for r in cc.app.command_specs() if r["id"] == "reference_sketch"][0].get("enabled")
    cc.app.command("snap_to_grid")   # (off: the clicks go where they're aimed)
    cc.app.command("reference_sketch")
    cc.app.wait(200)
    cc.app.view("top", zoom=0.5)   # (looking down: the other two planes edge on)
    cc.app.wait(300)
    click((6, 6, 0))   # inside the origin's XY plane, drawn while a plane is asked for
    cc.app.wait(1200)   # (the view turns to face the sketch)
    cc.app.view("top")
    cc.app.fit()
    cc.app.wait(300)
    out["sketching"] = cc.app.ui_state().get("sketch")
    cc.app.sketch_tool("line")
    click((20, 30, 0))
    click((40, 30, 0))
    cc.app.key("Escape")
    cc.app.wait(200)
    cc.app.finish_sketch()
    cc.app.wait(300)
    made = [f for f in features(asm) if f["type"] == "sketch"]
    out["asm_sketch"] = [(f["name"], f["data"].get("reference"), len(f["data"]["curves"])) for f in made]
    out["tab_after"] = cc.app.ui_state().get("ribbon_tab")
    out["asm_errors"] = asm.errors
    rig = os.path.join(D, "Rig.cca")
    asm.save(rig)

    # 2. The part: Insert Sketch from Assembly.
    p = cc.open(plate_path)
    cc.app.wait(300)
    cc.app.command("insert_sketch_from_assembly")
    cc.app.wait(300)
    out["listed"] = cc.app.widget_text("asmsketch:list")
    cc.app.mouse("click", 10, 10, widget="asmsketch:ok")
    cc.app.wait(500)
    taken = [f for f in features(p) if f["type"] == "sketch" and "from_assembly" in f["data"]]
    out["taken"] = [(f["name"], f["data"]["from_assembly"].get("assembly_name")) for f in taken]
    out["panel_closed"] = not cc.app.visible_widget("asmsketch:panel")
    sk = p.sketch_of(taken[0]["id"]) if taken else None
    pts = {k: v for k, v in sk.points.items() if k.startswith("asm.")} if sk else {}
    out["asm_points"] = pts
    # Its line, in the part's space: x' = y - 20, y' = -(x - 30): from (10, 10) to (10, -10).
    if sk:
        f = [x for x in features(p) if x["id"] == sk.id][0]["data"]["plane"]["frame"]
        o, xd, n = f["origin"], f["x"], f["normal"]
        yd = [n[1] * xd[2] - n[2] * xd[1], n[2] * xd[0] - n[0] * xd[2], n[0] * xd[1] - n[1] * xd[0]]
        out["placed"] = sorted([round(o[k] + v[0] * xd[k] + v[1] * yd[k], 4) + 0.0 for k in range(3)] for v in pts.values())
    # 3. Editing it: the assembly's line can't be deleted; a line of the part's own can be drawn.
    cc.app.edit_sketch(sk)
    cc.app.view("top")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.sketch_tool("select")
    world = lambda u, v: [round(o[k] + u * xd[k] + v * yd[k], 6) for k in range(3)]
    a_end = list(pts.values())[0]
    b_end = list(pts.values())[1]
    mid = world((a_end[0] + b_end[0]) / 2, (a_end[1] + b_end[1]) / 2)
    click(mid)
    cc.app.key("Delete")
    cc.app.wait(300)
    out["delete_status"] = cc.app.widget_text("prompt:text")
    out["still_there"] = len({k for k in p.sketch_of(sk.id).points if k.startswith("asm.")}) == 2
    cc.app.screenshot(os.path.join(SHOTS, "assembly_sketch_part.png"), -1)
    cc.app.finish_sketch()
    cc.app.wait(200)
    p.sketch_of(sk.id).line((0, 0), (5, 5))
    p.save(plate_path)

    # 4. The assembly's sketch changes: nothing flagged in the part, Update All leaves it, Update (its row) brings it.
    a2 = cc.open(rig, show=False)
    lay = a2.sketch_of(made[0]["name"])
    end = [k for k in lay.points if k not in ("O",)][0]
    lay.move(end, (20, 50))
    a2.save(rig)
    cc.app.command("reference_manager")
    cc.app.wait(300)
    out["manager"] = cc.app.widget_text("refs:list")
    cc.app.mouse("click", 5, 5, widget="refs:update_all")
    cc.app.wait(600)
    out["left_by_update_all"] = {k: v for k, v in p.sketch_of(sk.id).points.items() if k.startswith("asm.")} == pts
    cc.app.mouse("click", 5, 5, widget="refs:update")
    cc.app.wait(600)
    out["manager_after"] = cc.app.widget_text("refs:list")
    out["own_line_kept"] = len([k for k in p.sketch_of(sk.id).points if not k.startswith("asm.")]) >= 2
    out["moved"] = {k: v for k, v in p.sketch_of(sk.id).points.items() if k.startswith("asm.")} != pts
    cc.app.command("reference_manager")
except Exception:
    out["error"] = traceback.format_exc()
shutil.rmtree(D, ignore_errors=True)

print("OUT", json.dumps(out, default=str))
checks["no error"] = "error" not in out
checks["Reference Sketch offered in an assembly"] = out.get("reference_sketch_enabled") is not False
checks["sketch mode in the assembly"] = bool(out.get("sketching"))
checks["a reference sketch with the line"] = out.get("asm_sketch") and out["asm_sketch"][0][1] is True and out["asm_sketch"][0][2] == 1
checks["back on the Assemble tab"] = out.get("tab_after") in ("Assemble", "ASSEMBLE")
checks["the part's panel lists it"] = "in Rig" in str(out.get("listed"))
checks["taken in"] = out.get("taken") and out["taken"][0][1] == "Rig" and out.get("panel_closed")
placed = out.get("placed") or []
checks["where it stands relative to the part"] = len(placed) == 2 and all(abs(a[0] - 10) < 0.5 and abs(abs(a[1]) - 10) < 0.5 and abs(a[2]) < 1e-6 for a in placed)
checks["its line can't be deleted"] = out.get("still_there") is True and "assembly" in str(out.get("delete_status"))
checks["listed in the Reference Manager, linked, not out of date"] = ("sketch from the assembly" in str(out.get("manager"))
                                                                     and "out of date" not in str(out.get("manager")))
checks["Update All leaves it"] = out.get("left_by_update_all") is True
checks["updated"] = "out of date" not in str(out.get("manager_after")) and out.get("moved") is True
checks["the part's own line kept"] = out.get("own_line_kept") is True
for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT", json.dumps({"checks": checks, "ok": all(checks.values())}))
cc.app.quit()

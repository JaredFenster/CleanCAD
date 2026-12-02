"""Parts and assemblies in the window. New Assembly (File, and the + button's arrow) makes an assembly: its own Assemble tab first and the
modelling tabs gone, their commands greyed out and their keys dead, a marking menu and body menus of its own, its file a .cca whatever's
typed; a part, back in its tab, has everything as before. cleancad --no-recover --size 1400x900 --python <this>"""
import json
import os
import tempfile
import traceback

import cleancad as cc

SHOTS = os.environ.get("CLEANCAD_SHOTS") or tempfile.gettempdir()
checks = []


def check(name, ok, detail=""):
    checks.append({"name": name, "ok": bool(ok), "detail": str(detail)[:300]})
    print("PASS" if ok else "FAIL", name, "" if ok else str(detail)[:300], flush=True)


def specs():
    return {c["id"]: c for c in cc.app.command_specs()}


def main():
    folder = tempfile.mkdtemp()
    cc.app.command("snap_to_grid")
    p = cc.Design("Plate")
    s = p.sketch("sk", "XY")
    s.rect_center((0, 0), 60, 30)
    s.circle((15, 0), d="8 mm")
    p.extrude("E", s, 6)
    part = os.path.join(folder, "Plate.ccd")
    p.save(part)
    cc.app.wait(300)

    ui = cc.app.ui_state()
    check("a part has the modelling tabs and no Assemble tab", ui["kind"] == "part" and "SOLID" in ui["ribbon"] and "ASSEMBLE" not in ui["ribbon"], ui)

    # New Assembly, from the + button's arrow.
    x, y, w, h = cc.app.widget_rect("doc:new")
    cc.app.next_menu("New Assembly")
    cc.app.mouse("click", w - 4, h / 2, widget="doc:new")
    cc.app.wait(400)
    seen = cc.app.menus()
    a = cc.app.design()
    check("the + button's arrow offers New Part and New Assembly", seen and {"New Part", "New Assembly"} <= {i["text"] for i in seen[-1]["items"]}, seen)
    check("New Assembly makes an assembly", a.kind == "assembly" and a.name.startswith("Assembly"), (a.kind, a.name))
    ui = cc.app.ui_state()
    check("an assembly's tabs: Assemble first, no modelling", ui["ribbon"][0] == "ASSEMBLE" and ui["ribbon_tab"] == "ASSEMBLE" and
          not {"SOLID", "SURFACE", "MESH", "SHEET METAL", "WELDMENT", "MOLD"} & set(ui["ribbon"]), ui)
    sp = specs()
    dead = [i for i in ("extrude", "revolve", "fillet", "chamfer", "shell", "create_sketch", "hole", "box", "move_copy", "combine", "physical_material",
                        "surface_extrude", "tessellate", "flange", "structural_member", "mold_tool", "insert_derive", "do_not_capture_design_history") if i in sp and sp[i]["enabled"]]
    check("modelling commands greyed out", not dead, dead)
    live = [i for i in ("joint", "as_built_joint", "joint_origin", "rigid_group", "insert_into_current_design", "insert_standard_part", "new_component",
                        "drive_joints", "motion_link", "measure", "interference", "section_analysis", "offset_plane", "appearance", "change_parameters",
                        "parts_list", "drawing") if i in sp and not sp[i]["enabled"]]
    check("assembling commands live", not live, live)
    check("cc.app.command('extrude') runs nothing", cc.app.command("extrude") is False)
    depth = a._doc.undo_depth
    cc.app.key("E")
    cc.app.key("H")
    cc.app.wait(200)
    check("E and H open nothing", not cc.app.ui_state()["feature"] and a._doc.undo_depth == depth, cc.app.ui_state())
    cc.app.key("Escape")

    # Insert, as clicked, twice: one more occurrence.
    for _ in range(2):
        cc.app.next_file(part)
        check("Insert into Current Design runs", cc.app.command("insert_into_current_design"))
        cc.app.wait(600)
    occ = a.occurrences
    check("the part is in it twice", len(occ) == 2, occ)
    if len(occ) == 2:
        a.ground(occ[0]["path"], True)
        a.move_occurrence(occ[1]["path"], z=20)
        a.joint("Slide", "slider", a=occ[0]["path"], b=occ[1]["path"], axis="z")
        a.drive("Slide", 15)
    cc.app.wait(500)
    check("it assembles with no errors", not a.errors, a.errors)
    cc.app.view("iso")
    cc.app.wait(300)
    cc.app.grab_widget("ribbon", os.path.join(SHOTS, "assembly_window.png"))
    cc.app.screenshot(os.path.join(SHOTS, "assembly_view.png"))

    # A body's menu: nothing that models it here.
    rows = [r["key"] for r in cc.app.rows("browser:tree") if r["key"] and r["key"].startswith("body:")]
    if rows:
        offered = [i["text"] for i in cc.app.context_menu("browser:tree", row=rows[0], entry="")]
        check("a body's menu in an assembly", "Appearance" in offered and not {"Move/Copy", "Physical Material", "Create Components from Bodies", "Remove"} & set(offered), offered)
    else:
        check("the browser lists the inserted bodies", False, cc.app.rows("browser:tree"))

    # The marking menu: an assembly's commands round it.
    cx, cy = 700, 120
    cc.app.mouse("press", cx, cy, button="right")
    cc.app.wait(150)
    text = cc.app.widget_text("marking:menu")
    cc.app.key("Escape")
    check("the marking menu has Joint, not Press Pull", "Joint" in text and "Press Pull" not in text and "Create Sketch" not in text, text)
    cc.app.key("Escape")
    cc.app.wait(100)

    # Saved: a .cca, whatever was typed.
    cc.app.next_file(os.path.join(folder, "Box.ccd"))
    cc.app.command("save_as_")
    cc.app.wait(300)
    check("saved as Box.cca", os.path.exists(os.path.join(folder, "Box.cca")) and not os.path.exists(os.path.join(folder, "Box.ccd")), os.listdir(folder))

    # Back on the part: all of it again.
    cc.app.show(p)
    cc.app.wait(300)
    ui = cc.app.ui_state()
    sp = specs()
    check("a part again: Solid, no Assemble", "SOLID" in ui["ribbon"] and "ASSEMBLE" not in ui["ribbon"] and ui["ribbon_tab"] != "ASSEMBLE", ui)
    check("a part's modelling commands are live again", all(sp[i]["enabled"] for i in ("extrude", "fillet", "create_sketch", "joint")), {i: sp[i]["enabled"] for i in ("extrude", "fillet", "create_sketch")})
    cc.app.key("E")
    cc.app.wait(200)
    check("E opens Extrude in a part", cc.app.ui_state()["feature"], cc.app.ui_state())
    cc.app.key("Escape")
    cc.app.wait(100)

    # Opened from its file, it's an assembly again; the Data Panel tells them apart.
    cc.app.close(a, answer="discard")
    b = cc.open(os.path.join(folder, "Box.cca"))
    cc.app.wait(400)
    check("Box.cca opens as an assembly", b.kind == "assembly" and cc.app.ui_state()["ribbon_tab"] == "ASSEMBLE", (b.kind, cc.app.ui_state()))
    pr = cc.Project(folder)
    kinds = {d["name"]: d["kind"] for d in pr.designs}
    check("the project knows which is which", kinds == {"Plate": "part", "Box": "assembly"}, kinds)
    # Box.cca, with its slider, inserted into another assembly: Rigid (asked; the default) a piece with no joints here,
    # Flexible its parts and joint as this one's own (Project.cpp applyFlexibleInsert).
    cc.app.command("new_assembly")
    cc.app.wait(300)
    c = cc.app.design()
    for answer in ("rigid", "flexible"):
        cc.app.next_answer(answer)
        cc.app.next_file(os.path.join(folder, "Box.cca"))
        cc.app.command("insert_into_current_design")
        cc.app.wait(800)
    check("Box.cca inserted rigid, then flexible: one joint here, its own", len(c.joints) == 1 and len(c.occurrences) == 4,
          (c.joints, [o["name"] for o in c.occurrences]))
    if c.joints:
        moved = c.drive(c.joints[0]["name"], 5)
        check("the flexible one's slider moves here", moved["ok"], moved)
    # New Part, from the File menu's command (its id from before).
    cc.app.command("new_design")
    cc.app.wait(200)
    check("New Part makes a part", cc.app.design().kind == "part" and "SOLID" in cc.app.ui_state()["ribbon"], cc.app.ui_state())


ok = True
try:
    main()
except Exception:
    traceback.print_exc()
    ok = False
with open(os.path.join(SHOTS, "assembly_files_ui.json"), "w", encoding="utf-8") as f:
    json.dump(checks, f, indent=1)
failed = [c for c in checks if not c["ok"]]
print("RESULT", json.dumps({"checks": len(checks), "failed": len(failed), "ok": ok and not failed}), flush=True)
cc.app.quit()

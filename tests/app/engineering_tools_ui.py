"""Native engineering-tool dialogs, curve previews, table edits, browser selection and history."""
import json
import math
import os
import traceback
import cleancad as cc

checks = {}


def check(label, passed, details=None):
    checks[label] = bool(passed)
    print("CHECK", label, "ok" if passed else "FAILED", "" if passed else details, flush=True)


def state():
    return cc.app.ui_state().get("feature_dialog") or {}


def button(name):
    cc.app.mouse("click", 5, 5, widget="command:"+name)
    cc.app.wait(160)


def run():
    d = cc.Design("Engineering tools UI")
    d.box("Plate", length=40, width=30, height=2)
    cc.app.view("home"); cc.app.fit(); cc.app.wait(250)
    commands = {
        "equation_curve": "Equation Driven Curve", "intersection_curve": "Intersection Curve",
        "face_curves": "Face Curves", "spline_on_surface": "Spline on Surface", "offset_on_surface": "Offset on Surface",
        "surface_boundary_surface": "Boundary Surface", "surface_ruled_surface": "Ruled Surface", "surface_flatten": "Surface Flatten",
        "freeform": "Freeform", "flex": "Flex", "indent": "Indent", "dome": "Dome",
        "fill_pattern": "Fill Pattern", "variable_pattern": "Variable Pattern", "sketch_pattern": "Sketch Driven Pattern",
        "table_pattern": "Table Driven Pattern", "lip_groove": "Lip and Groove", "snap_hook": "Snap Hook",
        "mounting_boss": "Mounting Boss", "vent": "Vent",
    }
    for command, title in commands.items():
        cc.app.command(command); cc.app.wait(200)
        check(command+" dialog", state().get("title") == title, state())
        button("cancel")
    check("cancel leaves history unchanged", len(d.timeline()) == 1)

    d = cc.Design("Equation curve dialog")
    cc.app.command("equation_curve"); cc.app.wait(350)
    cc.app.set_widget("command:x_t_mm", "t")
    cc.app.set_widget("command:y_t_mm", "2*t")
    cc.app.set_widget("command:z_t_mm", "0")
    cc.app.set_widget("command:end_t", "10")
    cc.app.wait(700)
    check("equation preview ready", state().get("previewing") is True, state())
    check("preview does not commit", len(d.timeline()) == 0)
    button("ok"); cc.app.wait(500)
    check("equation commits", not d.errors and len(d.curve_features) == 1, d.errors)
    curve = d.curve_features[0]
    check("equation length", abs(curve["length"]-math.sqrt(5)*10) < .001, curve)
    check("curve browser row", any(r.get("key") == "curve:"+curve["id"] for r in cc.app.rows("browser:tree")))
    cc.app.hide(curve["name"]); check("curve hide", not cc.app.visible(curve["name"]))
    cc.app.show(curve["name"]); check("curve show", cc.app.visible(curve["name"]))
    cc.app.mouse("double", 20, 18, widget="timeline"); cc.app.wait(350)
    check("equation edit opens correct dialog", state().get("title") == "Edit Equation Driven Curve", state())
    cc.app.set_widget("command:end_t", "20"); cc.app.wait(500); button("ok"); cc.app.wait(350)
    check("equation edit updates curve", not d.errors and abs(d.curve_features[0]["length"]-math.sqrt(5)*20)<.001, d.errors)
    d.undo(); check("equation undo", abs(d.curve_features[0]["length"]-math.sqrt(5)*10)<.001)
    d.redo(); check("equation redo", abs(d.curve_features[0]["length"]-math.sqrt(5)*20)<.001)

    d = cc.Design("Pattern table dialog")
    d.box("Seed", length=2, width=2, height=2)
    cc.app.command("table_pattern"); cc.app.wait(250)
    button("seed_bodies")
    cc.app.expand_row("browser:tree", "bodies")
    cc.app.click_row("browser:tree", "body:"+d.bodies[0]["id"])
    cc.app.wait(600)
    check("coordinate table visible", cc.app.visible_widget("command:positions"))
    panel = cc.app.widget_rect("command:panel")
    table = cc.app.widget_rect("command:positions")
    import_button = cc.app.widget_rect("command:positions_import")
    check("table controls fit panel", all(r[0] >= panel[0] and r[0]+r[2] <= panel[0]+panel[2]
                                         for r in (table, import_button)), (panel, table, import_button))
    check("table preview ready", state().get("previewing") is True, state())
    button("positions_add")
    check("add coordinate row", len(state().get("values",{}).get("positions",[]))==3, state())
    button("positions_remove")
    check("remove coordinate row", len(state().get("values",{}).get("positions",[]))==2, state())
    cc.app.set_widget("command:positions", "0|0|25")
    cc.app.wait(500)
    check("edit coordinate cell", state().get("values",{}).get("positions",[[None]])[0][0]=="25 mm", state())
    shots = os.environ.get("CLEANCAD_SHOTS", ".")
    cc.app.grab_widget("command:positions", os.path.join(shots,"engineering_table.png"))
    button("ok"); cc.app.wait(500)
    check("table pattern commits", not d.errors and len(d.bodies)==3, d.errors)
    cc.app.mouse("double", 50, 18, widget="timeline"); cc.app.wait(300)
    check("table edit restores rows", len(state().get("values",{}).get("positions",[]))==2, state())
    check("table edit restores changed value", state().get("values",{}).get("positions",[[None]])[0][0]=="25 mm", state())
    button("cancel")
    d.save(os.path.join(shots,"engineering_tools_ui.ccd"))

    d = cc.Design("Engineering tools visual check")
    d.box("Plate", length=40, width=30, height=2)
    d.vent("Grille", boundary=d.faces().normal("+Z").first, depth=2)
    cc.app.view("home"); cc.app.fit(); cc.app.wait(200)
    cc.app.screenshot(os.path.join(shots,"engineering_vent.png"))
    d = cc.Design("Flex visual check")
    d.box("Bar", length=5, width=8, height=30)
    d.flex("Twist", bodies=d.bodies, mode="twist", start=0, end=30, angle=75)
    cc.app.view("home"); cc.app.fit(); cc.app.wait(200)
    cc.app.screenshot(os.path.join(shots,"engineering_flex.png"))
    check("visual models valid", not d.errors, d.errors)



try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to end"] = False
print("RESULT "+json.dumps({"ok":all(checks.values()),"checks":len(checks),"failed":[k for k,v in checks.items() if not v]}),flush=True)
cc.app.quit()

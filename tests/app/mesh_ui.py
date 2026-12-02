"""The Mesh tab, as clicked: each dialog, its preview and Enter.

cleancad --no-recover --size 1400x900 --python tests/app/mesh_ui.py
"""
import json
import traceback

import cleancad as cc

checks = []


def check(name, ok, info=""):
    checks.append((name, bool(ok), info))
    print(("ok   " if ok else "FAILED ") + name + ("  " + str(info) if info and not ok else ""), flush=True)


def scenario():
    d = cc.Design("mesh")
    d.sphere("S", 40)
    cc.app.view("home")
    centre = cc.app.project((0, 0, 0))

    # ---- Tessellate: the lone body is what it works on when nothing's picked.
    cc.app.command("tessellate")
    cc.app.set_widget("command:chord_error", "0.05 mm")
    cc.app.key("Return")
    check("tessellate made a mesh", not d.errors and d.mesh_info("Body1")["is_mesh"], d.errors)
    start = d.mesh_info("Body1")["triangles"]

    # ---- Reduce by proportion, previewed.
    cc.app.command("reduce")
    cc.app.set_widget("command:proportion", "0.25")
    cc.app.key("Return")
    now = d.mesh_info("Body1")["triangles"]
    check("reduce by proportion", not d.errors and now <= start * 0.27, (start, now, d.errors))

    # Reduce to a count, chosen in the dialog.
    cc.app.command("reduce")
    cc.app.set_widget("command:target", "Triangle Count")
    cc.app.set_widget("command:triangles", "200")
    cc.app.key("Return")
    check("reduce to a count", d.mesh_info("Body1")["triangles"] <= 202, d.mesh_info("Body1"))

    # ---- Remesh.
    cc.app.command("remesh")
    cc.app.set_widget("command:edge_length", "4 mm")
    cc.app.key("Return")
    info = d.mesh_info("Body1")
    check("remesh", not d.errors and info["closed"] and info["triangles"] > 400, (info, d.errors))

    # ---- Plane cut: pick a construction plane in the view, clear of the body.
    d.plane("Cutter", base="XY", offset=0)
    d.datum_extent("Cutter", [-60, 60, -60, 60])
    cc.app.show("Cutter")
    cc.app.wait(100)
    corner = cc.app.project((55, 55, 0))
    cc.app.command("plane_cut")
    cc.app.wait(100)
    cc.app.mouse("move", corner[0], corner[1])
    cc.app.mouse("click", corner[0], corner[1])
    cc.app.wait(100)
    cc.app.key("Return")
    cc.app.wait(200)
    info = d.mesh_info("Body1")
    check("plane cut caps it", not d.errors and info["closed"] and abs(d.bodies[0]["bbox"][0][2]) < 0.01, (info, d.errors, d.bodies[0]["bbox"]))
    # Double-click the timeline's last: its dialog comes back with its values.
    n = len(d.timeline())
    x = 20 + 30 * (n - 1)
    cc.app.mouse("double", x, 18, widget="timeline")
    cc.app.wait(200)
    check("the dialog shows its plane cut", cc.app.visible_widget("command:offset"))
    cc.app.set_widget("command:offset", "5 mm")
    cc.app.wait(200)
    cc.app.key("Return")
    cc.app.wait(300)
    check("edit from the timeline", not d.errors and abs(d.bodies[0]["bbox"][0][2] - 5) < 0.01, (d.bodies[0]["bbox"], d.errors))

    # ---- Repair, face groups, convert.
    cc.app.command("repair")
    cc.app.key("Return")
    check("repair", not d.errors, d.errors)
    cc.app.command("generate_face_groups")
    cc.app.set_widget("command:angle", "30 deg")
    cc.app.key("Return")
    check("face groups", not d.errors and len(d.faces("Body1")) == 2, (len(d.faces("Body1")), d.errors))
    cc.app.command("convert_mesh")
    cc.app.key("Return")
    check("convert mesh", not d.errors and not d.mesh_info("Body1")["is_mesh"], d.errors)

    # A body that's now real takes a fillet; before it, the same fillet is refused in words.
    e = cc.Design("refuse")
    e.box("B", 10, 10, 10)
    e.tessellate("T")
    e.fillet("F", e.faces("Body1"), "1 mm")
    check("a fillet on a mesh says why", "F" in e.errors and "mesh" in str(e.errors["F"]).lower(), e.errors)

    # ---- Other tabs' copies of Solid commands run them.
    pending = cc.app.pending_commands()
    for dup in ["mesh_insert_mesh", "surface_measure", "mesh_select", "utilities_measure", "sheet_metal_select"]:
        check(dup + " is real", dup not in pending)


try:
    scenario()
except Exception:
    traceback.print_exc()
    checks.append(("scenario ran", False, "exception"))
bad = [c for c in checks if not c[1]]
print("RESULT " + json.dumps({"ok": not bad, "passed": len(checks) - len(bad), "failed": [c[0] for c in bad]}), flush=True)
cc.app.quit()

"""Sketch Intersect's own panel (docs/solidcraft/projection.md 4.10), as Project's: a compact Geometry chip ("N selected",
its x, its picks folded out), a Selection Filter (Bodies, Faces), what the picks give drawn before OK, OK makes them
together, a pick clicked again comes out.

    cleancad --no-recover --size 1400x900 --python tests/app/intersect_tool_ui.py

Screenshots go to $CLEANCAD_SHOTS (default /tmp). Prints RESULT {..., "ok": true|false}."""
import json
import os

import cleancad as cc

checks = {}
shots = os.environ.get("CLEANCAD_SHOTS", "/tmp")


def click(p):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(200)


def editor():
    return cc.app.ui_state().get("sketch_editor", {})


def text(name):
    try:
        return cc.app.widget_text(name)
    except Exception:
        return ""


try:
    d = cc.Design("isecttool")
    b = d.sketch("cyl", "XY")
    b.circle((0, 0), r=10)
    d.extrude("Cyl", b, 20)
    b2 = d.sketch("blk", "XY")
    b2.rect((30, -10), (60, 10))
    d.extrude("Block", b2, 10, op="new")
    s = d.sketch("mid", "XZ")   # (through the middle of both)
    cc.app.edit_sketch(s)
    cc.app.command("snap_to_grid")
    cc.app.wait(300)
    cc.app.view("front")
    cc.app.fit()
    cc.app.wait(300)

    cc.app.sketch_tool("intersect")
    cc.app.wait(300)
    checks["its own panel"] = cc.app.visible_widget("command:geometry")
    checks["compact: Select"] = "Select" in text("command:geometry")
    checks["a Selection Filter: Bodies, Faces"] = cc.app.visible_widget("command:selection_filter")
    # Bodies: the block clicked, its section previewed (a 30 x 10 rectangle) before OK; nothing made yet.
    click((45, -10, 5))
    st = editor()
    checks["Bodies: the block picked"] = len(st.get("project_picks", [])) == 1 and st["project_picks"][0].get("intersect") is True
    checks["previewed before OK: four lines"] = st.get("project_preview") == 4
    checks["nothing made before OK"] = s._data().get("projections", []) == []
    checks["1 selected"] = "1 selected" in text("command:geometry")
    # Clicked again: out.
    click((45, -10, 5))
    checks["clicked again: out"] = editor().get("project_picks") == [] and editor().get("project_preview") == 0
    click((45, -10, 5))
    # Faces: only the cylinder's round side: where it cuts the plane, two lines.
    cc.app.set_widget("command:selection_filter", "Faces")
    click((0, -10, 10))
    st = editor()
    picks = st.get("project_picks", [])
    checks["Faces: the round face picked"] = len(picks) == 2 and picks[1].get("faces") and picks[1].get("intersect") is True
    checks["previewed with the rest: six lines"] = st.get("project_preview") == 6
    checks["2 selected"] = "2 selected" in text("command:geometry")
    # Folded out: a row each, with an x.
    if not cc.app.visible_widget("command:remove_geometry_0"):   # (folded out by hand before: it stays so)
        cc.app.mouse("click", 5, 5, widget="command:geometry:list")
        cc.app.wait(200)
    checks["folded out: a row each with an x"] = cc.app.visible_widget("command:remove_geometry_0") and \
        cc.app.visible_widget("command:remove_geometry_1")
    cc.app.screenshot(os.path.join(shots, "intersect_tool_preview.png"))
    # The chip's x: everything out.
    cc.app.mouse("click", 5, 5, widget="command:geometry:clear")
    cc.app.wait(200)
    checks["the x: everything out"] = editor().get("project_picks") == [] and editor().get("project_preview") == 0
    cc.app.set_widget("command:selection_filter", "Bodies")
    click((45, -10, 5))
    cc.app.set_widget("command:selection_filter", "Faces")
    click((0, -10, 10))
    cc.app.key("Return")
    cc.app.wait(500)
    pj = s._data().get("projections", [])
    checks["OK: two intersections"] = len(pj) == 2 and all(p.get("intersect") for p in pj)
    face_curves = [c for c in s.curves if pj and c["id"].startswith(pj[-1]["id"] + ".")]
    checks["the face's: two lines"] = len(face_curves) == 2 and all(c["type"] == "line" for c in face_curves)
    checks["the tool closed"] = not cc.app.visible_widget("command:geometry")
    checks["no errors"] = d.errors == {}
    cc.app.finish_sketch()
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT", json.dumps({"checks": checks, "ok": all(checks.values())}))
cc.app.quit()

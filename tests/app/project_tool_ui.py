"""The Project tool as clicked (docs/solidcraft/projection.md 4.10): its Selection Filter (Specified Entities, Edges,
Faces, Bodies, Outline, Points), the preview of what the picks give before OK, a pick that's already in the sketch
refused ("already projected"), and a projected spline's inner poles neither drawn nor snapped to.

    cleancad --no-recover --size 1400x900 --python tests/app/project_tool_ui.py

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
    cc.app.wait(150)


def editor():
    return cc.app.ui_state().get("sketch_editor", {})


def projected(s, j):
    return [c for c in s.curves if c["id"].startswith(j + ".")]


try:
    d = cc.Design("projtool")
    b = d.sketch("cyl", "XY")
    b.circle((0, 0), r=10)
    d.extrude("Cyl", b, 20)
    b2 = d.sketch("blk", "XY")
    b2.rect((30, -10), (60, 10))
    d.extrude("Block", b2, 10, op="new")
    s = d.sketch("front", d.plane("Before", "XZ", offset=-40))
    cc.app.view("front")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.command("snap_to_grid")
    cc.app.wait(300)

    # Outline: the cylinder clicked, its outline previewed before OK (a 20 x 20 rectangle), then made.
    cc.app.sketch_tool("project")
    cc.app.wait(200)
    cc.app.set_widget("command:selection_filter", "Outline")
    click((0, -10, 10))
    st = editor()
    checks["Outline: the cylinder picked"] = len(st.get("project_picks", [])) == 1 and st["project_picks"][0].get("outline") is True
    checks["the preview shows its four lines before OK"] = st.get("project_preview") == 4
    cc.app.screenshot(os.path.join(shots, "project_tool_preview.png"))
    cc.app.key("Return")
    cc.app.wait(400)
    pj = s._data().get("projections", [])
    checks["OK: an outline projection"] = len(pj) == 1 and pj[0].get("outline") is True
    lines = [c for c in projected(s, pj[0]["id"]) if c["type"] == "line"] if pj else []
    checks["the cylinder from the front: four lines"] = len(lines) == 4 and len(projected(s, pj[0]["id"])) == 4

    # The same again: refused, said, nothing picked.
    cc.app.sketch_tool("project")
    cc.app.wait(200)
    cc.app.set_widget("command:selection_filter", "Outline")
    click((0, -10, 10))
    checks["already projected: refused"] = editor().get("project_picks") == [] and \
        "already projected" in cc.app.widget_text("prompt:text").lower()
    checks["refused: nothing previewed"] = editor().get("project_preview") == 0

    # Bodies: the block's edges.
    cc.app.set_widget("command:selection_filter", "Bodies")
    click((45, -10, 5))
    st = editor()
    checks["Bodies: the block picked, previewed"] = len(st.get("project_picks", [])) == 1 and \
        st["project_picks"][0].get("whole") is True and st.get("project_preview") == 4
    # Edges: a face clicked is refused; Faces: the cylinder's curved face taken.
    cc.app.set_widget("command:selection_filter", "Edges")
    click((0, -10, 10))
    checks["Edges: a face isn't taken"] = len(editor().get("project_picks", [])) == 1 and \
        "edges" in cc.app.widget_text("prompt:text").lower()
    cc.app.set_widget("command:selection_filter", "Faces")
    click((52, -10, 4))   # the block's front face (its rectangle: the Bodies pick isn't made yet)
    st = editor()
    checks["Faces: the front face taken, previewed with the rest"] = len(st.get("project_picks", [])) == 2 and \
        "face" in st["project_picks"][1] and st.get("project_preview") == 8
    cc.app.screenshot(os.path.join(shots, "project_tool_two.png"))
    cc.app.key("Return")
    cc.app.wait(400)
    checks["three projections now"] = len(s._data().get("projections", [])) == 3
    cc.app.finish_sketch()
    cc.app.wait(200)

    # A projected spline: its inner poles aren't drawn and aren't snapped to.
    d2 = cc.Design("projspline")
    sb = d2.sketch("base", "XY")
    pts = [(0, 20), (10, 30), (20, 15), (30, 28), (40, 20)]
    sb.spline(*pts)
    sb.line((40, 20), (40, 0))
    sb.line((40, 0), (0, 0))
    sb.line((0, 0), (0, 20))
    d2.extrude("E", sb, 5)
    top = d2.faces().normal("+Z").first
    t = d2.sketch("top", d2.plane("Above", "XY", offset=20))
    j = t.project(d2.bodies[0]["id"], face=top)
    spl = [c for c in projected(t, j) if c["type"] == "spline"]
    checks["the top face: a spline, exact"] = len(spl) == 1
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(t)
    cc.app.command("snap_to_grid")
    cc.app.wait(300)
    cc.app.sketch_tool("line")
    if spl:
        inner = spl[0]["points"][1:-1]
        u, v = t.points[inner[1]]
        x, y = cc.app.project((u, v, 20))
        cc.app.mouse("move", x, y)
        cc.app.wait(150)
        snap = editor().get("snap") or {}
        checks["an inner pole isn't snapped to"] = snap.get("point", "") not in inner
        end = t.points[spl[0]["points"][0]]
        x, y = cc.app.project((end[0], end[1], 20))
        cc.app.mouse("move", x + 2, y + 1)
        cc.app.wait(150)
        snap = editor().get("snap") or {}
        checks["its end is"] = snap.get("point", "") == spl[0]["points"][0]
    cc.app.screenshot(os.path.join(shots, "project_tool_spline.png"))
    cc.app.key("Escape")
    cc.app.finish_sketch()
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT", json.dumps({"checks": checks, "ok": all(checks.values())}))
cc.app.quit()

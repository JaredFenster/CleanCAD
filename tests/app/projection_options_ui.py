"""Sketch Project's and Intersect's options (docs/solidcraft/projection.md 4.10): Projection Link (on by default; off, the
curves are taken once and kept as plain fixed geometry that no longer follows the body) and Construction (the curves made
as construction), checkboxes in both panels, sent per projection ("linked": false, "construction": true).

    cleancad --no-recover --size 1400x900 --python tests/app/projection_options_ui.py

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


def projected(s, j):
    return [c for c in s.curves if c["id"].startswith(j + ".")]


def xs(s, j):
    out = set()
    for c in projected(s, j):
        if c["type"] == "line":
            for p in (c["p0"], c["p1"]):
                out.add(round(s.points[p][0], 4))
    return sorted(out)


try:
    d = cc.Design("projopts")
    d.param("w", "30 mm")
    b = d.sketch("blk", "XY")
    b.rect((0, -10), ("w", 10))
    d.extrude("Block", b, 10)
    s = d.sketch("front", d.plane("Before", "XZ", offset=-40))
    cc.app.view("front")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.command("snap_to_grid")
    cc.app.wait(300)

    # Project: the options shown, Projection Link on and Construction off by default.
    cc.app.sketch_tool("project")
    cc.app.wait(200)
    st = editor()
    checks["Project: Projection Link shown, on"] = cc.app.visible_widget("command:projection_link") and st.get("project_linked") is True
    checks["Project: Construction shown, off"] = cc.app.visible_widget("command:construction") and st.get("project_construction") is False
    cc.app.screenshot(os.path.join(shots, "projection_options_panel.png"))
    # Link off, construction on: the block's front face.
    cc.app.set_widget("command:selection_filter", "Faces")
    cc.app.set_widget("command:projection_link", False)
    cc.app.set_widget("command:construction", True)
    click((15, -10, 5))
    checks["Project: the face picked"] = len(editor().get("project_picks", [])) == 1
    cc.app.key("Return")
    cc.app.wait(500)
    pj = s._data().get("projections", [])
    checks["OK: not linked, construction, its curves stored"] = len(pj) == 1 and pj[0].get("linked") is False and \
        pj[0].get("construction") is True and "curves" in pj[0] and "body" not in pj[0]
    j1 = pj[0]["id"] if pj else "?"
    cs = projected(s, j1)
    checks["four construction lines"] = len(cs) == 4 and all(c.get("construction") for c in cs)
    checks["no profile from them"] = s.profiles() == []
    cc.app.screenshot(os.path.join(shots, "projection_options_project.png"))

    # Intersect: the same options; defaults again (link on, not construction) make a linked projection.
    s2 = d.sketch("mid", "XZ")
    cc.app.finish_sketch()
    cc.app.wait(200)
    cc.app.edit_sketch(s2)
    cc.app.wait(300)
    cc.app.sketch_tool("intersect")
    cc.app.wait(200)
    checks["Intersect: Projection Link shown"] = cc.app.visible_widget("command:projection_link")
    checks["Intersect: Construction shown"] = cc.app.visible_widget("command:construction")
    click((15, 0, 5))
    cc.app.key("Return")
    cc.app.wait(500)
    pj2 = s2._data().get("projections", [])
    checks["Intersect default: linked, not construction"] = len(pj2) == 1 and "linked" not in pj2[0] and \
        "construction" not in pj2[0] and pj2[0].get("intersect") is True
    j2 = pj2[0]["id"] if pj2 else "?"
    # Intersect with the link off (in a sketch of its own: the same cut again would be "already projected").
    cc.app.finish_sketch()
    cc.app.wait(200)
    s3 = d.sketch("mid2", d.plane("Inside", "XZ", offset=5))
    cc.app.edit_sketch(s3)
    cc.app.wait(300)
    cc.app.sketch_tool("intersect")
    cc.app.wait(200)
    cc.app.set_widget("command:projection_link", False)
    click((15, 0, 5))
    cc.app.key("Return")
    cc.app.wait(500)
    pj3 = s3._data().get("projections", [])
    checks["Intersect, link off: stored curves"] = len(pj3) == 1 and pj3[0].get("linked") is False and "curves" in pj3[0]
    j3 = pj3[0]["id"] if pj3 else "?"
    cc.app.finish_sketch()
    cc.app.wait(300)

    # The block made wider: the linked intersection follows, the others stay where they were.
    before = (xs(s, j1), xs(s2, j2), xs(s3, j3))
    print("BEFORE", before, flush=True)
    checks["before: all 30 wide"] = all(len(b) == 2 and abs(abs(b[1] - b[0]) - 30) < 1e-6 for b in before)
    d.set(w="50 mm")
    cc.app.wait(500)
    after = (xs(s, j1), xs(s2, j2), xs(s3, j3))
    print("AFTER", after, flush=True)
    checks["linked: follows the body"] = len(after[1]) == 2 and abs(abs(after[1][1] - after[1][0]) - 50) < 1e-6
    checks["link off: stays (project)"] = after[0] == before[0]
    checks["link off: stays (intersect)"] = after[2] == before[2]
    checks["no errors"] = d.errors == {}
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT", json.dumps({"checks": checks, "ok": all(checks.values())}))
cc.app.quit()

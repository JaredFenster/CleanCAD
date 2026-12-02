"""Mirror > Replace Body in a configuration branch, using the actual dialog and timeline edit."""
import json
import os
import traceback

import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if ok else str(detail), flush=True)


def wait_for(fn):
    for _ in range(100):
        if fn():
            return True
        cc.app.wait(50)
    return False


def click(name):
    cc.app.mouse("click", 5, 5, widget=name)
    cc.app.wait(100)


def run():
    d = cc.Design("Left and right plate")
    s = d.sketch("Outline", "XY")
    s.rect((5, 2), (15, 22))
    d.extrude("Plate", s, 6)
    b = d.bodies[0]["id"]
    d.branch("Mirrored variant")
    cc.app.view("iso")
    cc.app.fit()
    cc.app.select([{"kind": "body", "body": b}, {"kind": "reference", "id": "origin:YZ"},
                   {"kind": "reference", "id": "origin:XZ"}])
    cc.app.command("mirror")
    cc.app.wait(300)
    check("body and mirror plane preselected", cc.app.widget_text("command:pattern_type") == "Bodies" and
          "1 selected" in cc.app.widget_text("command:objects"), cc.app.ui_state().get("feature_dialog"))
    values = cc.app.ui_state()["feature_dialog"]["values"]
    check("both mirror planes preselected", values.get("plane") == "YZ" and values.get("plane2") == "XZ", values)
    cc.app.set_widget("command:operation", "Replace Body")
    cc.app.wait(400)
    check("secondary plane hidden for replacement", not cc.app.visible_widget("command:secondary_mirror_plane"))
    check("replacement previews without error", not cc.app.visible_widget("command:problem"),
          cc.app.widget_text("command:problem"))
    check("preview leaves committed original alone", len(d.bodies) == 1 and d.bodies[0]["bbox"][0][0] > 0)
    shots = os.environ.get("CLEANCAD_SHOTS", ".")
    cc.app.grab_panel("command:panel", os.path.join(shots, "mirror-replace-panel.png"))
    cc.app.key("Return")
    check("accept closes dialog", wait_for(lambda: not cc.app.ui_state()["feature"]))
    check("same body reflected", not d.errors and len(d.bodies) == 1 and d.bodies[0]["id"] == b and
          d.bodies[0]["bbox"][1][0] < 0, d.errors)
    name = d.timeline()[-1][0]
    data = d._feature(name)["data"]
    check("saved operation replaces with one plane", data["op"] == "replace" and "plane2" not in data, data)
    check("branch has only the mirror", d.branches[0]["features"] == [name], d.branches)
    d.undo()
    check("one undo restores original", len(d.bodies) == 1 and d.bodies[0]["bbox"][0][0] > 0)
    d.redo()
    check("redo restores reflection", len(d.bodies) == 1 and d.bodies[0]["bbox"][1][0] < 0)

    # Editing the real timeline cell must retain the explicit operation instead of auto-joining/copying.
    cc.app.wait(150)
    cell = next(c for c in json.loads(cc.app.widget_text("timeline"))["cells"] if c["name"] == name)
    cc.app.mouse("double", cell["x"], cell["y"], widget="timeline")
    cc.app.wait(300)
    check("edit restores Replace Body", cc.app.widget_text("command:operation") == "Replace Body")
    cc.app.set_widget("command:operation", "New Body")
    cc.app.wait(250)
    check("secondary plane returns for copies", cc.app.visible_widget("command:secondary_mirror_plane"))
    cc.app.key("Escape")
    cc.app.wait(150)
    check("cancel keeps replacement", len(d.bodies) == 1 and d._feature(name)["data"]["op"] == "replace")

    cc.app.command("configurations")
    cc.app.wait(150)
    cc.app.click_cell("config:tree", "Default", "Configuration")
    click("config:activate")
    check("Default shows original", d.active_configuration == "Default" and len(d.bodies) == 1 and
          d.bodies[0]["id"] == b and d.bodies[0]["bbox"][0][0] > 0)
    cc.app.click_cell("config:tree", "Mirrored variant", "Configuration")
    click("config:activate")
    check("Mirrored variant shows mirrored version", d.active_configuration == "Mirrored variant" and len(d.bodies) == 1 and
          d.bodies[0]["id"] == b and d.bodies[0]["bbox"][1][0] < 0)
    cc.app.key("Escape")


try:
    run()
except Exception:
    traceback.print_exc()
    check("completed", False, traceback.format_exc())
finally:
    print("RESULT", json.dumps({"ok": all(checks.values()), "checks": len(checks),
                                "failed": [k for k, ok in checks.items() if not ok]}), flush=True)
    cc.app.quit()

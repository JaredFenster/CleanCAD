"""Lock/Unlock from the timeline, browser and 3D glyph, with locked drive and part drag.

Run headless: cleancad --no-recover --size 1400x900 --python tests/app/joint_lock_ui.py.
The lock holds a pending jog at its current value, shows padlocks instead of handles, and is one undo step.
"""
import json
import os
import tempfile
import traceback

import cleancad as cc

checks, failed = [], []


def check(name, ok, detail=""):
    checks.append(name)
    print("CHECK", name, bool(ok), "" if ok else detail, flush=True)
    if not ok:
        failed.append({"check": name, "detail": str(detail)})


def joint():
    return next(j for j in d.joints if j["name"] == "Pivot Angle")


def cell():
    return next(c for c in json.loads(cc.app.widget_text("timeline"))["cells"] if c["name"] == "Pivot Angle")


def row():
    return next(r for r in cc.app.rows("browser:tree") if r["key"] == "joint:" + joint()["id"])


def timeline_menu(entry):
    c = cell()
    return cc.app.context_menu("timeline", x=c["x"] + 14, y=c["y"] + 14, entry=entry)


def browser_menu(entry):
    return cc.app.context_menu("browser:tree", row="joint:" + joint()["id"], entry=entry)


def glyph_menu(entry):
    # Clear selection so an unlocked joint has its glyph, rather than its jog handles.
    cc.app.select([])
    cc.app.wait(80)
    at = cc.app.ui_state()["joint_glyphs"][joint()["key"]]
    x, y = cc.app.project(tuple(at))
    cc.app.mouse("move", x, y)
    cc.app.mouse("press", x, y, button="right")
    cc.app.wait(50)
    lines = [s.removeprefix("> ").split("\t") for s in cc.app.widget_text("marking:menu").splitlines()]
    entries = [s[1] for s in lines if s[0] == "list"]
    check("glyph menu offers " + entry, entry in entries, entries)
    mx, my = map(int, next(s[1] for s in lines if s[0] == "middle").split(","))
    cc.app.mouse("release", x, y, button="right")
    # The existing marking-menu list, below the south pill (marking_ui.py uses the same geometry).
    if entry in entries:
        cc.app.mouse("press", mx, my + 127 + 26 * entries.index(entry) + 13, widget="marking:menu")
    else:
        cc.app.key("Escape", widget="marking:menu")
    cc.app.wait(150)
    return [{"text": s} for s in entries]


def drag_part():
    at = d.world_point(arm, (35, 0, 4))
    a = cc.app.project(tuple(at))
    b = cc.app.project((at[0] - 15, at[1] + 25, at[2]))
    cc.app.mouse("move", *a)
    cc.app.mouse("press", *a)
    for k in range(1, 7):
        cc.app.mouse("drag", a[0] + (b[0] - a[0]) * k / 6, a[1] + (b[1] - a[1]) * k / 6)
    cc.app.mouse("release", *b)
    cc.app.wait(120)


try:
    d = cc.Design("Joint Lock UI")
    sketch = d.sketch("Arm sketch", "XY")
    sketch.rect((14, -6), (54, 6))
    d.extrude("Arm", sketch, 4, op="component")
    arm = d.occurrences[0]["path"]
    d.joint("Pivot Angle", "revolute", a=("", d.origin(point=(0, 0, 0))), b=arm)
    check("joint builds", not d.errors, d.errors)
    cc.app.hide("sketches")
    cc.app.hide("origin")
    cc.app.view("top")
    cc.app.fit()
    cc.app.wait(250)
    cc.app.expand_row("browser:tree", "joints")

    # Establish that this exact drag really moves the unlocked part.
    before = d.world(arm)
    drag_part()
    check("unlocked part moves under a mouse drag", d.world(arm) != before, d.world(arm))
    d.revert_position()
    d.drive("Pivot Angle", "25 deg", commit=False)
    cc.app.wait(150)
    held = d.joint_value("Pivot Angle")
    check("starts with a pending move", d.position_pending and abs(held - 25) < 1e-6, held)

    for label, menu in (("timeline", timeline_menu), ("browser", browser_menu), ("glyph", glyph_menu)):
        depth = d._doc.undo_depth
        pending_before = d.position_pending
        offered = menu("Lock")
        cc.app.wait(200)
        check(label + " offers Lock", "Lock" in [e["text"] for e in offered], offered)
        check(label + " locks the current value", joint()["locked"] and abs(d.joint_value("Pivot Angle") - held) < 1e-6, joint())
        check(label + " lock is one undo step", d._doc.undo_depth == depth + 1, (depth, d._doc.undo_depth))
        check(label + " target value is held by the lock", not d.position_pending, d.position_pending)
        d.undo()
        check(label + " lock undo preserves the visible value and pending move", not joint()["locked"]
              and abs(d.joint_value("Pivot Angle") - held) < 1e-6 and d.position_pending == pending_before, (joint(), d.position_pending))
        d.redo()
        check(label + " lock redo", joint()["locked"] and abs(d.joint_value("Pivot Angle") - held) < 1e-6, joint())
        check(label + " timeline padlock", cell().get("locked"), cell())
        check(label + " browser tooltip", "Locked: unlock it to move it" in row()["tip"], row())
        cc.app.click_row("browser:tree", "joint:" + joint()["id"])
        state = cc.app.ui_state()
        check(label + " locked selection has no jog handles", state["jog"] is None, state["jog"])
        check(label + " glyph is a padlock", joint()["key"] in state["joint_locks"], state["joint_locks"])
        gx, gy = cc.app.project(tuple(state["joint_glyphs"][joint()["key"]]))
        cc.app.mouse("move", gx + 40, gy + 40)
        cc.app.mouse("move", gx, gy)
        cc.app.wait(40)
        check(label + " glyph tooltip says locked", "Pivot Angle is locked: unlock it to move it" in cc.app.ui_state()["tooltip"], cc.app.ui_state()["tooltip"])

        before = d.world(arm)
        pending_before = d.position_pending
        drag_part()
        check(label + " mouse drag stops at locked joint", all(abs(a - b) < 1e-9 for a, b in zip(before, d.world(arm))), (before, d.world(arm)))
        check(label + " drag leaves locked value", abs(d.joint_value("Pivot Angle") - held) < 1e-7, joint())
        refused = ""
        try:
            d.drive("Pivot Angle", "70 deg", commit=False)
        except Exception as e:
            refused = str(e)
        check(label + " Python drive clearly refused", "Pivot Angle is locked: unlock it to move it" in refused, refused)

        cc.app.command("drive_joints")
        cc.app.set_widget("drive:value", "70 deg")
        cc.app.key("Return", widget="drive:value")
        check(label + " Drive Joints clearly refused", "Pivot Angle is locked: unlock it to move it" in cc.app.widget_text("drive:status"), cc.app.widget_text("drive:status"))
        check(label + " drive leaves value and pending position unchanged", abs(d.joint_value("Pivot Angle") - held) < 1e-7 and d.position_pending == pending_before, joint())
        cc.app.key("Escape")
        cc.app.wait(100)

        offered = menu("Unlock")
        cc.app.wait(200)
        check(label + " offers Unlock", "Unlock" in [e["text"] for e in offered], offered)
        check(label + " unlocks", not joint()["locked"], joint())
        d.undo()
        check(label + " unlock undo restores lock", joint()["locked"], joint())
        d.redo()
        check(label + " unlock redo", not joint()["locked"], joint())

    # Capture a reviewable screenshot of all three lock indicators (whole window).
    browser_menu("Lock")
    cc.app.click_row("browser:tree", "joint:" + joint()["id"])
    cc.app.mouse("move", 3, 3)
    cc.app.wait(150)
    shot = os.path.join(os.environ.get("CLEANCAD_SHOTS") or tempfile.gettempdir(), "joint_lock_ui.png")
    cc.app.screenshot(shot, -1)
    print("SCREENSHOT", shot, flush=True)
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
print("RESULT", {"checks": len(checks), "failed": failed, "ok": not failed}, flush=True)
cc.app.quit()

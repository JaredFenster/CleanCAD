"""Fusion's Capture Position / Revert (ASSEMBLE > Position): moves made by hand are pending until captured or reverted.

  - nothing moved: Capture Position and Revert greyed out, no marks;
  - a part dragged in the view: pending (ui_state()["position"]), nothing stored (no undo step), the buttons enabled, the
    occurrence's browser row in italics with a tooltip, the Position marker at the timeline's end;
  - Revert: the part back, the buttons greyed out again, the marks gone;
  - dragged again and Capture Position: stays, one undo step ("Capture Position"), greyed out again; undo: back;
  - a joint jogged: pending; Ctrl+Z takes the jog back (nothing committed is undone); jogged again and captured: kept;
  - a joint added while a drag is pending: the question (scripts: cc.app.next_answer "revert" / "capture"), and with none
    answered (CLEANCAD_TEST_MODALS) it closes itself, which captures.

QT_QPA_PLATFORM=offscreen CLEANCAD_TEST_MODALS=1 cleancad --no-recover --size 1400x900 --python tests/app/capture_position_ui.py
(prints RESULT {..., "ok": ...})
"""
import json
import math
import os
import tempfile
import traceback

import cleancad as cc

SHOTS = os.environ.get("CAPTURE_SHOTS") or tempfile.gettempdir()
checks = []
failed = []


def check(name, ok, detail=""):
    checks.append(name)
    print("CHECK", name, bool(ok), "" if ok else detail, flush=True)
    if not ok:
        failed.append({"check": name, "detail": str(detail)})


def position():
    return cc.app.ui_state()["position"]


def enabled(cmd):
    return next(r for r in cc.app.command_specs() if r["id"] == cmd)["enabled"]


def row(path):
    return next((r for r in cc.app.rows("browser:tree") if r["key"] == "occurrence:" + path), None)


def timeline_position():
    import json
    return json.loads(cc.app.widget_text("timeline")).get("position")


def timeline_cells():
    import json
    return json.loads(cc.app.widget_text("timeline")).get("cells", [])


def drag_part(path, local, to_offset):
    """Presses on the part at a point of its own (local coordinates), drags the mouse by to_offset (world mm, on the view)."""
    at = d.world_point(path, local)
    a = cc.app.project(tuple(at))
    b = cc.app.project(tuple(at[i] + to_offset[i] for i in range(3)))
    cc.app.mouse("move", a[0], a[1])
    cc.app.mouse("press", a[0], a[1])
    for k in range(1, 6):
        cc.app.mouse("drag", a[0] + (b[0] - a[0]) * k / 5, a[1] + (b[1] - a[1]) * k / 5)
    cc.app.wait(30)
    cc.app.mouse("release", b[0], b[1])
    cc.app.wait(250)


def ring_point(h, deg):
    t = math.radians(deg)
    c, u, v, r = h["center"], h["u"], h["v"], h["radius"]
    return cc.app.project(tuple(c[i] + r * (math.cos(t) * u[i] + math.sin(t) * v[i]) for i in range(3)))


def ring():
    j = cc.app.ui_state().get("jog") or {}
    return next((h for h in j.get("handles", []) if h["kind"] == "ring"), None)


def jog_to(degs):
    h = ring()
    kx, ky = h["knob"]
    cc.app.mouse("move", kx, ky)
    cc.app.mouse("press", kx, ky)
    for deg in degs:
        x, y = ring_point(h, deg)
        cc.app.mouse("drag", x, y)
    x, y = ring_point(h, degs[-1])
    cc.app.mouse("release", x, y)
    cc.app.wait(250)


try:
    d = cc.Design("Capture")

    def part(name, w, h, t, start=0):
        before = {o["path"] for o in d.occurrences}
        s = d.sketch(name + "Sketch", "XY")
        s.rect((start, -h / 2), (start + w, h / 2))
        d.extrude(name, s, t, op="component")
        return next(o["path"] for o in d.occurrences if o["path"] not in before)

    base = part("Base", 60, 40, 6)
    d.ground(base)
    arm = part("Arm", 30, 10, 4)
    d.move_occurrence(arm, x=0, y=60, z=0)
    lever = part("Lever", 40, 8, 4, start=14)
    d.move_occurrence(lever, x=0, y=-80, z=0)
    d.joint("Hinge", "revolute", a=("", d.origin(point=(0, -80, 0))), b=(lever, d.origin(point=(0, 0, 0))))
    check("the assembly builds", d.errors == {}, d.errors)
    hinge = next(j["key"] for j in d.joints if j["name"] == "Hinge")
    cc.app.view("top")
    cc.app.fit()
    cc.app.wait(400)

    # ---- Nothing moved.
    p = position()
    check("nothing pending at first", not p["pending"] and p["moved"] == [], p)
    check("Capture Position greyed out", not enabled("capture_position"))
    check("Revert greyed out", not enabled("revert_position"))
    ids = {r["id"]: r for r in cc.app.command_specs()}
    check("the commands are there", "capture_position" in ids and "revert_position" in ids and ids["revert_position"]["label"] == "Revert",
          [k for k in ids if "position" in k])
    check("no Position marker on the timeline", timeline_position() is None, timeline_position())

    # ---- A drag in the view: pending.
    depth = d._doc.undo_depth
    was = d.world_point(arm)
    drag_part(arm, (15, 0, 4), (25, 15, 0))
    now = d.world_point(arm)
    p = position()
    check("the drag moved it", math.dist(now, was) > 10, (was, now))
    check("pending after a drag", p["pending"] and p["moved"] == [arm], p)
    check("nothing stored: no undo step", d._doc.undo_depth == depth, (depth, d._doc.undo_depth))
    check("d.position_pending says so", d.position_pending and d.position_moved == [arm], d.position_moved)
    check("Capture Position enabled", enabled("capture_position"))
    check("Revert enabled", enabled("revert_position"))
    r = row(arm)
    check("the browser marks the moved part", r is not None and "Moved" in r["tip"], r)
    check("not the others", "Moved" not in (row(base) or {}).get("tip", ""), row(base))
    check("the Position marker on the timeline", timeline_position() is not None, cc.app.widget_text("timeline"))
    cc.app.screenshot(os.path.join(SHOTS, "capture_pending.png"), -1)   # (the window: the browser's mark, the timeline's)

    # ---- Revert: back.
    cc.app.command("revert_position")
    cc.app.wait(250)
    p = position()
    check("Revert: nothing pending", not p["pending"], p)
    check("Revert: the part back", math.dist(d.world_point(arm), was) < 1e-6, (d.world_point(arm), was))
    check("Revert: greyed out again", not enabled("capture_position") and not enabled("revert_position"))
    check("Revert: the mark gone", "Moved" not in (row(arm) or {}).get("tip", ""), row(arm))
    check("Revert: the timeline's marker gone", timeline_position() is None)
    check("Revert: no undo step", d._doc.undo_depth == depth)

    # ---- Dragged again, then Capture Position.
    drag_part(arm, (15, 0, 4), (25, 15, 0))
    moved_to = d.world_point(arm)
    check("dragged again: pending", position()["pending"])
    cc.app.command("capture_position")
    cc.app.wait(300)
    p = position()
    check("Capture: nothing pending", not p["pending"], p)
    check("Capture: it stays", math.dist(d.world_point(arm), moved_to) < 1e-6, (d.world_point(arm), moved_to))
    check("Capture: one undo step", d._doc.undo_depth == depth + 1 and d._doc.undo_label == "Capture Position",
          (d._doc.undo_depth, d._doc.undo_label))
    check("Capture: greyed out again", not enabled("capture_position") and not enabled("revert_position"))
    check("Capture: the mark gone", "Moved" not in (row(arm) or {}).get("tip", ""), row(arm))
    cc.app.command("undo")
    cc.app.wait(300)
    check("undo after Capture: back where it was", math.dist(d.world_point(arm), was) < 1e-6, d.world_point(arm))
    check("undo after Capture: nothing pending", not position()["pending"])

    # ---- A jog: pending; Ctrl+Z takes it back; jogged again and captured.
    cc.app.select([{"kind": "reference", "id": "joint:" + hinge}])
    cc.app.wait(200)
    check("the hinge's jog shows", ring() is not None, cc.app.ui_state().get("jog"))
    depth = d._doc.undo_depth
    jog_to([10, 25, 40])
    v = d.joint_value("Hinge")
    check("jogged", abs(v - 40) < 1e-6, v)
    check("a jog is pending, not stored", position()["pending"] and position()["moved"] == [lever] and d._doc.undo_depth == depth,
          (position(), d._doc.undo_depth, depth))
    check("Capture Position enabled by a jog", enabled("capture_position"))
    cc.app.key("Ctrl+Z")
    cc.app.wait(300)
    check("Ctrl+Z takes the jog back", abs(d.joint_value("Hinge")) < 1e-6 and not position()["pending"], (d.joint_value("Hinge"), position()))
    check("Ctrl+Z undid nothing stored", d._doc.undo_depth == depth, (d._doc.undo_depth, depth))
    jog_to([10, 25, 40])
    jog_to([45, 60])
    check("jogged twice", abs(d.joint_value("Hinge") - 60) < 1e-6, d.joint_value("Hinge"))
    cc.app.key("Ctrl+Z")
    cc.app.wait(300)
    check("Ctrl+Z: the last jog only", abs(d.joint_value("Hinge") - 40) < 1e-6 and position()["pending"], (d.joint_value("Hinge"), position()))
    cc.app.command("capture_position")
    cc.app.wait(300)
    check("the jog captured", abs(d.joint_value("Hinge") - 40) < 1e-6 and not position()["pending"] and d._doc.undo_depth == depth + 1,
          (d.joint_value("Hinge"), position(), d._doc.undo_depth))
    cc.app.select([])
    cc.app.wait(150)

    # ---- The capture is a Position on the timeline (Fusion's).
    cells = timeline_cells()
    check("a Position cell on the timeline", "Position1" in [c["name"] for c in cells], [c["name"] for c in cells])
    check("d.timeline() has it as a position", any(t[0] == "Position1" and t[1] == "position" for t in d.timeline()), d.timeline())
    cell = next(c for c in cells if c["name"] == "Position1")
    cc.app.modals()
    cc.app.mouse("double", cell["x"], cell["y"], widget="timeline")
    cc.app.wait(200)
    asked = cc.app.modals()
    check("double-clicked: it says what it moves", any(m["title"] == "Position1" for m in asked), asked)
    check("the hinge in it", any("Hinge" in json.dumps(m) for m in asked if m["title"] == "Position1"), asked)
    d.rollback("Hinge")
    cc.app.wait(250)
    check("rolled back before it: the lever as before it", abs(d.joint_value("Hinge")) < 1e-6, d.joint_value("Hinge"))
    d.rollback(None)
    cc.app.wait(250)
    check("rolled forward: where it was captured", abs(d.joint_value("Hinge") - 40) < 1e-6, d.joint_value("Hinge"))
    d.suppress("Position1")
    cc.app.wait(250)
    check("suppressed: as before it", abs(d.joint_value("Hinge")) < 1e-6, d.joint_value("Hinge"))
    d.undo()
    cc.app.wait(250)
    check("unsuppressed (undo): back", abs(d.joint_value("Hinge") - 40) < 1e-6, d.joint_value("Hinge"))

    # ---- Revert after every kind of move: back where the Position has it.
    def reverted(what):
        check(what + ": pending", position()["pending"], position())
        cc.app.command("revert_position")
        cc.app.wait(250)
        check(what + ": Revert puts it back", abs(d.joint_value("Hinge") - 40) < 1e-6 and not position()["pending"],
              (d.joint_value("Hinge"), position()))

    d.drive("Hinge", 75, commit=False)
    cc.app.wait(150)
    reverted("d.drive(commit=False)")
    cc.app.command("drive_joints")
    cc.app.wait(60)
    cc.app.set_widget("drive:value", "110 deg")
    cc.app.key("Return", widget="drive:value")
    cc.app.wait(150)
    check("Drive Joints drove it", abs(d.joint_value("Hinge") - 110) < 1e-6, d.joint_value("Hinge"))
    cc.app.mouse("click", 5, 5, widget="drive:close")
    cc.app.wait(60)
    reverted("Drive Joints")
    cc.app.play("Hinge", from_=40, to=160, duration=0.3)
    cc.app.wait(100)
    reverted("cc.app.play")
    cc.app.select([{"kind": "reference", "id": "joint:" + hinge}])
    cc.app.wait(200)
    jog_to([45, 60, 75])
    cc.app.select([])
    cc.app.wait(100)
    reverted("a jog")
    arm_was = d.world_point(arm)
    drag_part(arm, (15, 0, 4), (10, 10, 0))
    check("a drag: pending", position()["pending"] and math.dist(d.world_point(arm), arm_was) > 1, position())
    # Revert from the Position marker's right-click on the timeline.
    mark = timeline_position()
    from cleancad import _native
    cc.app.next_menu("Revert")
    _native.app_widget_input("timeline", "context", float(mark["x"]), float(mark["y"]), "", "")
    cc.app.wait(250)
    check("a drag: the marker's Revert puts it back", not position()["pending"] and math.dist(d.world_point(arm), arm_was) < 1e-6,
          (position(), d.world_point(arm), arm_was))

    # ---- A view saved (and other ops that change nothing placed) keeps what's pending (finding 26).
    d.drive("Hinge", 95, commit=False)
    cc.app.wait(150)
    cc.app.save_view("tmp")
    cc.app.wait(150)
    check("a view saved: still pending", position()["pending"] and abs(d.joint_value("Hinge") - 95) < 1e-6, (position(), d.joint_value("Hinge")))
    check("and the view is there", any(v["name"] == "tmp" for v in d.named_views), d.named_views)
    cc.app.view("tmp")
    cc.app.wait(150)
    d.delete_view("tmp")
    cc.app.wait(150)
    check("the view deleted: still pending", position()["pending"] and abs(d.joint_value("Hinge") - 95) < 1e-6, (position(), d.joint_value("Hinge")))
    check("the browser still marks it", "Moved" in (row(lever) or {}).get("tip", ""), row(lever))
    cc.app.command("capture_position")
    cc.app.wait(300)
    check("captured again: Position2", [p["name"] for p in d.positions][-1:] == ["Position2"], d.positions)
    check("held at 95", abs(d.joint_value("Hinge") - 95) < 1e-6, d.joint_value("Hinge"))

    # ---- Something that needs the positions: the question.
    was = d.world_point(arm)
    drag_part(arm, (15, 0, 4), (20, -10, 0))
    check("pending before the joint", position()["pending"])
    cc.app.next_answer("revert")
    d.param("gap", "3 mm")
    cc.app.wait(200)
    check("answered Revert: the part back", math.dist(d.world_point(arm), was) < 1e-6 and not position()["pending"], d.world_point(arm))
    check("and what was asked for is done", "gap" in d.params, d.params)
    drag_part(arm, (15, 0, 4), (20, -10, 0))
    moved_to = d.world_point(arm)
    cc.app.next_answer("capture")
    n = d._doc.undo_depth
    d.joint("Pin", "revolute", a=(base, d.origin(point=(30, 20, 6))), b=(arm, d.origin(point=(0, 0, 0))))
    cc.app.wait(200)
    check("answered Capture: two undo steps, the capture first", d._doc.undo_depth == n + 2, (n, d._doc.undo_depth))
    check("answered Capture: the joint made", any(j["name"] == "Pin" for j in d.joints), d.joints)
    d.undo()
    cc.app.wait(200)
    check("undo: the joint gone, the capture kept", math.dist(d.world_point(arm), moved_to) < 1e-6 and
          not any(j["name"] == "Pin" for j in d.joints), d.world_point(arm))
    d.undo()
    cc.app.wait(200)
    # Not answered: the question comes up (here it closes itself) and the moves are captured.
    cc.app.modals()
    drag_part(arm, (15, 0, 4), (20, -10, 0))
    check("pending again", position()["pending"])
    n = d._doc.undo_depth
    d.joint("Pin2", "revolute", a=(base, d.origin(point=(30, 20, 6))), b=(arm, d.origin(point=(0, 0, 0))))
    cc.app.wait(200)
    asked = cc.app.modals()
    check("the question came up", any(m["title"] == "Capture Position" for m in asked), asked)
    check("closed unanswered: captured", d._doc.undo_depth == n + 2 and not position()["pending"], (n, d._doc.undo_depth, position()))
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
print("RESULT", {"checks": len(checks), "failed": failed, "ok": not failed})
cc.app.quit()

# The assembly in the window: the browser's tree, dragging, joints, drive: run with
#   cleancad --no-recover --size 1400x900 --python tests/app/assemble_ui.py
# Prints RESULT {..., "ok": ...}; a picture goes in CLEANCAD_SHOTS when it's set.
import json
import os
import traceback

import cleancad as cc

checks = {}
SHOTS = os.environ.get("CLEANCAD_SHOTS")


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def tree():
    """The browser's rows: (depth, name)."""
    out = []
    for line in cc.app.widget_text("browser:tree").splitlines():
        cells = line.split("\t")
        out.append((int(cells[0]), cells[1]))
    return out


def part(d, name, x0, x1, h=10):
    p = d.component(name)
    s = d.sketch(name + "_s", "XY")
    s.rect((x0, -10), (x1, 10))
    s.circle(((x0 + x1) / 2, 0), d="6 mm")
    d.extrude(name + "_e", s, "%g mm" % h)
    d.activate()
    return p


def world_x(d, path):
    return d.world(path)[3]


def run():
    d = cc.Design("assemble")
    base = part(d, "Base", -40, -10)
    arm = part(d, "Arm", 20, 60, 5)
    d.errors
    cc.app.hide("sketches")
    cc.app.view("top")
    cc.app.wait(80)

    # ---- the tree
    names = [n for _, n in tree()]
    check("occurrences in the tree", any("Base" in n for n in names) and any("Arm" in n for n in names), names)
    t = tree()
    i = next(k for k, (_, n) in enumerate(t) if "Arm" in n)
    check("its body under it", t[i + 1][0] == t[i][0] + 1 and t[i + 1][1].startswith("Body"), t[i:i + 3])
    # Its eye hides its bodies, not the other's.
    key = "occurrence:" + str(arm)
    body_arm = d.faces(d.bodies[1]["name"], occurrence=arm).first["body"]
    cc.app.hide(key)
    cc.app.wait(30)
    x, y = cc.app.project((40, 5, 5))
    check("an occurrence's eye hides it", cc.app.pick(x, y) is None, cc.app.pick(x, y))
    cc.app.show(key)
    cc.app.wait(30)
    check("and shows it", cc.app.pick(x, y) is not None)

    # New Component: active, and what's outside it stands back.
    n = len(d.occurrences)
    cc.app.command("new_component")
    d.errors
    cc.app.wait(30)
    check("New Component", len(d.occurrences) == n + 1, d.occurrences[-1:])
    check("it's active", d.active_component, d.active_component)
    d.activate()
    d.errors

    # ---- dragging: a free one moves with the mouse; one undo step.
    d.errors
    x0 = world_x(d, arm)
    a = cc.app.project((40, 5, 5))
    b = cc.app.project((55, 5, 5))
    cc.app.mouse("move", a[0], a[1])
    cc.app.mouse("press", a[0], a[1])
    cc.app.mouse("drag", a[0] + (b[0] - a[0]) / 2, a[1])
    cc.app.wait(20)
    cc.app.mouse("drag", b[0], b[1])
    cc.app.wait(20)
    cc.app.mouse("release", b[0], b[1])
    d.errors
    cc.app.wait(40)
    check("a drag moves it", abs(world_x(d, arm) - x0 - 15) < 0.5, world_x(d, arm) - x0)
    check("no selection box", cc.app.selection() == [], cc.app.selection())
    d.undo()
    d.errors
    cc.app.wait(30)
    check("one undo", abs(world_x(d, arm) - x0) < 1e-6, world_x(d, arm) - x0)
    # A click, not a drag, still selects.
    cc.app.mouse("move", a[0], a[1])
    cc.app.mouse("click", a[0], a[1])
    cc.app.wait(20)
    check("a click selects", len(cc.app.selection()) == 1 and cc.app.selection()[0].get("occurrence") == str(arm), cc.app.selection())
    cc.app.select([])

    # Ground: a drag can't move it.
    d.ground(base, True)
    d.errors
    g0 = d.world(base)[3]
    a2 = cc.app.project((-25, 5, 10))
    cc.app.mouse("move", a2[0], a2[1])
    cc.app.mouse("press", a2[0], a2[1])
    cc.app.mouse("drag", a2[0] + 60, a2[1])
    cc.app.wait(20)
    cc.app.mouse("release", a2[0] + 60, a2[1])
    d.errors
    cc.app.wait(30)
    check("a grounded one stays", abs(d.world(base)[3] - g0) < 1e-6, d.world(base)[3] - g0)

    # ---- the Joint dialog: the J key; the arm's hole onto the base's.
    cc.app.key("J")
    cc.app.wait(40)
    check("J opens it", cc.app.visible_widget("command:component_1"))
    # The first selection moves: the arm's bottom face around its hole...
    cc.app.view("top")
    cc.app.wait(30)
    rim_arm = cc.app.project((40, 3, 5))
    cc.app.mouse("move", rim_arm[0], rim_arm[1])
    cc.app.mouse("click", rim_arm[0], rim_arm[1])
    cc.app.wait(30)
    rim_base = cc.app.project((-25, 3, 10))
    cc.app.mouse("move", rim_base[0], rim_base[1])
    cc.app.mouse("click", rim_base[0], rim_base[1])
    cc.app.wait(60)
    cc.app.set_widget("command:motion", "Revolute")
    cc.app.wait(60)
    if SHOTS:
        cc.app.screenshot(os.path.join(SHOTS, "assemble_joint.png"), -1)
    cc.app.key("Return", widget="command:motion")
    d.errors
    cc.app.wait(80)
    joints = [f for f in d.timeline() if f[1] == "joint"]
    check("a joint made", len(joints) == 1 and joints[0][2] in ("ok", "warning"), d.timeline())
    pos = d.world_point(arm, (40, 0, 5))
    check("the arm's hole on the base's", abs(pos[0] + 25) < 1e-3 and abs(pos[1]) < 1e-3 and abs(pos[2] - 10) < 1e-3, pos)
    jname = joints[0][0]

    # ---- Drive Joints: the arm turns about the hole.
    cc.app.view("top")
    cc.app.wait(40)
    cc.app.command("drive_joints")
    cc.app.wait(30)
    check("Drive Joints opens", cc.app.visible_widget("drive:panel"))
    check("it knows the joint", cc.app.widget_text("drive:value").endswith("deg"), cc.app.widget_text("drive:value"))
    check("and its value", cc.app.widget_text("drive:which") == "rotation" and cc.app.widget_text("drive:joint") == jname, (cc.app.widget_text("drive:which"), cc.app.widget_text("drive:joint")))
    cc.app.set_widget("drive:value", "90 deg")
    cc.app.key("Return", widget="drive:value")
    d.errors
    cc.app.wait(50)
    check("a value drives it", abs(d.joint_value(jname) - 90) < 1e-6, (d.joint_value(jname), cc.app.widget_text("drive:status"), d.joints))
    check("still open", cc.app.visible_widget("drive:panel"))
    # Play it through.
    cc.app.set_widget("drive:from", "0")
    cc.app.set_widget("drive:to", "180")
    cc.app.set_widget("drive:seconds", "0.3")
    cc.app.mouse("click", 5, 5, widget="drive:play")
    for _ in range(60):
        cc.app.wait(25)
        if cc.app.play_stats().get("done"):
            break
    stats = cc.app.play_stats()
    check("it plays", stats.get("done") and stats.get("frames", 0) > 0, {k: stats.get(k) for k in ("done", "frames")})
    cc.app.mouse("click", 5, 5, widget="drive:close")
    cc.app.wait(30)
    check("closes", not cc.app.visible_widget("drive:panel"))
    # A drag now turns it about the joint: its hole stays, however far the mouse goes.
    d.drive(jname, 0)
    d.errors
    cc.app.wait(40)
    tip = d.world_point(arm, (58, 0, 5))   # (past the end of the base it's flush with)
    a3 = cc.app.project(tuple(tip))
    b3 = cc.app.project((tip[0], tip[1] + 30, tip[2]))
    cc.app.mouse("move", a3[0], a3[1])
    cc.app.mouse("press", a3[0], a3[1])
    cc.app.mouse("drag", b3[0], b3[1])
    cc.app.wait(20)
    cc.app.mouse("release", b3[0], b3[1])
    d.errors
    cc.app.wait(40)
    pos = d.world_point(arm, (40, 0, 5))
    check("dragged about the joint: its centre stays", abs(pos[0] + 25) < 1e-3 and abs(pos[1]) < 1e-3, pos)
    check("and it turned", abs(d.joint_value(jname)) > 1, (d.joint_value(jname), d.joints))
    check("a drag is pending (Fusion's: Capture Position keeps it)", d.position_pending, d.position_moved)
    d.capture_position()

    # ---- a joint's dialog edits it (double-click on the timeline's way in)
    # As-built, rigid group, motion link.
    third = part(d, "Lever", 60, 80, 5)
    d.errors
    cc.app.wait(40)
    d.joint("J2", "revolute", a=(d.faces(d.bodies[0]["name"], occurrence=base).type("cylinder").first), b=d.faces(d.bodies[2]["name"], occurrence=third).type("cylinder").first)
    d.errors
    cc.app.wait(40)
    cc.app.command("motion_link")
    cc.app.wait(30)
    check("Motion Link opens", cc.app.visible_widget("link:panel"))
    cc.app.set_widget("link:ratio", "2")
    cc.app.key("Return", widget="link:panel")
    d.errors
    cc.app.wait(40)
    links = [f for f in d.timeline() if f[1] == "motion_link"]
    check("a link made", len(links) == 1, d.timeline())
    if links:
        d.undo()
        cc.app.preferences("Keybindings")
        cc.app.set_widget("keybindings:search", "activity/confirm")
        cc.app.click_row("keybindings:tree", "activity/confirm")
        cc.app.set_widget("keybindings:primary", "Alt+Return")
        cc.app.set_widget("keybindings:alternate", "")
        cc.app.mouse("click", 5, 5, widget="keybindings:apply")
        cc.app.key("Escape", widget="preferences")
        cc.app.command("motion_link")
        cc.app.set_widget("link:ratio", "2")
        cc.app.key("Alt+Return", widget="link:panel")
        d.errors
        check("a remapped Confirm makes the link too", len([f for f in d.timeline() if f[1] == "motion_link"]) == 1)

    # A section and a measure of a moved occurrence.
    m = d.measure(d.faces(d.bodies[0]["name"], occurrence=base).normal("+Z").max("Z").first)
    check("measure goes on working", m["type"] == "plane")

    # ---- saved, with the tree.
    path = os.path.join(os.environ.get("TEMP", "/tmp"), "cc_assemble.ccd")
    d.save(path)
    d2 = cc.open(path)
    d2.errors
    cc.app.wait(60)
    check("saved, the tree's still there", any("Arm" in n for _, n in tree()), tree())


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

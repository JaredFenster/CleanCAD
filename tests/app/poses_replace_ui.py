"""Named poses and Replace Component in the window.

  - Poses: an assembly with parts placed has a Poses folder in the browser; ASSEMBLE > Save Pose (cc.app.next_answer: its
    name) and the folder's right-click Save Pose... each keep where everything stands as a row; double-clicking a row
    switches to it; its right-click Switch to Pose / Update from Current / Rename / Delete; undo takes each back.
  - Replace Component: an occurrence's right-click in the browser, the marking menu on a body of it and the ASSEMBLE
    command (on the selected one) ask for a file (cc.app.next_file) and, placed more than once, whether all of them
    (cc.app.next_answer "all" | "one"); the occurrence shows the other design, its name and place kept; one undo step.

QT_QPA_PLATFORM=offscreen CLEANCAD_TEST_MODALS=1 cleancad --no-recover --size 1400x900 --python tests/app/poses_replace_ui.py
(prints RESULT {..., "ok": ...})
"""
import math
import os
import tempfile
import traceback

import cleancad as cc

checks = []
failed = []


def check(name, ok, detail=""):
    checks.append(name)
    print("CHECK", name, bool(ok), "" if ok else detail, flush=True)
    if not ok:
        failed.append({"check": name, "detail": str(detail)})


def rows():
    return cc.app.rows("browser:tree")


def row(key):
    return next((r for r in rows() if r["key"] == key), None)


def wait_for(fn, ms=8000):
    for _ in range(ms // 50):
        if fn():
            return True
        cc.app.wait(50)
    return fn()


def part(folder, name, w, h, t):
    p = cc.Design(name, show=False)
    s = p.sketch("s", "XY")
    s.rect((0, 0), (w, h))
    p.extrude("E", s, t)
    p.bodies
    path = os.path.join(folder, name + ".ccd")
    p.save(path)
    return path


def names_of(d, path):
    return next((o["name"] for o in d.occurrences if o["path"] == path), "")


def volume_of(d, path):
    """What the occurrence shows: its component's bodies (an assembly lists a component's bodies once, by owner)."""
    comp = next((o.get("component") for o in d.occurrences if o["path"] == path), None)
    return sum(b["volume"] for b in d.bodies if b.get("owner") == comp)


try:
    folder = tempfile.mkdtemp()
    small = part(folder, "Small", 20, 10, 5)     # 1000 mm3
    big = part(folder, "Big", 30, 20, 10)        # 6000 mm3
    other = part(folder, "Other", 10, 10, 10)    # 1000 mm3, another shape

    a = cc.Design("Rig", kind="assembly")
    q1 = a.insert_design(small, transform=(0, 0, 0), grounded=True)
    q2 = a.insert_design(small, transform=(0, 40, 0))
    q3 = a.insert_design(big, transform=(60, 0, 0))
    cc.app.view("top")
    cc.app.fit()
    cc.app.wait(400)
    p1, p2, p3 = str(q1), str(q2), str(q3)
    check("three placed", len(a.occurrences) == 3, a.occurrences)

    # ---- Poses
    check("the Poses folder", row("poses") is not None, [r["key"] for r in rows()])
    specs = {r["id"]: r for r in cc.app.command_specs()}
    check("Save Pose and Replace Component are commands", "save_pose" in specs and "replace_component" in specs,
          [k for k in specs if "pose" in k or "replace" in k])
    depth = a._doc.undo_depth
    cc.app.next_answer("Closed")
    cc.app.command("save_pose")
    cc.app.wait(200)
    check("Save Pose keeps one, named as answered", [p["name"] for p in a.poses] == ["Closed"], a.poses)
    check("one undo step", a._doc.undo_depth == depth + 1, (depth, a._doc.undo_depth))
    check("its row in the folder", row("pose:Closed") is not None, [r["key"] for r in rows()])
    a.move_occurrence(p2, x=0, y=90, z=0)
    cc.app.wait(200)
    cc.app.next_answer("Open")
    cc.app.context_menu("browser:tree", row="poses", entry="Save Pose...")
    cc.app.wait(300)
    check("the folder's Save Pose... keeps another", [p["name"] for p in a.poses] == ["Closed", "Open"], a.poses)
    cc.app.double_click_row("browser:tree", "pose:Closed")
    cc.app.wait(1200)   # (it moves there for a moment, then lands)
    check("double-clicked: switched to it", math.dist(a.world_point(p2), (0, 40, 0)) < 1e-6, a.world_point(p2))
    cc.app.context_menu("browser:tree", row="pose:Open", entry="Switch to Pose")
    cc.app.wait(1200)
    check("Switch to Pose: back to Open", math.dist(a.world_point(p2), (0, 90, 0)) < 1e-6, a.world_point(p2))
    a.move_occurrence(p2, x=10, y=90, z=0)
    cc.app.context_menu("browser:tree", row="pose:Open", entry="Update from Current")
    cc.app.wait(300)
    a.pose("Closed")
    cc.app.double_click_row("browser:tree", "pose:Open")
    cc.app.wait(1200)
    check("Update from Current kept the new place", math.dist(a.world_point(p2), (10, 90, 0)) < 1e-6, a.world_point(p2))
    # Rename: as the row's edit does it (the browser's itemChanged), through the op.
    a.rename_pose("Open", "Wide")
    cc.app.wait(200)
    check("renamed: the row follows", row("pose:Wide") is not None and row("pose:Open") is None, [r["key"] for r in rows()])
    n = a._doc.undo_depth
    cc.app.context_menu("browser:tree", row="pose:Wide", entry="Delete")
    cc.app.wait(200)
    check("Delete: gone", [p["name"] for p in a.poses] == ["Closed"] and row("pose:Wide") is None, a.poses)
    a.undo()
    cc.app.wait(200)
    check("undo: back", [p["name"] for p in a.poses] == ["Closed", "Wide"], a.poses)
    offered = [i["text"] for i in cc.app.context_menu("browser:tree", row="pose:Closed")]
    check("a pose's menu", offered[:2] == ["Switch to Pose", "Update from Current"] and "Rename" in offered and "Delete" in offered, offered)
    offered = [i["text"] for i in cc.app.context_menu("browser:tree", row="occurrence:" + p2)]
    check("an occurrence's menu has Replace Component...", "Replace Component..." in offered, offered)

    # ---- Replace Component from the browser: just this one.
    a.pose("Closed")
    cc.app.wait(200)
    v_small = volume_of(a, p2)
    check("Small placed: 1000 mm3", abs(v_small - 1000) < 1, v_small)
    n = a._doc.undo_depth
    cc.app.next_file(other)
    cc.app.next_answer("one")
    cc.app.context_menu("browser:tree", row="occurrence:" + p2, entry="Replace Component...")
    wait_for(lambda: any("Other" in c["name"] for c in a.components))
    a.bodies
    names = {o["path"]: o["name"] for o in a.occurrences}
    comps = [c["name"] for c in a.components]
    check("replaced: the Other design's component is here", any("Other" in c for c in comps), comps)
    check("its place kept", math.dist(a.world_point(p2), (0, 40, 0)) < 1e-6, a.world_point(p2))
    check("the other Small kept", names.get(p1, "").startswith("Small"), names)
    said = cc.app.widget_text("prompt:text")
    check("said so", "Replaced" in said, said)
    check("one undo step", a._doc.undo_depth == n + 1, (n, a._doc.undo_depth))
    a.undo()
    cc.app.wait(300)
    check("undo: Small again", names_of(a, p2).startswith("Small") and abs(volume_of(a, p2) - 1000) < 1, (names_of(a, p2), volume_of(a, p2)))

    # ---- From the marking menu on a body of it: all of them.
    comp1 = next(o["component"] for o in a.occurrences if o["path"] == p1)
    cc.app.select([{"kind": "body", "body": next(b["id"] for b in a.bodies if b.get("owner") == comp1), "occurrence": p1, "index": 0}])
    cc.app.wait(150)
    at = cc.app.project(tuple(a.world_point(p1, (10, 5, 5))))
    cc.app.next_file(big)
    cc.app.next_answer("all")
    cc.app.mouse("press", at[0], at[1], button="right")
    cc.app.wait(150)
    text = cc.app.widget_text("marking:menu")
    check("the marking menu offers Replace Component...", "Replace Component..." in text, text)
    # (A row of its list: 26 tall, from 127 below the menu's middle; released on the spot it stays open to click on.)
    listed = [line.split("	")[1] for line in text.splitlines() if line.removeprefix("> ").startswith("list	")]
    mid = next(tuple(int(v) for v in line.split("	")[1].split(",")) for line in text.splitlines() if line.startswith("middle	"))
    cc.app.mouse("release", at[0], at[1], button="right")
    cc.app.wait(40)
    i = listed.index("Replace Component...")
    cc.app.mouse("move", mid[0], mid[1] + 127 + 26 * i + 13, widget="marking:menu")
    cc.app.mouse("press", mid[0], mid[1] + 127 + 26 * i + 13, widget="marking:menu")
    cc.app.wait(80)
    ok = wait_for(lambda: abs(volume_of(a, p1) - 6000) < 1 and abs(volume_of(a, p2) - 6000) < 1)
    check("every Small replaced by Big", ok, (volume_of(a, p1), volume_of(a, p2)))
    check("places kept", math.dist(a.world_point(p1), (0, 0, 0)) < 1e-6 and math.dist(a.world_point(p2), (0, 40, 0)) < 1e-6,
          (a.world_point(p1), a.world_point(p2)))
    a.undo()
    cc.app.wait(300)
    cc.app.select([])

    # ---- The ASSEMBLE command, on the browser's selected row; nothing selected: it says what to select.
    cc.app.status("")
    cc.app.command("replace_component")
    cc.app.wait(150)
    said = cc.app.widget_text("prompt:text")
    check("nothing selected: it says to select one", "select" in said.lower(), said)
    # A body of it selected in the view: the command takes its occurrence.
    comp3 = next(o["component"] for o in a.occurrences if o["path"] == p3)
    cc.app.select([{"kind": "body", "body": next(b["id"] for b in a.bodies if b.get("owner") == comp3), "occurrence": p3, "index": 0}])
    cc.app.wait(100)
    n = a._doc.undo_depth
    cc.app.next_file(other)
    cc.app.command("replace_component")
    ok = wait_for(lambda: abs(volume_of(a, p3) - 1000) < 1)
    check("the command replaced the selected one", ok and a._doc.undo_depth == n + 1, (volume_of(a, p3), n, a._doc.undo_depth))
    check("placed once: nothing asked", not any(m["title"] == "Replace Component" for m in cc.app.modals()))
    cc.app.select([])
    cc.app.modals()
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
print("RESULT", {"checks": len(checks), "failed": failed, "ok": not failed})
cc.app.quit()

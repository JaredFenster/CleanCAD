"""The selection model (SolidCraft's): Shift adds, Ctrl toggles; a click again on the spot takes the next thing there;
holding still brings up Select Other (and the right-click menu's entry does too); a double-click on an edge takes its
tangent chain; a box with nothing open takes bodies; a right-click selects what's under it first; Esc backs out a layer
at a time.

cleancad --no-recover --size 1400x900 --python tests/app/select_cycle_ui.py
"""
import json
import traceback

import cleancad as cc

checks = []


def check(name, ok, info=""):
    checks.append((name, bool(ok), info))
    print(("ok   " if ok else "FAILED ") + name + ("  " + str(info) if info and not ok else ""), flush=True)


def at(p, dx=0, dy=0):
    x, y = cc.app.project(p)
    return x + dx, y + dy


def sel():
    return [(s["kind"], s.get("index", -1)) if s["kind"] != "reference" else ("reference", s["id"]) for s in cc.app.selection()]


def key_of(h):
    return ("reference", h["id"]) if h["kind"] == "reference" else (h["kind"], h.get("index", -1))


def scenario():
    d = cc.Design("cycle")
    d.box("A", 40, 40, 10)
    assert not d.errors, d.errors
    lo, hi = d.bodies[0]["bbox"]
    z = hi[2]
    cc.app.command("snap_to_grid")
    cc.app.view("iso", zoom=1.4)
    cc.app.select([])
    face = at((4, 4, z))
    side = at((4, lo[1], z / 2))   # the front face
    edge = at((0, lo[1], z), 0, -2)

    # ---- Shift adds (again: still there), Ctrl toggles.
    cc.app.mouse("click", *face)
    cc.app.mouse("click", *side, modifiers="shift")
    check("Shift adds", len(sel()) == 2, sel())
    cc.app.mouse("click", *side, modifiers="shift")
    check("Shift on one already in keeps it", len(sel()) == 2, sel())
    cc.app.mouse("click", *side, modifiers="ctrl")
    check("Ctrl takes it out", len(sel()) == 1, sel())
    cc.app.mouse("click", *side, modifiers="ctrl")
    check("Ctrl puts it back", len(sel()) == 2, sel())
    cc.app.mouse("click", 20, 20)
    check("a click on nothing clears", sel() == [], sel())

    # ---- Click again on the spot: the next of Select Other's list there.
    order = [key_of(h) for h in cc.app.pick_list(*edge, mode="other")]
    check("Select Other's list near an edge: the edge, then the face(s), the body", len(order) >= 3 and order[0][0] == "edge" and
          ("body", -1) in order, order)
    cc.app.mouse("click", *edge)
    first = sel()
    cc.app.mouse("click", edge[0] + 1, edge[1])
    second = sel()
    cc.app.mouse("click", *edge)
    third = sel()
    check("the first click takes the first", first == [order[0]], (first, order))
    check("again within 4 px: the next", len(order) > 1 and second == [order[1]], (second, order))
    check("and again: the one after", len(order) > 2 and third == [order[2]], (third, order))
    cc.app.mouse("click", edge[0] + 30, edge[1] + 30)
    cc.app.select([])

    # ---- Hold still: Select Other at the cursor; hovering a row shows it; choosing it selects it; Esc closes it.
    cc.app.mouse("move", *edge)
    cc.app.mouse("press", *edge)
    cc.app.wait(750)
    check("held still, Select Other comes up", cc.app.visible_widget("select:other"))
    rows = [r for r in cc.app.widget_text("select:other").splitlines() if r.strip()]
    check("it lists what's there", len(rows) == len(order), rows)
    cc.app.mouse("release", *edge)
    check("its release selected nothing", sel() == [], sel())
    cc.app.set_widget("select:other", 1)
    h = cc.app.hover()
    check("a row under the mouse shows as hovered", h["model"] is not None and key_of(h["model"]) == order[1], (h, order))
    cc.app.key("Return")
    cc.app.wait(50)
    check("choosing a row selects it", sel() == [order[1]], (sel(), order))
    check("and the list is gone", not cc.app.visible_widget("select:other"))
    # Esc: the list first, then the selection.
    cc.app.mouse("press", *edge)
    cc.app.wait(750)
    cc.app.mouse("release", *edge)
    check("up again", cc.app.visible_widget("select:other"))
    cc.app.key("Escape")
    cc.app.wait(50)
    check("Esc closes the list, the selection stays", not cc.app.visible_widget("select:other") and sel() == [order[1]], sel())
    cc.app.key("Escape")
    check("Esc again clears the selection", sel() == [], sel())

    # ---- In a dialog the list feeds its field: Fillet's edges.
    cc.app.command("fillet")
    cc.app.wait(150)
    cc.app.mouse("press", *edge)
    cc.app.wait(750)
    cc.app.mouse("release", *edge)
    rows = [r.removeprefix("> ") for r in cc.app.widget_text("select:other").splitlines() if r.strip()] \
        if cc.app.visible_widget("select:other") else []
    check("in Fillet, the list has only what its field takes (edges, faces; no body)", rows and rows[0].startswith("Edge") and
          all(r.startswith("Edge") or r.startswith("Face") for r in rows), rows)
    if rows:
        cc.app.set_widget("select:other", 0)
        cc.app.key("Return")
        cc.app.wait(100)
    check("a row chosen goes into the field", "1 selected" in (cc.app.widget_text("command:edges_faces") or ""),
          cc.app.widget_text("command:edges_faces"))
    cc.app.key("Escape")
    cc.app.wait(150)
    cc.app.select([])

    # ---- Right-click: selects what's under it first; the menu's Select Other... opens the list.
    cc.app.mouse("press", *side, button="right")
    cc.app.wait(30)
    cc.app.mouse("release", *side, button="right")
    cc.app.wait(30)
    check("a right-click selects what's under it", len(sel()) == 1 and sel()[0][0] == "face", sel())
    menu = cc.app.widget_text("marking:menu") if cc.app.visible_widget("marking:menu") else ""
    check("its menu has Select Other...", "Select Other..." in menu, menu)
    if "Select Other..." in menu:
        # (The list's rows: 26 tall, from 127 below the menu's middle; marking_ui's way.)
        listed = [ln.split("\t")[1] for ln in menu.splitlines() if ln.removeprefix("> ").startswith("list\t")]
        mid = [tuple(int(v) for v in ln.split("\t")[1].split(",")) for ln in menu.splitlines() if ln.startswith("middle\t")][0]
        i = listed.index("Select Other...")
        cc.app.mouse("move", mid[0], mid[1] + 127 + 26 * i + 13, widget="marking:menu")
        cc.app.mouse("press", mid[0], mid[1] + 127 + 26 * i + 13, widget="marking:menu")
        cc.app.wait(50)
        check("which opens the list", cc.app.visible_widget("select:other"))
        cc.app.key("Escape")
    else:
        cc.app.key("Escape", widget="marking:menu")
    cc.app.wait(40)
    # One already in a multi-selection keeps it.
    cc.app.mouse("click", *face)
    cc.app.mouse("click", *side, modifiers="shift")
    cc.app.mouse("press", *side, button="right")
    cc.app.mouse("release", *side, button="right")
    cc.app.wait(30)
    check("a right-click on one of several keeps them all", len(sel()) == 2, sel())
    if cc.app.visible_widget("marking:menu"):
        cc.app.key("Escape", widget="marking:menu")
    cc.app.select([])

    # ---- A box with nothing open takes bodies (left to right: those inside).
    d2 = cc.Design("boxes")
    d2.box("B1", 10, 10, 10, center=(-20, 0))
    d2.box("B2", 10, 10, 10, center=(20, 0))
    cc.app.view("top")
    a, b = at((-30, -10, 10)), at((-10, 10, 10))
    cc.app.mouse("move", *a)
    cc.app.mouse("press", *a)
    cc.app.mouse("move", (a[0] + b[0]) / 2, (a[1] + b[1]) / 2)
    cc.app.mouse("move", *b)
    cc.app.mouse("release", *b)
    got = cc.app.selection()
    check("a box takes the body inside", [s["kind"] for s in got] == ["body"], got)
    # Esc mid-drag drops the box, nothing selected.
    cc.app.select([])
    cc.app.mouse("press", *a)
    cc.app.mouse("move", *b)
    cc.app.key("Escape")
    cc.app.mouse("release", *b)
    check("Esc mid-drag: no box", cc.app.selection() == [], cc.app.selection())

    # ---- Double-click an edge: its tangent chain (a filleted box's top outline: 4 lines and 4 arcs).
    d3 = cc.Design("chain")
    d3.box("C", 40, 40, 10)
    d3.fillet("F", d3.edges().parallel("Z"), "5 mm")
    assert not d3.errors, d3.errors
    lo, hi = d3.bodies[0]["bbox"]
    cc.app.view("iso", zoom=1.3)
    x, y = at((0, lo[1], hi[2]), 0, -2)
    cc.app.select([])
    cc.app.mouse("move", x, y)
    cc.app.mouse("double", x, y)
    got = cc.app.selection()
    check("a double-click on an edge takes its tangent chain", len(got) == 8 and all(s["kind"] == "edge" for s in got), got)
    # A plain box's edge has no tangent neighbours: just itself.
    cc.app.select([])
    d4 = cc.Design("plain")
    d4.box("P", 40, 40, 10)
    lo, hi = d4.bodies[0]["bbox"]
    cc.app.view("iso", zoom=1.3)
    x, y = at((0, lo[1], hi[2]), 0, -2)
    cc.app.mouse("move", x, y)
    cc.app.mouse("double", x, y)
    got = cc.app.selection()
    check("a square edge's chain is itself", len(got) == 1 and got[0]["kind"] == "edge", got)


try:
    scenario()
except Exception:
    traceback.print_exc()
    checks.append(("scenario ran", False, "exception"))
bad = [c for c in checks if not c[1]]
print("RESULT " + json.dumps({"ok": not bad, "passed": len(checks) - len(bad), "failed": [c[0] for c in bad]}), flush=True)
cc.app.quit()

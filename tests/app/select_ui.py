"""Selection modes, selection sets, joint origins and contact sets, as clicked.

cleancad --no-recover --size 1400x900 --python tests/app/select_ui.py
"""
import json
import os
import sys
import traceback

import cleancad as cc

checks = []


def check(name, ok, info=""):
    checks.append((name, bool(ok), info))
    print(("ok   " if ok else "FAILED ") + name + ("  " + str(info) if info and not ok else ""), flush=True)


def drag(points, widget=None):
    x, y = points[0]
    cc.app.mouse("move", x, y)
    cc.app.mouse("press", x, y)
    for px, py in points[1:]:
        cc.app.mouse("move", px, py)
    x, y = points[-1]
    cc.app.mouse("release", x, y)


def names():
    return sorted((s["kind"], s["body"], s.get("index", -1)) for s in cc.app.selection())


def scenario():
    d = cc.Design("select")
    a = d.box("A", 20, 20, 10, center=(-30, 0))
    b = d.box("B", 20, 20, 10, center=(30, 0))
    c = d.box("C", 20, 20, 10, center=(0, 40))
    assert not d.errors, d.errors
    cc.app.view("top")
    cc.app.command("select_body_priority")
    ids = {b_["name"]: b_["id"] for b_ in d.bodies}
    pa = cc.app.project((-30, 0, 10))
    pb = cc.app.project((30, 0, 10))
    pc = cc.app.project((0, 40, 10))

    # ---- Window, as ever.
    cc.app.command("window_selection")
    lo, hi = cc.app.project((-42, -12, 10)), cc.app.project((-18, 12, 10))
    drag([(lo[0], lo[1]), (hi[0], hi[1])])
    check("window selects what's inside", [s["body"] for s in cc.app.selection()] == [ids["Body1"]], cc.app.selection())

    # ---- Freeform: an outline round A and B, not C (which lies above them on the screen).
    cc.app.select([])
    cc.app.command("freeform_selection")
    r = 34
    loop = []
    x0, y0, x1, y1 = pa[0] - r, pa[1] - r, pb[0] + r, pb[1] + r
    for t in range(0, 11):
        loop.append((x0 + (x1 - x0) * t / 10, y0))
    for t in range(0, 11):
        loop.append((x1, y0 + (y1 - y0) * t / 10))
    for t in range(0, 11):
        loop.append((x1 - (x1 - x0) * t / 10, y1))
    for t in range(0, 11):
        loop.append((x0, y1 - (y1 - y0) * t / 10))
    drag(loop)
    got = sorted(s["body"] for s in cc.app.selection())
    check("freeform takes what the outline touches", got == sorted([ids["Body1"], ids["Body2"]]), got)

    # A concave outline: around C and A only, leaving B though it's within the bounding box.
    cc.app.select([])
    cx0, cy0 = pa[0] - r, pc[1] - r
    cx1 = pc[0] + r
    bent = [(cx0, cy0), (cx1, cy0), (cx1, pc[1] + r), (pa[0] + r, pc[1] + r), (pa[0] + r, pa[1] + r), (cx0, pa[1] + r), (cx0, cy0 + 4)]
    fine = []
    for (ax, ay), (bx, by) in zip(bent, bent[1:]):
        for t in range(0, 8):
            fine.append((ax + (bx - ax) * t / 8, ay + (by - ay) * t / 8))
    drag(fine)
    got = sorted(s["body"] for s in cc.app.selection())
    check("freeform's outline isn't just its box", got == sorted([ids["Body1"], ids["Body3"]]), got)

    # ---- Paint: over A and C, not B.
    cc.app.select([])
    cc.app.command("paint_selection")
    drag([(pa[0], pa[1]), (pa[0] + 4, pa[1] - 10), (pc[0], pc[1])])
    got = sorted(s["body"] for s in cc.app.selection())
    check("paint takes what the brush passes over", got == sorted([ids["Body1"], ids["Body3"]]), got)
    drag([(pb[0], pb[1]), (pb[0] + 10, pb[1] + 2)])
    got = sorted(s["body"] for s in cc.app.selection())
    check("a new paint stroke starts again", got == [ids["Body2"]], got)

    # A click still selects one thing in paint mode.
    cc.app.mouse("click", pa[0], pa[1])
    check("a click in paint mode selects one", [s["body"] for s in cc.app.selection()] == [ids["Body1"]])

    # ---- Priority keeps to what it says.
    cc.app.command("window_selection")
    cc.app.command("select_face_priority")
    cc.app.select([])
    cc.app.mouse("click", pa[0], pa[1])
    check("face priority picks a face", [s["kind"] for s in cc.app.selection()] == ["face"], cc.app.selection())
    cc.app.command("select_body_priority")
    cc.app.select([])
    cc.app.mouse("click", pa[0], pa[1])
    check("body priority picks the body", [s["kind"] for s in cc.app.selection()] == ["body"], cc.app.selection())
    cc.app.select([])

    # ---- Selection sets through the panel.
    cc.app.command("selection_sets")
    check("selection sets panel", cc.app.visible_widget("sets:panel"))
    cc.app.mouse("click", pa[0], pa[1])
    cc.app.mouse("click", pb[0], pb[1], modifiers="shift")
    check("the view still selects with it open", len(cc.app.selection()) == 2, cc.app.selection())
    cc.app.set_widget("sets:name", "Pair")
    cc.app.mouse("click", 5, 5, widget="sets:save")
    check("saved a set", [s["name"] for s in d.selection_sets] == ["Pair"], cc.app.widget_text("sets:message"))
    cc.app.select([])
    cc.app.set_widget("sets:list", 0)
    cc.app.mouse("click", 5, 5, widget="sets:select")
    got = sorted(s["body"] for s in cc.app.selection())
    check("a set brings its selection back", got == sorted([ids["Body1"], ids["Body2"]]), got)
    # Saving with nothing selected says so.
    cc.app.select([])
    cc.app.set_widget("sets:name", "Empty")
    cc.app.mouse("click", 5, 5, widget="sets:save")
    check("nothing selected says so", "Select something" in cc.app.widget_text("sets:message"), cc.app.widget_text("sets:message"))
    check("and saves nothing", len(d.selection_sets) == 1)
    # Faces follow the model through an edit.
    d.selection_set("Top", [d.faces("Body1").normal("+Z").first])
    d.edit("A", height=30)
    items = d.selection_set_items("Top")
    check("a set's face follows an edit", len(items) == 1 and items[0]["kind"] == "face", items)
    cc.app.select(items)
    m = d.measure(d.faces("Body1").normal("+Z").first)
    check("still the top face", abs(m["centroid"][2] - 30) < 1e-6, m)
    cc.app.select([])
    cc.app.set_widget("sets:list", 0)
    cc.app.mouse("click", 5, 5, widget="sets:delete")
    check("delete a set", [s["name"] for s in d.selection_sets] == ["Top"], d.selection_sets)
    cc.app.mouse("click", 5, 5, widget="sets:close")
    check("the panel closes", not cc.app.visible_widget("sets:panel"))

    # ---- Joint Origin through its dialog, then a joint using it.
    e = cc.Design("joints")
    pa_ = e.component("Base")
    e.box("BA", 40, 40, 10)
    e.activate()
    e.ground(pa_, True)
    pb_ = e.component("Arm", transform=(100, 0, 0))
    e.box("BB", 10, 10, 10)
    e.activate()
    cc.app.view("home")
    top = cc.app.project((0, 0, 10))
    cc.app.command("joint_origin")
    cc.app.mouse("click", top[0], top[1])
    cc.app.set_widget("command:offset_z", "5 mm")
    cc.app.key("Return")
    jo = e.joint_origins
    check("joint origin made on the picked face", len(jo) == 1 and abs(jo[0]["position"][2] - 15) < 1e-6, (jo, e.errors))
    # The triad is picked as a reference.
    w = jo[0]["world"]
    at = cc.app.project(tuple(w))
    cc.app.command("joint")
    arm = cc.app.project((100, 0, 10))
    cc.app.mouse("click", arm[0], arm[1])      # Component 1: the arm's top
    cc.app.mouse("click", at[0], at[1])        # Component 2: the joint origin
    cc.app.key("Return")
    check("the joint uses the origin", not e.errors and len(e.joints) == 1, (e.errors, e.joints))
    world = e.world_point(pb_, (0, 0, 10))
    check("the arm's top landed on the origin", abs(world[2] - 15) < 1e-3 and abs(world[0]) < 1e-3, world)

    # It renames as any feature.
    e.rename(jo[0]["id"], "Datum")
    check("rename", e.joint_origins[0]["name"] == "Datum")

    # ---- Contact sets: as clicked, a drive stops.
    k = cc.Design("contact")
    wall = k.component("Wall")
    k.box("W", 10, 40, 40, center=(45, 0))
    k.activate()
    k.ground(wall, True)
    block = k.component("Block")
    k.box("B", 10, 10, 10)
    k.activate()
    k.joint("J", "slider", a=(wall, k.origin(point=(0, 0, 5))), b=(block, k.origin(point=(0, 0, 5))), axis="x")
    cc.app.command("enable_contact_sets")
    check("contact sets on", k.contact_enabled)
    r = k.drive("J", 60)
    check("the drive stops at the wall", r["limited"] and abs(r["values"]["slide"] - 35) < 0.1, r)
    cc.app.command("enable_contact_sets")
    check("contact sets off", not k.contact_enabled)
    r = k.drive("J", 60)
    check("and now it goes through", abs(r["values"]["slide"] - 60) < 1e-6, r)


try:
    scenario()
except Exception:
    traceback.print_exc()
    checks.append(("scenario ran", False, "exception"))
bad = [c for c in checks if not c[1]]
print("RESULT " + json.dumps({"ok": not bad, "passed": len(checks) - len(bad), "failed": [c[0] for c in bad]}), flush=True)
cc.app.quit()

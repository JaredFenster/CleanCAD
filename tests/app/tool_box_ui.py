"""Window and crossing selection with a live feature or sketch tool."""
import json
import os
import traceback
import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, bool(ok), "" if ok else detail, flush=True)


def box(a, b, mods="", cancel=False, shot=None):
    start, end = [cc.app.project((*pt, 0)) for pt in (a, b)]
    cc.app.mouse("move", *start)
    cc.app.mouse("press", *start, modifiers=mods)
    cc.app.mouse("drag", *end, modifiers=mods)
    cc.app.wait(80)
    if shot:
        cc.app.screenshot(os.path.join(os.environ["CLEANCAD_SHOTS"], shot+".png"))
    if cancel:
        cc.app.key("Escape")
    cc.app.mouse("release", *end, modifiers=mods)
    cc.app.wait(350)


def top():
    cc.app.view("top")
    cc.app.fit()
    cc.app.wait(400)


def constraints(s, kind):
    return [k["refs"] for k in s._data().get("constraints", []) if k["type"] == kind]


def edges():
    return cc.app.widget_text("command:edges_faces") or ""


try:
    cc.app.projection("orthographic")
    d = cc.Design("Window selection")
    s = d.sketch("Points", "XY")
    row = [s.point(p) for p in [(-22, 15), (1, 13), (21, 16)]]
    column = [s.point(p) for p in [(30, -20), (32, 0), (29, 14)]]
    lines = [s.line((-30, y), (20, y+dy)) for y, dy in [(-5, 1), (-15, -1), (-25, 2)]]
    s.point((-52, -40), hold=True)
    s.point((52, 40), hold=True)
    top()
    cc.app.edit_sketch(s)
    cc.app.wait(500)
    initial = s.points
    cc.app.sketch_tool("horizontal_vertical")
    box((-25, 20), (24, 10), cancel=True)
    check("Escape drops just the box", not constraints(s, "horizontal") and cc.app.ui_state()["sketch_editor"]["tool_on"])
    box((-25, 20), (24, 10), shot="row")
    check("align all three points", len(constraints(s, "horizontal")) == 2 and
          max(s.points[p][1] for p in row) - min(s.points[p][1] for p in row) < 1e-6, s._data())
    check("exclude outside points", all(s.points[p] == initial[p] for p in column))
    d.undo()
    cc.app.wait(250)
    check("one undo restores the entire group", initial == s.points and not constraints(s, "horizontal"))
    cc.app.sketch_tool("select")
    box((26, 18), (35, -23))
    cc.app.sketch_tool("horizontal_vertical")
    cc.app.wait(300)
    check("preselected column is vertical", len(constraints(s, "vertical")) == 2, s.points)
    cc.app.sketch_tool("horizontal_vertical")
    box((24, 0), (16, -29))
    aligned = {pt for refs in constraints(s, "vertical") for pt in refs}
    check("crossing aligns line ends without rotating whole lines", aligned == set(column) | {l.p1 for l in lines}, aligned)
    d.undo()
    cc.app.wait(200)
    cc.app.sketch_tool("parallel")
    box((-13.5, 0), (-13.1, -29))
    check("containment excludes partial lines", not constraints(s, "parallel"))
    box((-13.1, 0), (-13.5, -29))
    check("thin crossing reaches each long segment", len(constraints(s, "parallel")) == 2, s._data())
    cc.app.sketch_tool("circular_pattern")
    cc.app.wait(200)
    box((-34, 0), (23, -30))
    check("pattern lists all three curves", cc.app.visible_widget("command:remove_objects_2")
          and not cc.app.visible_widget("command:remove_objects_3"))
    cc.app.key("Escape")
    cc.app.wait(200)
    cc.app.finish_sketch()
    cc.app.wait(250)

    d = cc.Design("Profile selection")
    s = d.sketch("Regions", "XY")
    for x in (-32, 0, 32):
        s.circle((x, 0), d="16 mm")
    top()
    cc.app.command("extrude")
    cc.app.wait(350)
    box((-43, 12), (12, -12))
    text = cc.app.widget_text("command:profiles_faces")
    check("extrude two of three regions", "2 selected" in text, text)
    cc.app.key("Return")
    cc.app.wait(850)
    check("two bodies from boxed regions", len(d.bodies) == 2, d.errors)

    top()
    cc.app.command("rectangular_pattern")
    cc.app.wait(300)
    box((-42, 12), (12, -12))
    text = cc.app.widget_text("command:objects")
    check("pattern picks two entire bodies", "2 selected" in text, text)
    cc.app.key("Escape")
    cc.app.wait(250)
    cc.app.command("measure")
    cc.app.wait(250)
    cc.app.set_widget("measure:filter", "Body")
    box((-42, 12), (12, -12))
    check("measure two enclosed bodies", cc.app.visible_widget("measure:results") and
          "16.000" in cc.app.widget_text("measure:results"), cc.app.selection())
    cc.app.key("Escape")
    cc.app.wait(250)

    d = cc.Design("Edge selection")
    s = d.sketch("Block", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("Block solid", s, 20)
    top()
    cc.app.command("measure")
    cc.app.wait(250)
    box((11, 2), (6, -2))
    check("measure the two crossed edges", cc.app.visible_widget("measure:results") and
          "20.000" in cc.app.widget_text("measure:results"), cc.app.selection())
    cc.app.key("Escape")
    cc.app.wait(250)
    cc.app.command("select_edge_priority")
    box((11, 2), (6, -2))
    check("general edge selection", len(cc.app.selection()) == 2, cc.app.selection())
    cc.app.command("fillet")
    cc.app.wait(350)
    check("preselection transfers to Fillet", "2 selected" in edges(), edges())
    box((11, 2), (6, -2), "ctrl")
    box((6, 2), (11, -2))
    check("fillet window excludes partial edges", "Select" in edges(), edges())
    box((11, 2), (6, -2), shot="fillet-crossing")
    check("fillet selects exactly two edges through the part", "2 selected" in edges(), edges())
    box((11, 2), (6, -2), "shift")
    check("additive box does not duplicate edges", "2 selected" in edges(), edges())
    box((11, 2), (6, -2), "ctrl")
    check("Ctrl toggles the edges out", "Select" in edges(), edges())
    box((11, 2), (6, -2))
    cc.app.set_widget("command:value_box", "2")
    cc.app.wait(550)
    cc.app.key("Return")
    cc.app.wait(900)
    check("commit both fillets", len(list(d.faces("Body1").type("cylinder"))) == 2, d.errors)
    top()
    t = d.sketch("Projection", "XY")
    t.point((4, 10))
    cc.app.edit_sketch(t)
    cc.app.wait(500)
    cc.app.sketch_tool("project")
    cc.app.wait(250)
    box((11, 3), (6, -1))
    picks = cc.app.ui_state()["sketch_editor"]["project_picks"]
    check("project gathers body edges", len(picks) >= 2 and all("edges" in p for p in picks), picks)
except Exception:
    traceback.print_exc()
    checks["completed"] = False
print("RESULT "+json.dumps(dict(ok=all(checks.values()), checks=len(checks), failed=[k for k,v in checks.items() if not v])))
cc.app.quit()

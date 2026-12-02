"""The Sheet Metal weldment controls and Mold tab, the parts list, as the user reaches them. cleancad --no-recover --size 1400x900 --python <this>"""
import json
import os
import tempfile
import traceback

import cleancad as cc

results = []
OUT = tempfile.mkdtemp()


def check(name, ok, detail=""):
    results.append((name, bool(ok), str(detail)))
    if not ok:
        print("FAILED", name, detail, flush=True)


def click_world(p):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.wait(30)
    cc.app.mouse("click", x, y)
    cc.app.wait(120)


def main():
    pending = cc.app.pending_commands()
    check("nothing on the ribbon is a stub", not pending, pending)

    # A structural member: pick the lines of a sketch, a dialog, OK.
    d = cc.Design("frame")
    s = d.sketch("path", "XY")
    a = s.line((0, 0), (200, 0))
    b = s.line(a.p1, (200, 100))
    c = s.line(b.p1, (0, 100))
    e = s.line(c.p1, a.p0)
    cc.app.wait(200)
    cc.app.show("path")
    cc.app.view("top")
    cc.app.wait(300)
    cc.app.command("structural_member")
    cc.app.wait(150)
    check("the dialog opens", cc.app.visible_widget("command:panel") or cc.app.visible_widget("command:width"))
    for p in ((100, 0, 0), (200, 50, 0), (100, 100, 0), (0, 50, 0)):
        click_world(p)
    cc.app.wait(300)
    check("wall shows for a tube", cc.app.visible_widget("command:wall"))
    check("height doesn't for a square one", not cc.app.visible_widget("command:height"))
    cc.app.set_widget("command:section", "Round Bar")
    cc.app.wait(150)
    check("no wall on a bar", not cc.app.visible_widget("command:wall"))
    cc.app.set_widget("command:section", "Square Tube")
    cc.app.set_widget("command:width", "30 mm")
    cc.app.wait(300)
    cc.app.key("Return")
    cc.app.wait(400)
    check("no errors", not d.errors, d.errors)
    check("four members", len(d.bodies) == 4, [b_["name"] for b_ in d.bodies])
    check("no overlaps at the mitres", d.interference() == [], d.interference())

    # The cut list panel.
    cc.app.command("cut_list")
    cc.app.wait(200)
    check("the cut list opens", cc.app.visible_widget("bom:panel"))
    text = cc.app.widget_text("bom:tree")
    check("it lists them", "Tube 30x30x3" in text, text)
    path = os.path.join(OUT, "cut.csv")
    cc.app.next_file(path)
    cc.app.mouse("click", 5, 5, widget="bom:export")
    cc.app.wait(100)
    check("exports", os.path.exists(path) and "Tube 30x30x3" in open(path, encoding="utf-8").read())
    # It follows the model.
    d.edit(d.timeline()[-1][0], width="20 mm")
    cc.app.wait(300)
    check("it follows", "Tube 20x20x3" in cc.app.widget_text("bom:tree"), cc.app.widget_text("bom:tree"))
    cc.app.mouse("click", 5, 5, widget="bom:close")
    cc.app.wait(100)
    check("closes", not cc.app.visible_widget("bom:panel"))

    # The parts list.
    cc.app.command("parts_list")
    cc.app.wait(200)
    text = cc.app.widget_text("bom:tree")
    check("the parts list", d.bodies[0]["name"] in text, text)
    cc.app.mouse("click", 5, 5, widget="bom:close")
    cc.app.wait(100)

    # A mould tool: the dialog takes a pick of the part.
    m = cc.Design("mould")
    m.box("Part", 40, 30, 20)
    cc.app.wait(300)
    cc.app.view("home")
    cc.app.wait(200)
    cc.app.command("mold_tool")
    cc.app.wait(150)
    click_world((0, 0, 20))
    cc.app.set_widget("command:margin", "10 mm")
    cc.app.wait(300)
    cc.app.key("Return")
    cc.app.wait(400)
    check("mould: no errors", not m.errors, m.errors)
    check("mould: part and two halves", len(m.bodies) == 3, [b_["name"] for b_ in m.bodies])

    # Undercuts.
    u = cc.Design("undercut")
    u.box("B", 40, 40, 40)
    u.plane("P", base="YZ", offset=20)
    q = u.sketch("side", "P")
    q.rect_center((0, 20), 10, 10)
    u.extrude("Pocket", q, 8, op="cut", flip=True)
    cc.app.wait(300)
    check("the pocket cut", not u.errors and abs(u.bodies[0]["volume"] - 63200) < 1e-3, u.errors)
    cc.app.command("undercut_analysis")
    cc.app.wait(300)
    status = cc.app.widget_text("undercut:status")
    check("undercuts found", "<b>5</b>" in status, status)
    check("shown in the view", len(cc.app.selection()) == 5, cc.app.selection())
    cc.app.set_widget("undercut:pull", "X")
    cc.app.wait(300)
    status = cc.app.widget_text("undercut:status")
    check("from the side, none", "<b>0</b>" in status, status)
    check("none selected", len(cc.app.selection()) == 0, cc.app.selection())
    cc.app.mouse("click", 5, 5, widget="undercut:close")
    cc.app.wait(100)
    check("undercut tool closes", not cc.app.visible_widget("undercut:panel"))


try:
    main()
except Exception:
    traceback.print_exc()
    check("ran through", False, traceback.format_exc()[-500:])
ok = all(r[1] for r in results)
print("RESULT", json.dumps({"passed": sum(1 for r in results if r[1]), "total": len(results), "ok": ok}), flush=True)
cc.app.quit()

# The Parameters dialog (Change Parameters), driven as a user would: run with
#   cleancad --no-recover --size 1400x900 --python tests/app/params_ui.py
# Prints RESULT {..., "ok": ...}; a screenshot of the dialog goes where CLEANCAD_PARAMS_SHOT says.
import json
import os
import traceback

import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def rows():
    out = {}
    for line in cc.app.widget_text("params:tree").splitlines():
        cells = line.split("\t")
        if len(cells) > 3 and cells[3]:
            out[cells[3]] = {"what": cells[1], "star": cells[2], "unit": cells[4], "expr": cells[5], "value": cells[6], "comment": cells[7]}
    return out


def message():
    return cc.app.widget_text("params:message")


def size(axis):
    b = d.bodies[0]["bbox"]
    return b[1][axis] - b[0][axis]


def settle():
    d.errors   # (waits for the regeneration)
    cc.app.wait(30)


def run():
    global d
    d = cc.Design("params")
    d.param("w", "40 mm", "plate width")
    d.param("h", "w * 0.6")
    d.param("n", 4)
    d.param("spare", "3 mm")
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), "w", "h")
    d.extrude("plate", s, "5 mm")
    d.fillet("round", d.edges().parallel("Z"), "2 mm")
    settle()

    cc.app.command("change_parameters")
    check("opens", cc.app.visible_widget("params:tree"))
    r = rows()
    check("user parameters listed", all(k in r for k in ("w", "h", "n", "spare")), sorted(r))
    check("user row", r["w"]["what"] == "User Parameter" and r["w"]["unit"] == "mm" and r["w"]["comment"] == "plate width", r["w"])
    check("angle / no units", r["n"]["unit"] == "No Units", r["n"])
    model = [k for k in r if k not in ("w", "h", "n", "spare")]
    check("model parameters listed", len(model) >= 2, model)
    tree = cc.app.widget_text("params:tree")
    check("grouped by feature", any(l.split("\t")[:2] == ["1", "plate"] for l in tree.splitlines()), tree)
    what = {r[k]["what"] for k in model}
    check("model parameters say what they are", "Distance" in what and "Radius" in what, what)
    dist = next(k for k in model if r[k]["what"] == "Distance")
    rad = next(k for k in model if r[k]["what"] == "Radius")

    # An expression edited: the model follows, and it's one undo step.
    vol = d.bodies[0]["volume"]
    cc.app.set_widget("params:tree", "w|Expression|60 mm")
    settle()
    check("expression applies", abs(d.params["w"] - 60) < 1e-9, d.params["w"])
    check("the model follows", d.bodies[0]["volume"] > vol * 1.5, d.bodies[0]["volume"])
    r = rows()
    check("derived value shown", r["h"]["value"].startswith("36"), r["h"])
    d.undo()
    settle()
    r = rows()
    check("undo shows in the dialog", r["w"]["expr"] == "40 mm" and r["h"]["value"].startswith("24"), r["w"])
    d.redo()
    settle()

    # A model parameter: its feature follows.
    cc.app.set_widget("params:tree", dist + "|Expression|w / 4")
    settle()
    check("a model parameter drives its feature", abs(size(2) - 15) < 1e-6, d.bodies[0]["bbox"])

    # A bad expression: refused, said in the dialog, the value stays.
    cc.app.set_widget("params:tree", "w|Expression|nonsense * ")
    cc.app.wait(30)
    check("bad expression refused", bool(message()), message())
    check("bad expression leaves the value", abs(d.params["w"] - 60) < 1e-9, d.params["w"])
    check("bad expression reopens the editor as typed", cc.app.visible_widget("params:editor") and cc.app.widget_text("params:editor") == "nonsense *")
    cc.app.key("Escape", widget="params:editor")
    cc.app.wait(30)
    check("Escape closes the editor", not cc.app.visible_widget("params:editor"))
    r = rows()
    check("the cell goes back", r["w"]["expr"] == "60 mm", r["w"])
    check("the dialog stays after a refusal", cc.app.visible_widget("params:tree"))

    # A comment.
    cc.app.set_widget("params:tree", "w|Comments|the long side")
    settle()
    check("comment", rows()["w"]["comment"] == "the long side" and not message(), rows()["w"])

    # Add one, by the form.
    cc.app.mouse("click", 5, 5, widget="params:add")
    check("add form opens", cc.app.visible_widget("params:new_name"))
    cc.app.set_widget("params:new_name", "thick")
    cc.app.set_widget("params:new_unit", "mm")
    cc.app.set_widget("params:new_expression", "w / 20")
    cc.app.set_widget("params:new_comment", "wall")
    cc.app.mouse("click", 5, 5, widget="params:new_ok")
    settle()
    r = rows()
    check("added", "thick" in r and r["thick"]["value"].startswith("3") and r["thick"]["comment"] == "wall", r.get("thick"))
    check("add form closes", not cc.app.visible_widget("params:new_name"))
    # A name taken: said, and the form stays.
    cc.app.mouse("click", 5, 5, widget="params:add")
    cc.app.set_widget("params:new_name", "w")
    cc.app.set_widget("params:new_expression", "1 mm")
    cc.app.mouse("click", 5, 5, widget="params:new_ok")
    settle()
    check("a name taken is refused", bool(message()) and cc.app.visible_widget("params:new_name"), message())
    cc.app.set_widget("params:new_name", "")
    cc.app.mouse("click", 5, 5, widget="params:new_ok")
    check("no name is refused", bool(message()) and cc.app.visible_widget("params:new_name"), message())

    # Rename: everything using it follows, a model parameter's too.
    cc.app.set_widget("params:tree", "thick|Name|wall")
    settle()
    r = rows()
    check("renamed", "wall" in r and "thick" not in r, sorted(r))
    cc.app.set_widget("params:tree", "w|Name|width")
    settle()
    r = rows()
    check("rename rewrites expressions", r["h"]["expr"].startswith("width") and r[dist]["expr"].startswith("width"), (r["h"], r[dist]))
    check("rename keeps the feature right", not d.errors, d.errors)
    d.set(width="70 mm")
    settle()
    check("still driven after the rename", abs(size(0) - 70) < 1e-6, d.bodies[0]["bbox"])
    cc.app.set_widget("params:tree", dist + "|Name|plate_depth")
    settle()
    r = rows()
    check("a model parameter renames", "plate_depth" in r and d.timeline()[1][2] == "ok", d.timeline())
    dist = "plate_depth"
    cc.app.set_widget("params:tree", "h|Name|width")
    cc.app.wait(30)
    check("a rename onto a name taken is refused", bool(message()) and "h" in rows(), message())
    cc.app.key("Escape", widget="params:editor")
    cc.app.wait(30)

    # Delete: refused while in use, gone when not; a model parameter can't be.
    cc.app.click_cell("params:tree", "width", "Parameter")
    cc.app.mouse("click", 5, 5, widget="params:delete")
    settle()
    check("in use: refused", "width" in rows() and bool(message()), message())
    cc.app.click_cell("params:tree", "spare", "Parameter")
    cc.app.mouse("click", 5, 5, widget="params:delete")
    settle()
    check("unused: deleted", "spare" not in rows() and not message(), message())
    d.undo()
    settle()
    check("delete undoes", "spare" in rows())

    # Favorites: a star, a group of their own, saved with the design.
    cc.app.click_cell("params:tree", "width", "★")
    settle()
    cc.app.click_cell("params:tree", rad, "★")
    settle()
    tree = cc.app.widget_text("params:tree").splitlines()
    check("favorites first", tree[0].split("\t")[1] == "Favorites" and tree[1].split("\t")[3] == "width", tree[:4])
    check("a favorite also stays in its own group", sum(1 for l in tree if l.split("\t")[3:4] == ["width"]) == 2, None)
    check("the star shows", rows()["width"]["star"] == "★" and rows()["n"]["star"] == "☆", None)
    path = os.path.join(os.environ.get("TEMP", "/tmp"), "params_ui.ccd")
    d.save(path)
    d2 = cc.open(path)
    check("a favorite is saved", [p["name"] for p in d2._definition()["parameters"] if p.get("favorite")] == ["width", rad], d2._definition()["parameters"][:2])
    cc.app.wait(100)
    tree = cc.app.widget_text("params:tree").splitlines()
    check("the dialog follows the document shown", tree[0].split("\t")[1] == "Favorites", tree[:2])
    d = d2

    # Filter.
    cc.app.set_widget("params:filter", "plate_d")
    r = rows()
    check("filter", list(r) == ["plate_depth"], sorted(r))
    cc.app.set_widget("params:filter", "")
    check("filter cleared", len(rows()) >= 5)

    # Clicking a cell edits it; typed keys go there, not to the app's single-key commands; Tab goes on.
    cc.app.click_cell("params:tree", "n", "Expression")
    cc.app.wait(30)
    check("a click opens the editor", cc.app.visible_widget("params:editor") and cc.app.widget_text("params:editor") == "4")
    cc.app.set_widget("params:editor", "5")
    cc.app.key("Tab", widget="params:editor")
    cc.app.wait(50)
    check("Tab commits", abs(d.params["n"] - 5) < 1e-9, d.params["n"])
    check("Tab goes on to the next", cc.app.visible_widget("params:editor") and cc.app.widget_text("params:editor") == "3 mm", cc.app.widget_text("params:editor"))
    # A number alone in a length's expression means its unit, as anywhere a length is typed.
    cc.app.set_widget("params:editor", "7")
    cc.app.key("Return", widget="params:editor")
    settle()
    check("Enter commits", abs(d.params["spare"] - 7) < 1e-9 and not cc.app.visible_widget("params:editor"), (d.params["spare"], message()))
    # Clicking away from a refused value, twice over, lets go of it rather than trapping the cell.
    cc.app.click_cell("params:tree", "n", "Expression")
    cc.app.wait(30)
    cc.app.set_widget("params:editor", "1 +")
    cc.app.key("Return", widget="params:editor")
    cc.app.wait(30)
    check("refused from the editor", cc.app.visible_widget("params:editor") and bool(message()), message())
    cc.app.key("Return", widget="params:editor")
    cc.app.wait(30)
    check("the same refusal twice lets go", not cc.app.visible_widget("params:editor") and rows()["n"]["expr"] == "5", rows()["n"])

    # A model parameter's comment starts as its feature's name: not repeated beside its group.
    check("no comment repeating the feature", rows()[rad]["comment"] == "", rows()[rad])

    # Real clicks on the rows: the row's height and the columns as laid out.
    def click_row(name, x):
        lines = cc.app.widget_text("params:tree").splitlines()
        i = max(n for n, l in enumerate(lines) if l.split("	")[3:4] == [name])
        cc.app.mouse("click", x, 24 * i + 12, widget="params:tree_view")
        cc.app.wait(30)

    click_row("h", 460)   # (Expression)
    check("a real click on an expression edits it", cc.app.visible_widget("params:editor") and cc.app.widget_text("params:editor") == "width * 0.6")
    cc.app.key("Escape", widget="params:editor")
    cc.app.wait(30)
    click_row("h", 235)   # (the star)
    settle()
    check("a real click on a star", rows()["h"]["star"] == "★", rows()["h"])
    click_row("h", 235)
    settle()
    check("and off again", rows()["h"]["star"] == "☆", rows()["h"])
    check("a click on a star opens no editor", not cc.app.visible_widget("params:editor"))

    # An expression's names complete as they're typed; only the word under the cursor is replaced.
    cc.app.click_cell("params:tree", "h", "Expression")
    cc.app.wait(30)
    cc.app.set_widget("params:editor", "2 * ")
    cc.app.key("W", widget="params:editor")
    cc.app.wait(30)
    check("names complete", cc.app.visible_widget("params:completer"), cc.app.widget_text("params:editor"))
    cc.app.key("Escape", widget="params:completer")
    cc.app.wait(30)
    if cc.app.visible_widget("params:editor"):
        cc.app.key("Escape", widget="params:editor")
    cc.app.wait(30)
    check("no edit left open", not cc.app.visible_widget("params:editor"))
    check("the expression unchanged", rows()["h"]["expr"] == "width * 0.6", rows()["h"])

    # A feature renamed: its comment keeps up (so stays hidden), its group shows the new name.
    d.rename("plate", "slab")
    settle()
    check("group follows a feature's rename", any(l.split("	")[:2] == ["1", "slab"] for l in cc.app.widget_text("params:tree").splitlines()))
    check("no stale comment", rows()[dist]["comment"] == "", rows()[dist])

    shot = os.environ.get("CLEANCAD_PARAMS_SHOT")
    if shot:
        cc.app.wait(50)
        cc.app.grab_widget("params:tree", shot)

    cc.app.mouse("click", 5, 5, widget="params:close")
    check("closes", not cc.app.visible_widget("params:tree"))
    cc.app.command("change_parameters")
    check("opens again", cc.app.visible_widget("params:tree") and "width" in rows())
    cc.app.mouse("click", 5, 5, widget="params:close")


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

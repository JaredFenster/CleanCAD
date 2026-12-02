"""Editing a feature from the timeline: its selection box lists what it has, and a pick adds to it (it used to start the
selection again, so the edges it had were lost); a pick of one it has takes that one out. Chamfer, fillet, and a pattern's
features.

    cleancad --no-recover --size 1400x900 --python tests/app/edit_add_ui.py

Prints RESULT {..., "ok": true|false}."""
import json

import cleancad as cc

checks = {}


def rows(key):
    # (Compact fields, SolidCraft's: their picks folded out first.)
    for name in ("edges_faces", "features", "objects"):
        if cc.app.visible_widget("command:%s:list" % name) and not cc.app.visible_widget("command:%s:rows" % name):
            cc.app.mouse("click", 5, 5, widget="command:%s:list" % name)
            cc.app.wait(100)
    n = 0
    while cc.app.visible_widget("command:remove_%s_%d" % (key, n)):
        n += 1
    return n


def click_at(p):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.wait(30)
    cc.app.mouse("click", x, y)
    cc.app.wait(150)


def edit(d, name):
    i = [t[0] for t in d.timeline()].index(name)
    cc.app.mouse("double", 20 + 30 * i, 18, widget="timeline")
    cc.app.wait(400)


try:
    d = cc.Design("edit add")
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), 60, 40)
    d.extrude("Plate", s, 10)
    cc.app.view("iso")
    cc.app.fit()
    cc.app.wait(200)
    top = d.edges().parallel("X").max("Z")
    front, back = top.min("Y").first, top.max("Y").first
    d.chamfer("C", [front], "2 mm")
    v1 = d.volume()
    one = (60 * 40 * 10) - v1   # what one chamfer takes
    # Edit it: the edge it has is listed; the back edge clicked is added; OK: both chamfered.
    edit(d, "C")
    checks["the edited chamfer lists its edge"] = rows("edges") == 1
    click_at((0, 20, 10))   # the back top edge's middle
    checks["a click adds an edge to it"] = rows("edges") == 2
    cc.app.key("Return")
    cc.app.wait(400)
    print("after OK: open", cc.app.visible_widget("command:edges"), "prompt", cc.app.widget_text("prompt:text"),
          "problem", cc.app.widget_text("command:problem") if cc.app.visible_widget("command:problem") else None,
          "refs", len(d.refs("C")), d.errors, flush=True)
    checks["both chamfered"] = not d.errors and abs((60 * 40 * 10 - d.volume()) - 2 * one) < 1e-3
    print("volumes", v1, d.volume(), one, flush=True)
    # Edit again: the front edge clicked takes it out; OK: only the back one.
    edit(d, "C")
    checks["edited again: both listed"] = rows("edges") == 2
    click_at((0, -20, 10))   # the front edge (rolled back to before the chamfer, it's there to click): out
    checks["a click on one it has takes it out"] = rows("edges") == 1
    cc.app.key("Return")
    cc.app.wait(400)
    checks["only the back one chamfered"] = not d.errors and abs((60 * 40 * 10 - d.volume()) - one) < 1e-3
    # A fillet: Select Similar while editing likes what it had and keeps it.
    d.fillet("F", [d.edges().parallel("Z").min("X").min("Y").first], "1 mm")
    edit(d, "F")
    checks["the edited fillet lists its edge"] = rows("edges") == 1
    cc.app.mouse("click", 10, 8, widget="command:similar_edges")
    cc.app.wait(200)
    # (The back two are 2 mm shorter now, the chamfer along the back's top: the front two are alike.)
    checks["Select Similar while editing: both front vertical edges"] = rows("edges") == 2
    cc.app.key("Return")
    cc.app.wait(400)
    checks["both filleted"] = not d.errors and len(d.refs("F")) == 2
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT", json.dumps({"checks": checks, "ok": all(checks.values())}))
cc.app.quit()

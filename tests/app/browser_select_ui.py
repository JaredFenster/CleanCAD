# What's selected in the view is selected in the browser too (Fusion's): a body clicked, or a face / edge of it, selects the
# body's row; a body inside a component opens its occurrence out to show it; a sketch's curve selects the sketch's row. The rows
# follow the selection (cleared, changed) and stay selected when the tree is rebuilt; the view's selection isn't touched.
#   QT_QPA_PLATFORM=offscreen cleancad --no-recover --size 1400x900 --python tests/app/browser_select_ui.py
# Prints RESULT {..., "ok": ...}.
import json
import traceback

import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def selected_rows():
    return [r["key"] for r in cc.app.rows("browser:tree") if r.get("selected")]


def row(key):
    return next((r for r in cc.app.rows("browser:tree") if r["key"] == key), None)


def click(world):
    x, y = cc.app.project(world)
    cc.app.mouse("click", x, y)
    cc.app.wait(40)


def run():
    d = cc.Design("browser select")
    s = d.sketch("a", "XY")
    s.rect((-30, -10), (-10, 10))
    d.extrude("one", s, "10 mm")
    s2 = d.sketch("b", "XY")
    s2.rect((10, -10), (30, 10))
    d.extrude("two", s2, "10 mm", op="new")
    arm = d.component("Arm", transform=(0, 40, 0))
    s3 = d.sketch("c", "XY")
    s3.rect((-10, -5), (10, 5))
    d.extrude("three", s3, "6 mm")
    d.activate()
    s4 = d.sketch("lines", "XZ")
    line = s4.line((-40, 30), (40, 30))
    d.errors
    cc.app.view("iso")
    cc.app.wait(80)
    ids = {b["name"]: b["id"] for b in d.bodies}
    body1, body2 = ids["Body1"], ids["Body2"]
    inner = next(b["id"] for b in d.bodies if b["id"] not in (body1, body2))
    occ = "occurrence:" + str(arm)
    check("the component's row starts folded", row(occ) and not any(
        r["open"] for r in cc.app.rows("browser:tree") if r["key"].startswith("body:" + inner)), row(occ))

    # A face clicked: its body's row.
    click((-20, 0, 10))
    sel = cc.app.selection()
    check("a click on Body1's top takes a face", sel and sel[0]["kind"] == "face" and sel[0]["body"] == body1, sel)
    check("Body1's row is selected", selected_rows() == ["body:" + body1], selected_rows())
    # Another body: the row follows.
    click((20, 0, 10))
    check("Body2's face clicked: Body2's row instead", selected_rows() == ["body:" + body2], selected_rows())
    # An edge: its body.
    edge = d.edges(body1).max("Z").first
    cc.app.select([edge])
    cc.app.wait(20)
    check("an edge selects its body's row", selected_rows() == ["body:" + body1], selected_rows())
    # Two bodies (Shift adds).
    x, y = cc.app.project((20, 0, 10))
    cc.app.mouse("click", x, y, modifiers="shift")
    cc.app.wait(40)
    check("Shift-click adds the second body's row", sorted(selected_rows()) == sorted(["body:" + body1, "body:" + body2]),
          selected_rows())
    # Nothing: the rows clear.
    cc.app.select([])
    cc.app.wait(20)
    check("nothing selected: no row", selected_rows() == [], selected_rows())

    # A body inside a component: its occurrence opened out to show its row.
    click((0, 40, 6))
    sel = cc.app.selection()
    key = "body:%s@%s" % (inner, arm)
    check("a click on the component's body takes it there", sel and sel[0]["body"] == inner, sel)
    r = row(key)
    check("its row under the occurrence is selected and opened out to", r and r["selected"] and r["open"], r)
    check("only that row", selected_rows() == [key], selected_rows())

    # A sketch's curve: the sketch's row.
    cc.app.show("lines")
    cc.app.select([{"kind": "reference", "id": "sketch:%s/curve:%s" % (s4.id, line)}])
    cc.app.wait(20)
    check("a sketch curve selects its sketch's row", selected_rows() == ["sketch:" + s4.id], selected_rows())

    # The tree rebuilt (an op): the row stays selected.
    click((-20, 0, 10))
    d.param("w", "5 mm")
    cc.app.wait(60)
    check("kept across a rebuild of the tree", selected_rows() == ["body:" + body1], selected_rows())
    check("the view's selection untouched by it", [i["body"] for i in cc.app.selection()] == [body1], cc.app.selection())


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

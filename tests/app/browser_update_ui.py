"""Out-of-date parts in the browser: an occurrence whose file has changed since it was inserted is marked (amber, its tooltip
says so) with an Update button on its row ("browser:update:<path>"); the browser's Update All ("browser:update_all") is there
only while something is out of date; the row's right-click menu has Update too. An Update says what it did to the mates
bottom right, as the Reference Manager's does. cleancad --no-recover --size 1400x900 --python <this>
"""
import json, shutil, tempfile, traceback

import cleancad as cc

checks = []
failed = []
D = tempfile.mkdtemp(prefix="ccbrowserupd")


def check(name, ok, detail=""):
    checks.append(name)
    print("CHECK", name, "ok" if ok else "FAILED", ascii(detail) if not ok else "", flush=True)
    if not ok:
        failed.append({"check": name, "detail": str(detail)[:400]})


def row(path):
    for r in cc.app.rows("browser:tree"):
        if r["key"] == "occurrence:" + path:
            return r
    return None


def stale(path):
    r = row(path)
    return r is not None and "Out of date" in r.get("tip", "")


def states(a):
    return {r["name"]: r["state"] for r in a.references}


def flags():
    return cc.app.widget_text("progress:rows") if cc.app.visible_widget("progress:board") else ""


def poll():
    cc.app.wait(1400)   # (the browser asks the files once a second)


try:
    p = cc.Design("plate", show=False)
    p.param("w", "60 mm")
    s = p.sketch("s", "XY")
    s.rect_center((0, 0), "w", 40)
    p.extrude("Plate", s, 5)
    p.save(D + "/plate.ccd")
    b = cc.Design("block", show=False)
    s = b.sketch("s", "XY")
    s.rect((0, 0), (10, 10))
    b.extrude("Block", s, 10)
    b.save(D + "/block.ccd")
    a = cc.Design("asm", kind="assembly")
    qp = a.insert_design(D + "/plate.ccd", grounded=True)
    qb = a.insert_design(D + "/block.ccd", transform=(0, 50, 0))
    P = lambda n: a.faces(a.bodies[0]["id"], occurrence=qp).normal(n).first
    B = lambda n: a.faces(a.bodies[1]["id"], occurrence=qb).normal(n).first
    a.mate("Seat", "coincident", a=P("+Z"), b=B("-Z"))
    a.mate("Flush", "coincident", a=P("+X"), b=B("+X"), flip=True)
    a.save(D + "/asm.cca")
    cc.app.view("iso"); cc.app.fit()
    poll()

    # 1. All current: no mark, no buttons.
    check("current: the rows are there", row(qp) is not None and row(qb) is not None, cc.app.rows("browser:tree"))
    check("current: no mark", not stale(qp) and not stale(qb), (row(qp), row(qb)))
    check("current: no Update All", not cc.app.visible_widget("browser:update_all"))
    check("current: no row button", not cc.app.visible_widget("browser:update:" + qp))
    menu = [i["text"] for i in cc.app.context_menu("browser:tree", row="occurrence:" + qp)]
    check("current: no Update in the menu", "Update" not in menu, menu)

    # 2. The plate changed in its own file: its row marked, its button and Update All shown; the block's row untouched.
    p.set(w="80 mm")
    p.save(D + "/plate.ccd")
    poll()
    check("out of date: the reference says so", states(a).get("plate") == "out_of_date", a.references)
    check("out of date: the plate's row marked", stale(qp), row(qp))
    check("out of date: the block's row not", not stale(qb), row(qb))
    check("out of date: Update All shown", cc.app.visible_widget("browser:update_all"))
    check("out of date: the plate's Update button", cc.app.visible_widget("browser:update:" + qp))
    check("out of date: none on the block's row", not cc.app.visible_widget("browser:update:" + qb))
    menu = [i["text"] for i in cc.app.context_menu("browser:tree", row="occurrence:" + qp)]
    check("out of date: Update in the row's menu", "Update" in menu, menu)
    menu_b = [i["text"] for i in cc.app.context_menu("browser:tree", row="occurrence:" + qb)]
    check("out of date: not in the block's", "Update" not in menu_b, menu_b)
    cc.app.screenshot(tempfile.gettempdir() + "/browser_update1.png", -1)

    # 3. The row's Update: just that one brought in; mark, button and Update All gone; the mates' change flagged.
    cc.app.mouse("click", 5, 5, widget="browser:update:" + qp)
    cc.app.wait(800)
    check("updated: the reference current", states(a).get("plate") == "current", a.references)
    check("updated: the plate 80 wide", any(abs(x["volume"] - 80 * 40 * 5) < 1 for x in a.bodies), [x["volume"] for x in a.bodies])
    check("updated: no mark", not stale(qp), row(qp))
    check("updated: its button gone", not cc.app.visible_widget("browser:update:" + qp))
    check("updated: Update All gone", not cc.app.visible_widget("browser:update_all"))
    check("updated: the block's move flagged bottom right", "moved 10.00 mm" in flags(), flags())

    # 4. Both changed: Update All brings in both.
    p.set(w="70 mm")
    p.save(D + "/plate.ccd")
    b.edit("Block", distance="15 mm")
    b.save(D + "/block.ccd")
    poll()
    check("both: both marked", stale(qp) and stale(qb), (row(qp), row(qb)))
    check("both: Update All shown", cc.app.visible_widget("browser:update_all"))
    cc.app.mouse("click", 5, 5, widget="browser:update_all")
    cc.app.wait(1000)
    check("both: all current", set(states(a).values()) == {"current"}, a.references)
    check("both: no marks", not stale(qp) and not stale(qb), (row(qp), row(qb)))
    check("both: Update All gone", not cc.app.visible_widget("browser:update_all"))

    # 5. The row's menu: Update, as its button.
    p.set(w="90 mm")
    p.save(D + "/plate.ccd")
    poll()
    cc.app.context_menu("browser:tree", row="occurrence:" + qp, entry="Update")
    cc.app.wait(800)
    check("menu: updated", states(a).get("plate") == "current", a.references)
    check("menu: no mark", not stale(qp), row(qp))
    a.undo()   # (the update is one undo step)
    poll()
    check("undone: out of date again, marked", states(a).get("plate") == "out_of_date" and stale(qp), (a.references, row(qp)))
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
    traceback.print_exc()
shutil.rmtree(D, ignore_errors=True)
print("RESULT", json.dumps({"checks": len(checks), "failed": failed, "ok": not failed}))
cc.app.quit()

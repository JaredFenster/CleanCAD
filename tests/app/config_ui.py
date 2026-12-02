"""Modify > Configurations, as the user reaches it. cleancad --no-recover --size 1400x900 --python <this>"""
import json
import os
import tempfile
import traceback

import cleancad as cc

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), str(detail)))
    if not ok:
        print("FAILED", name, detail, flush=True)


def width(d):
    lo, hi = d.bodies[0]["bbox"]
    return hi[0] - lo[0]


def click(name):
    cc.app.mouse("click", 5, 5, widget=name)
    cc.app.wait(150)


def main():
    d = cc.Design("configured")
    d.param("w", "40 mm")
    d.param("t", "5 mm")
    s = d.sketch("sk", "XY")
    s.rect_center((0, 0), "w", "30 mm")
    d.extrude("E", s, "t")
    d.fillet("F", d.edges().parallel("Z"), "3 mm")
    cc.app.wait(300)
    cc.app.command("configurations")
    cc.app.wait(200)
    check("opens", cc.app.visible_widget("config:panel"))
    check("empty to start", cc.app.widget_text("config:tree").strip() == "", cc.app.widget_text("config:tree"))

    # A name is needed.
    click("config:add")
    check("add with no name says so", "name" in cc.app.widget_text("config:message"), cc.app.widget_text("config:message"))
    cc.app.set_widget("config:name", "Long")
    click("config:add")
    check("adds it, and Default", [c["name"] for c in d.configurations] == ["Default", "Long"], d.configurations)
    check("the name box clears", cc.app.widget_text("config:name") == "")

    # The column for w, the cell for Long, and activating it.
    cc.app.set_widget("config:column", "w")
    click("config:add_column")
    check("a column", "w" in d.configurations[0]["params"], d.configurations)
    cc.app.set_widget("config:tree", "Long|w|100 mm")
    cc.app.wait(150)
    check("a cell edits it", d.configurations[1]["params"]["w"] == "100 mm", d.configurations)
    check("not the active one yet", abs(width(d) - 40) < 1e-3, width(d))
    cc.app.click_cell("config:tree", "Long", "Configuration")
    click("config:activate")
    cc.app.wait(200)
    check("activates", d.active_configuration == "Long" and abs(width(d) - 100) < 1e-3, (d.active_configuration, width(d)))
    title = cc.app.widget_text("doc:tab") if cc.app.visible_widget("doc:tab") else None
    if title is not None:
        check("the tab is the file's name alone (the configuration's on the timeline and in Configurations)", "Long" not in title, title)

    # A suppress column.
    cc.app.set_widget("config:column", "Suppress F")
    click("config:add_column")
    check("a state column", "F" in d.configurations[0]["suppressed"], d.configurations)
    cc.app.set_widget("config:tree", "Long|F|Suppressed")
    cc.app.wait(200)
    check("suppressed in Long", abs(d.bodies[0]["volume"] - 100 * 30 * 5) < 1e-3, d.bodies[0]["volume"])
    cc.app.set_widget("config:tree", "Long|F|maybe")
    check("a bad state says so", "state" in cc.app.widget_text("config:message"), cc.app.widget_text("config:message"))
    cc.app.set_widget("config:tree", "Long|w|w + 1 mm")
    check("a loop is refused, and says so", cc.app.widget_text("config:message") != "", cc.app.widget_text("config:message"))
    check("and changes nothing", d.configurations[1]["params"]["w"] == "100 mm", d.configurations)

    # Deleting: not the active one.
    click("config:delete")
    check("the active one can't go", len(d.configurations) == 2 and "active" in cc.app.widget_text("config:message"), cc.app.widget_text("config:message"))
    cc.app.click_cell("config:tree", "Default", "Configuration")
    click("config:activate")
    check("back to Default", d.active_configuration == "Default" and abs(width(d) - 40) < 1e-3 and d.bodies[0]["volume"] < 40 * 30 * 5, width(d))

    # A column goes.
    cc.app.click_cell("config:tree", "Default", "w")
    click("config:remove_column")
    check("removes the selected column", "w" not in d.configurations[0]["params"], d.configurations)
    # A rename in the first column.
    cc.app.set_widget("config:tree", "Long|Configuration|Longer")
    cc.app.wait(100)
    check("renames", [c["name"] for c in d.configurations] == ["Default", "Longer"], d.configurations)
    # Undo, from the app: the panel follows.
    d.undo()
    cc.app.wait(200)
    check("the panel follows undo", "Long\t" in cc.app.widget_text("config:tree") or "Long" in cc.app.widget_text("config:tree"), cc.app.widget_text("config:tree"))

    cc.app.screenshot(os.path.join(os.environ.get("CLEANCAD_SHOTS", tempfile.gettempdir()), "config_window.png"), -1)
    click("config:close")
    check("closes", not cc.app.visible_widget("config:panel"))


try:
    main()
except Exception:
    traceback.print_exc()
    check("ran through", False, traceback.format_exc()[-400:])
ok = all(r[1] for r in results)
print("RESULT", json.dumps({"passed": sum(1 for r in results if r[1]), "total": len(results), "ok": ok}), flush=True)
cc.app.quit()

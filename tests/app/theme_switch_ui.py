"""Switching light / dark after a sketch's value box has come and gone (the crash: the box's blanket disconnect() cut Qt's own
link from its destroyed() to the style sheet cache, so the deleted box stayed in the cache and the next theme change, which
repolishes it all, read freed memory). Also with dialogs open and from Preferences' own swatches.

    cleancad --no-recover --size 1400x900 --python tests/app/theme_switch_ui.py

Prints RESULT {..., "ok": true|false}."""
import json

import cleancad as cc

checks = {}


def px(u, v):
    return cc.app.project((u, v, 0.0))


def click(u, v):
    x, y = px(u, v)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)


def flip(tag):
    for m in ("light", "dark", "light"):
        cc.app.theme(m)
        cc.app.wait(30)
    checks[tag] = cc.app.theme() == "light"


try:
    d = cc.Design("theme switch")
    s = d.sketch("s", "XY")
    s.point((60, 40))
    s.point((-60, -40))
    cc.app.edit_sketch(s)
    cc.app.command("snap_to_grid")
    # A value box (the line's length), several times over, then the sketch finished: the editor goes with it.
    for i in range(3):
        cc.app.sketch_tool("line")
        click(-20 + 10 * i, 0)
        cc.app.mouse("move", *px(0 + 10 * i, 5))
        cc.app.type("15")
        cc.app.key("Return")
        cc.app.key("Escape")
        cc.app.key("Escape")
    checks["lines drawn"] = sum(1 for c in s.curves if c["type"] == "line") >= 3
    cc.app.finish_sketch()
    cc.app.wait(100)   # (the editor's deleteLater)
    flip("after a sketch's value boxes")
    cc.app.edit_sketch(s)
    flip("in sketch mode")
    cc.app.finish_sketch()
    d.extrude("E", s, "5 mm") if s.profiles() else None
    cc.app.command("fillet")
    flip("a dialog open")
    cc.app.key("Escape")
    cc.app.preferences("theme")
    cc.app.mouse("click", 5, 5, widget="theme:custom_toggle")
    for m in ("dark", "light", "dark", "light"):
        cc.app.mouse("click", 5, 5, widget="theme:mode:" + m)
        cc.app.wait(30)
    checks["preferences swatches"] = cc.app.theme() == "light"
except Exception as e:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT", json.dumps({"checks": checks, "ok": all(checks.values())}))
cc.app.quit()

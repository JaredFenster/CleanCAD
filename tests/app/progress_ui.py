"""The progress board: a feature that fails is flagged there (bottom right of the view) with its name and why, and the flag
goes when it's put right; clicking the flag opens the feature. Nothing to say: the board isn't shown.
"""
import json
import traceback

import cleancad as cc

failed = []
checks = 0


def check(name, ok, detail=""):
    global checks
    checks += 1
    if not ok:
        failed.append({"check": name, "detail": str(detail)[:300]})


try:
    d = cc.Design("Board")
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), 20, 20)
    d.extrude("E", s, 5)
    cc.app.wait(400)
    check("nothing to say: hidden", not cc.app.widget_text("progress:rows"), cc.app.widget_text("progress:rows"))
    edge = d.edges().parallel("Z").first
    d.fillet("Big", [edge], "40 mm")   # can't be built
    cc.app.wait(400)
    rows = cc.app.widget_text("progress:rows")
    check("the failure flagged, by name", "Big failed" in rows, rows)
    check("the board shown", cc.app.visible_widget("progress:board"))
    # A second failure while the board's shown: it grows to hold both (its new row showed only after it took its size: an
    # empty grey strip stayed).
    one = cc.app.widget_rect("progress:board")[3]
    d.fillet("Big2", [list(d.edges().parallel("Z"))[-1]], "40 mm")
    cc.app.wait(400)
    two = cc.app.widget_rect("progress:board")[3]
    check("a second flag: the board grows to hold it", two > one * 1.5, (one, two))
    d.delete("Big2")
    cc.app.wait(300)
    again = cc.app.widget_rect("progress:board")[3]
    check("one again: back to one row's height", abs(again - one) < 4, (one, again))
    d.edit("Big", radius="1 mm")
    cc.app.wait(400)
    check("put right: unflagged", "Big" not in cc.app.widget_text("progress:rows"), cc.app.widget_text("progress:rows"))
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
print("RESULT", json.dumps({"checks": checks, "failed": failed, "ok": not failed}))
cc.app.quit()

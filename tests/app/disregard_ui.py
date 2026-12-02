"""Disregard Warning: a feature with a warning (a cut that touches nothing), set aside from its timeline cell's right-click menu,
shows as built fine (d.timeline() "ok"); saved with the design; undo brings the warning back; the progress board flags the
warning with a Disregard button that does the same; a warning of another text shows again; an error has no such entry.

    cleancad --no-recover --size 1400x900 --python tests/app/disregard_ui.py

Prints RESULT {..., "ok": true|false}."""
import json
import os
import tempfile

import cleancad as cc

checks = {}
seen = {}


def status(d, name):
    return dict((t[0], t[2]) for t in d.timeline())[name]


def cell(name):
    cells = json.loads(cc.app.widget_text("timeline"))["cells"]
    c = next(c for c in cells if c["name"] == name)
    return c["x"], c["y"]


def board():
    return cc.app.widget_text("progress:rows").split("\n") if cc.app.visible_widget("progress:board") else []


try:
    d = cc.Design("disregard")
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), 40, 30)
    d.extrude("Plate", s, 5)
    far = d.sketch("far", "XY")
    far.circle((200, 0), d="6 mm")
    d.extrude("Miss", far, 5, op="cut", extent="all")   # touches nothing: a warning
    cc.app.view("home")
    cc.app.wait(400)
    checks["the cut warns"] = status(d, "Miss") == "warning"
    rows = board()
    seen["board_warning"] = rows
    checks["the board flags the warning"] = any(r.startswith("Miss:") for r in rows)

    # The timeline's right-click menu: Disregard Warning.
    x, y = cell("Miss")
    offered = cc.app.context_menu("timeline", x=x, y=y, entry="Disregard Warning")
    seen["menu"] = [i["text"] for i in offered]
    cc.app.wait(300)
    checks["the menu offers Disregard Warning"] = "Disregard Warning" in seen["menu"]
    checks["disregarded: ok on the timeline"] = status(d, "Miss") == "ok" and "Miss" not in d.errors
    checks["disregarded: off the board"] = not any(r.startswith("Miss:") for r in board())
    offered = cc.app.context_menu("timeline", x=x, y=y, entry="")
    seen["menu_after"] = [i["text"] for i in offered]
    checks["then the menu offers it back, not again"] = "Show Disregarded Warning" in seen["menu_after"] and "Disregard Warning" not in seen["menu_after"]

    # Saved with the design.
    path = os.path.join(tempfile.mkdtemp(), "disregard.ccd")
    d.save(path)
    e = cc.open(path)
    checks["saved: ok when opened"] = status(e, "Miss") == "ok"
    cc.app.close(e, answer="discard")
    cc.app.show(d)
    cc.app.wait(300)

    # Undo: the warning back (and on the board); the board's Disregard sets it aside too.
    d.undo()
    cc.app.wait(400)
    checks["undo: the warning back"] = status(d, "Miss") == "warning"
    rows = board()
    i = next((k for k, r in enumerate(rows) if r.startswith("Miss:")), None)
    checks["undo: flagged again"] = i is not None
    if i is not None:
        cc.app.mouse("click", 5, 5, widget="progress:disregard_%d" % i)
        cc.app.wait(400)
    checks["the board's Disregard: ok on the timeline"] = status(d, "Miss") == "ok"

    # Another warning (a join with nothing to join): it shows again.
    d.edit("Miss", op="join")
    cc.app.wait(400)
    checks["a new warning shows again"] = status(d, "Miss") == "warning" and any("nothing to join" in m for m in d.errors.get("Miss", []))

    # An error: no Disregard in its menu.
    d.fillet("Big", [d.edges().parallel("Z").first], "40 mm")
    cc.app.wait(400)
    x, y = cell("Big")
    offered = cc.app.context_menu("timeline", x=x, y=y, entry="")
    seen["error_menu"] = [i["text"] for i in offered]
    checks["an error: nothing to disregard"] = status(d, "Big") == "error" and "Disregard Warning" not in seen["error_menu"]
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT", json.dumps({"checks": checks, "seen": seen, "ok": all(checks.values())}, default=str))
cc.app.quit()

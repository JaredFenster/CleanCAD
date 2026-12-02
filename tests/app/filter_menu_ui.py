# The Selection Filters menu (Select > Selection Filters): ticking and unticking several entries in a row leaves it open (it
# closes on Esc or a click outside it), Select All / Deselect All at its top, and the view's filter follows each.
#   QT_QPA_PLATFORM=offscreen cleancad --no-recover --size 1400x900 --python tests/app/filter_menu_ui.py
# Prints RESULT {..., "ok": ...}.
import json
import traceback

import cleancad as cc

checks = {}
MENU = "select:filters"


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def state():
    return json.loads(cc.app.widget_text(MENU))


def entry(text):
    for e in state()["entries"]:
        if e["text"] == text:
            return e
    raise KeyError(text)


def click(text):
    e = entry(text)
    cc.app.mouse("click", e["x"], e["y"], widget=MENU)
    cc.app.wait(20)


def ticks():
    return {e["text"]: e["checked"] for e in state()["entries"] if e["checkable"]}


def run():
    d = cc.Design("filters")
    s = d.sketch("base", "XY")
    s.rect((-20, -10), (20, 10))
    d.extrude("plate", s, "10 mm")
    d.errors
    cc.app.hide("sketches")
    cc.app.view("iso")
    cc.app.wait(60)
    cc.app.mouse("popup", 300, 200, widget=MENU)
    cc.app.wait(30)
    st = state()
    texts = [e["text"] for e in st["entries"]]
    check("it's open", st["visible"], st)
    check("Select All and Deselect All at its top", texts[:2] == ["Select All", "Deselect All"], texts)
    check("then the kinds", texts[2:] == ["Bodies", "Faces", "Edges", "Vertices"], texts)
    check("all ticked to start with", all(ticks().values()), ticks())

    click("Faces")
    check("unticking one leaves it open", state()["visible"] and ticks()["Faces"] is False, ticks())
    click("Edges")
    click("Vertices")
    check("several in a row, still open", state()["visible"] and ticks() == {"Bodies": True, "Faces": False, "Edges": False, "Vertices": False}, ticks())
    # The view takes it: only bodies are picked now.
    x, y = cc.app.project((0, 0, 10))
    hit = cc.app.pick(x, y)
    check("the view's filter follows (a face's place gives the body)", hit and hit["kind"] == "body", hit)
    click("Faces")
    check("ticking one again, still open", state()["visible"] and ticks()["Faces"] is True)

    click("Deselect All")
    check("Deselect All unticks them all, open still", state()["visible"] and not any(ticks().values()), ticks())
    check("nothing's picked then", cc.app.pick(x, y) is None, cc.app.pick(x, y))
    click("Select All")
    check("Select All ticks them all, open still", state()["visible"] and all(ticks().values()), ticks())
    hit = cc.app.pick(x, y)
    check("faces are picked again", hit and hit["kind"] == "face", hit)

    cc.app.key("Escape")
    cc.app.wait(30)
    check("Esc closes it", not state()["visible"])
    check("and keeps what was ticked", all(ticks().values()), ticks())
    # A click outside it closes it too.
    cc.app.mouse("popup", 300, 200, widget=MENU)
    cc.app.wait(30)
    click("Bodies")
    check("open again, a tick", state()["visible"] and ticks()["Bodies"] is False)
    cc.app.mouse("click", -50, -50, widget=MENU)
    cc.app.wait(30)
    check("a click outside it closes it", not state()["visible"])
    # The priority commands still set the ticks (one kind only).
    cc.app.command("select_edge_priority")
    cc.app.wait(20)
    check("Select Edge Priority: edges only", ticks() == {"Bodies": False, "Faces": False, "Edges": True, "Vertices": False}, ticks())
    cc.app.mouse("popup", 300, 200, widget=MENU)
    cc.app.wait(30)
    click("Select All")
    cc.app.key("Escape")


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

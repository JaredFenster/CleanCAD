'CleanCAD regression coverage.'
import traceback

import cleancad as cc

checks = []
failed = []


def check(name, ok, detail=""):
    checks.append(name)
    print("CHECK", name, "ok" if ok else "FAILED", ascii(detail) if not ok else "", flush=True)
    if not ok:
        failed.append({"check": name, "detail": str(detail)[:400]})


def click(p):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(250)


def status():
    return cc.app.widget_text("prompt:text")


NAMES = {"extent": "extent_type", "op": "operation", "measure": "measurement"}


def text(name):
    try:
        return cc.app.widget_text("command:" + NAMES.get(name, name))
    except RuntimeError:
        return None   # (not shown: Measurement while not symmetric)


def key(k, wait=250):
    cc.app.key(k)
    cc.app.wait(wait)


try:
    d = cc.Design("ExtrudeKeys")
    s = d.sketch("b", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("blk", s, 10)
    cc.app.view("home"); cc.app.fit(); cc.app.wait(300)

    cc.app.command("extrude"); cc.app.wait(200)
    click((20, 15, 10))
    cc.app.set_widget("command:value_box", "4"); cc.app.wait(200)

    # Extent Type: Down steps on, Up back, round the ends; Left / Right don't touch it.
    first = text("extent")
    key("Right")
    check("Right: not the extent any more", text("extent") == first, text("extent"))
    key("Down")
    second = text("extent")
    check("Down: the next extent", second != first and second == "Through All", (first, second))
    key("Up")
    check("Up: back", text("extent") == first, text("extent"))
    key("Up")
    check("Up at the start: round to the last", text("extent") == "Up To Body", text("extent"))
    key("Down")
    check("Down at the end: round to the first", text("extent") == first, text("extent"))

    # Direction: O One <-> Two Sides, S Symmetric (again: One Side); the arrows don't touch it.
    check("starts One Side", text("direction") == "One Side", text("direction"))
    key("O")
    check("O: Two Sides", text("direction") == "Two Sides", text("direction"))
    key("O")
    check("O again: One Side", text("direction") == "One Side", text("direction"))
    key("S")
    check("S: Symmetric", text("direction") == "Symmetric", text("direction"))
    key("O")
    check("O from Symmetric: One Side", text("direction") == "One Side", text("direction"))
    key("S")
    key("S")
    check("S twice: One Side", text("direction") == "One Side", text("direction"))

    # H: only while Symmetric (by a distance); then Half / Whole.
    before = text("measure")
    key("H")
    check("H not symmetric: nothing changes, still Extrude", text("measure") == before and cc.app.ui_state()["feature"]
          and "Symmetric" in status(), (before, status()))
    key("S")
    check("S to Symmetric", text("direction") == "Symmetric", text("direction"))
    m0 = text("measure")
    key("H")
    m1 = text("measure")
    check("H: half / whole", m0 != m1 and {m0, m1} == {"Half Length", "Whole Length"}, (m0, m1))
    key("H")
    check("H again: back", text("measure") == m0, text("measure"))

    # The operation.
    for k, want in (("C", "Cut"), ("J", "Join"), ("I", "Intersect"), ("N", "New Component"), ("B", "New Body")):
        cc.app.triggered()
        key(k)
        check(k + ": " + want, text("op") == want, text("op"))
        check(k + ": no app command", cc.app.ui_state()["feature"] and not cc.app.triggered(), cc.app.ui_state())

    
    for k, want in (("A", "Through All"), ("N", "Up To Next"), ("B", "Up To Body"), ("O", "Up To Object"), ("D", "Distance")):
        cc.app.triggered()
        key("Shift+" + k)
        check("Shift+" + k + ": " + want, text("extent") == want, text("extent"))
        check("Shift+" + k + ": no app command", cc.app.ui_state()["feature"] and not cc.app.triggered(), cc.app.ui_state())
    check("Shift+B left the operation", text("op") == "New Body", text("op"))

    # F still flips.
    key("F")
    check("F still flips", "Flip Direction: on" in status(), status())

    # The keys with the focus in the view (the face clicked again: it comes out of the picks, the focus in the view).
    click((20, 15, 10))
    key("C")
    check("focus in the view: C cuts", text("op") == "Cut", text("op"))
    key("Down")
    check("focus in the view: Down steps", text("extent") != first, text("extent"))
    key("Up")
    click((20, 15, 10))   # (picked again)

    # Committed: the operation as chosen by key (not re-guessed).
    if text("direction") != "One Side":
        key("O")
    # (Flip is on from the F above: into the block, where a cut has something to take.)
    key("C")
    cc.app.set_widget("command:value_box", "4"); cc.app.wait(200)
    key("Return", 800)
    ex = [t for t in d.timeline() if t[1] == "extrude"]
    check("committed", len(ex) == 2, (d.timeline(), status()))
    if len(ex) == 2:
        data = d._feature(ex[1][0])["data"]
        check("committed as a cut", data.get("op") == "cut", data)

    # Typed into, the box keeps letters and arrows.
    cc.app.command("extrude"); cc.app.wait(200)
    click((20, 15, 6))
    op0, ext0 = text("op"), text("extent")
    cc.app.type("2"); cc.app.wait(100)
    key("C")
    key("Up")
    check("typing: C into the box", "c" in cc.app.widget_text("command:value_box").lower(), cc.app.widget_text("command:value_box"))
    check("typing: op and extent unchanged", text("op") == op0 and text("extent") == ext0, (text("op"), text("extent")))
    key("Escape", 300)
    for _ in range(3):
        if not cc.app.ui_state()["feature"]:
            break
        key("Escape", 150)

    # Mirror (bodies): J join, N new body (no New Component there), B too; C (no cut) goes on to the app.
    cc.app.command("mirror"); cc.app.wait(300)
    cc.app.set_widget("command:pattern_type", "Bodies"); cc.app.wait(200)
    key("J")
    check("mirror: J joins", text("op") == "Join", text("op"))
    key("N")
    check("mirror: N new body", text("op") == "New Body", text("op"))
    key("J"); key("B")
    check("mirror: B new body too", text("op") == "New Body", text("op"))
    check("mirror: still open", cc.app.ui_state()["feature"], cc.app.ui_state())
    for _ in range(3):
        if not cc.app.ui_state()["feature"]:
            break
        key("Escape", 150)

    # No dialog: the keys are the app's (I: Measure).
    cc.app.triggered()
    key("I", 300)
    check("no dialog: I is Measure's", "measure" in cc.app.triggered(), "")
    for _ in range(3):
        key("Escape", 150)
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
    traceback.print_exc()
print("RESULT", {"checks": len(checks), "failed": failed, "ok": not failed})
cc.app.quit()

# Inspect > Interference, driven as a user would: run with
#   cleancad --no-recover --size 1400x900 --python tests/app/interference_ui.py
# Prints RESULT {..., "ok": ...}; a picture goes in CLEANCAD_SHOTS when it's set.
import json
import os
import traceback

import cleancad as cc

checks = {}
SHOTS = os.environ.get("CLEANCAD_SHOTS")


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def status():
    return cc.app.widget_text("interference:status")


def rows():
    return [line.removeprefix("> ").split("\t")[0] for line in cc.app.widget_text("interference:results").splitlines()]


def compute():
    cc.app.mouse("click", 5, 5, widget="interference:compute")
    for _ in range(400):
        cc.app.wait(25)
        if "Computing" not in status():
            return
    raise RuntimeError("Compute never finished")


def box(d, name, x0, y0, x1, y1, h):
    s = d.sketch(name + "_s", "XY")
    s.rect((x0, y0), (x1, y1))
    d.extrude(name, s, "%g mm" % h, op="new")


def run():
    d = cc.Design("interference")
    box(d, "a", 0, 0, 20, 20, 10)     # Body1
    box(d, "b", 15, 0, 35, 20, 10)    # Body2: overlaps Body1 by 5 x 20 x 10 = 1000
    box(d, "c", 35, 0, 55, 20, 10)    # Body3: only touches Body2
    box(d, "e", 80, 0, 90, 10, 10)    # Body4: clear of all
    d.errors
    cc.app.hide("sketches")
    cc.app.view("iso")
    cc.app.wait(60)

    # The API.
    hits = d.interference()
    check("one overlap, of the right size", len(hits) == 1 and abs(hits[0]["volume"] - 1000) < 1e-6, hits)
    check("the right two", {hits[0]["a"], hits[0]["b"]} == {d.bodies[0]["id"], d.bodies[1]["id"]}, hits)
    check("touching doesn't count; chosen bodies", d.interference(["Body2", "Body3"]) == [], None)
    check("nothing else changed", len(d.bodies) == 4 and len(d.timeline()) == 8)

    # The dialog.
    cc.app.command("interference")
    cc.app.wait(30)
    check("opens", cc.app.visible_widget("interference:panel"))
    compute()
    check("found", "1 interference" in status(), status())
    r = rows()
    check("its row", len(r) == 1 and "Body1" in r[0] and "Body2" in r[0] and "1000.000" in r[0], r)
    if SHOTS:
        cc.app.wait(60)
        cc.app.screenshot(os.path.join(SHOTS, "interference.png"), -1)
    cc.app.set_widget("interference:results", 0)
    cc.app.wait(30)
    # Just two chosen, that don't overlap.
    x, y = cc.app.project((25, 10, 10))
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(20)
    check("a click chooses a body", len(cc.app.selection()) == 1 and cc.app.selection()[0]["kind"] == "body", cc.app.selection())
    compute()
    check("one alone is asked to be two", "two or more" in status(), status())
    x, y = cc.app.project((45, 10, 10))
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(20)
    compute()
    check("those two don't overlap", "No interference" in status() and rows() == [], status())
    # Unchosen: all again.
    for p in ((25, 10, 10), (45, 10, 10)):
        x, y = cc.app.project(p)
        cc.app.mouse("move", x, y)
        cc.app.mouse("click", x, y)
        cc.app.wait(20)
    check("clicked again they come out", cc.app.selection() == [], cc.app.selection())
    compute()
    check("all again", len(rows()) == 1, rows())
    # An allowed overlap (saved with the design) is left out, said in the status; shown on asking.
    d.allow_overlap("Body1", "Body2", reason="press fit")
    cc.app.wait(30)
    compute()
    check("an allowed overlap is left out", "No interference" in status() and "allowed" in status() and rows() == [], status())
    cc.app.mouse("click", 5, 5, widget="interference:show_allowed")
    cc.app.wait(20)
    compute()
    check("shown on asking, marked allowed", len(rows()) == 1 and "(allowed)" in rows()[0] and "1 allowed" in status(),
          (rows(), status()))
    cc.app.mouse("click", 5, 5, widget="interference:show_allowed")
    d.remove_allowed_overlap("Body1", "Body2")
    cc.app.wait(30)
    compute()
    check("taken back, found again (from what it kept)", len(rows()) == 1 and "(allowed)" not in rows()[0], rows())
    check("the options are there", all(cc.app.visible_widget(w) for w in
                                       ("interference:within_parts", "interference:exact", "interference:show_allowed")))
    # The model changes: what it found goes.
    d.edit("b", distance="20 mm")
    d.errors
    cc.app.wait(80)
    check("a change of model drops the results", "changed" in status() and rows() == [], status())
    d.undo()
    d.errors
    cc.app.wait(50)
    compute()
    check("again after", len(rows()) == 1, rows())
    # Closing takes it all away.
    cc.app.mouse("click", 5, 5, widget="interference:close")
    cc.app.wait(50)
    check("closes", not cc.app.visible_widget("interference:panel"))
    check("nothing selected, the filter back", cc.app.selection() == [])
    x, y = cc.app.project((5, 5, 10))
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(20)
    check("the view selects faces again", cc.app.selection() and cc.app.selection()[0]["kind"] != "body", cc.app.selection())

    # Occurrences: two placements of one part, overlapping where they're placed.
    d2 = cc.Design("placed")
    p = d2.component("Part")
    d2.activate(p)
    s = d2.sketch("sk", "XY")
    s.rect((0, 0), (10, 10))
    d2.extrude("e", s, "10 mm")
    d2.activate(None)
    d2.occurrence(p, transform=(5, 0, 0))
    hits = d2.interference()
    check("placed bodies, where they are", len(hits) == 1 and abs(hits[0]["volume"] - 500) < 1e-6 and "@" in hits[0]["a"], hits)
    cc.app.wait(60)
    cc.app.command("interference")
    cc.app.wait(30)
    compute()
    check("in the dialog", len(rows()) == 1 and "500.000" in rows()[0], rows())
    cc.app.key("Escape", widget="interference:panel")
    cc.app.wait(30)


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

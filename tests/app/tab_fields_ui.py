"""Tab in a dialog steps through its pick fields, wherever the keyboard focus is (the view, the panel, the browser): Mirror's
Objects to Mirror Plane, a circular pattern's to its Axis, a rectangular pattern's to Direction and Direction 2, a path
pattern's to Path, Shift+Tab back; the next click fills the field Tab moved to. A fillet (one field) keeps Tab for Select
Similar.

    cleancad --no-recover --size 1400x900 --python tests/app/tab_fields_ui.py

Prints RESULT {..., "ok": true|false}."""
import json

import cleancad as cc

checks = {}
seen = {}


def click(p):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(150)


def active():
    return (cc.app.ui_state().get("feature_dialog") or {}).get("active_field")


def fields():
    return (cc.app.ui_state().get("feature_dialog") or {}).get("pick_fields")


def block(name):
    d = cc.Design(name)
    s = d.sketch("b", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("blk", s, "10 mm")
    cc.app.view("home")
    cc.app.wait(200)
    return d


try:
    # Mirror: Objects first; Tab: the Mirror Plane; a click there fills it.
    d = block("mirror_tab")
    cc.app.command("mirror")
    cc.app.set_widget("command:operation", "New Body")  # Auto may join this touching mirror into the original.
    seen["mirror_fields"] = fields()
    a0 = active()
    click((20, 15, 10))                       # the block: Objects
    cc.app.key("Tab")
    a1 = active()
    click((40, 15, 5))                        # its right face: the plane
    cc.app.key("Return")
    cc.app.wait(200)
    tl = d.timeline()
    refs = [(r.get("field"), r.get("topo")) for r in d.refs(tl[-1][0])] if len(tl) > 2 else []
    seen["mirror"] = (a0, a1, [t[:3] for t in tl], refs)
    checks["mirror: Tab moves to the Mirror Plane"] = a0 == "_bodies" and a1 == "plane"
    checks["mirror: the click after Tab fills the plane"] = tl[-1][1] == "mirror" and tl[-1][2] == "ok" and any(f == "plane" for f, _ in refs) and len(d.bodies) == 2

    # Shift+Tab back to Objects; Tab from the browser (the focus there, not in the view or the dialog) all the same.
    d = block("mirror_back")
    cc.app.command("mirror")
    cc.app.key("Tab")
    b1 = active()
    cc.app.key("Shift+Tab")
    b2 = active()
    cc.app.key("Tab", widget="browser:tree")
    b3 = active()
    seen["back"] = (b1, b2, b3)
    checks["Shift+Tab: back to Objects"] = b1 == "plane" and b2 == "_bodies"
    checks["Tab with the focus in the browser: the dialog's next field"] = b3 == "plane"
    cc.app.key("Escape")
    cc.app.wait(150)

    # Circular pattern: Tab to its Axis; a vertical edge clicked there.
    d = block("circ_tab")
    cc.app.command("circular_pattern")
    click((20, 15, 10))
    cc.app.key("Tab")
    c1 = active()
    click((40, 30, 5))                        # the back right vertical edge: the axis
    cc.app.key("Return")
    cc.app.wait(200)
    tl = d.timeline()
    seen["circular"] = (c1, [t[:3] for t in tl], len(d.bodies))
    checks["circular pattern: Tab moves to the Axis"] = c1 == "axis"
    checks["circular pattern: the click after Tab fills the axis"] = tl[-1][1] == "pattern" and tl[-1][2] == "ok" and len(d.bodies) > 1

    # Rectangular pattern: Objects, Direction, Direction 2, round to Objects.
    d = block("rect_tab")
    cc.app.command("rectangular_pattern")
    seen["rect_fields"] = fields()
    r = [active()]
    for _ in range(3):
        cc.app.key("Tab")
        r.append(active())
    cc.app.key("Backtab")
    r.append(active())
    seen["rect"] = r
    checks["rectangular pattern: Tab through Direction and Direction 2, and round"] = r == ["_bodies", "direction", "direction2", "_bodies", "direction2"]
    cc.app.key("Escape")
    cc.app.wait(150)

    # Pattern on Path: Tab to the Path.
    d = block("path_tab")
    cc.app.command("pattern_on_path")
    p0 = active()
    cc.app.key("Tab")
    p1 = active()
    seen["path"] = (p0, p1)
    checks["path pattern: Tab moves to the Path"] = p0 == "_bodies" and p1 == "path"
    cc.app.key("Escape")
    cc.app.wait(150)

    # Fillet: one field; Tab is Select Similar (the four top edges like the one picked).
    d = block("fillet_tab")
    cc.app.command("fillet")
    click((20, 0, 10))
    cc.app.key("Tab")
    edges = len([x for x in cc.app.selection() if x.get("kind") == "edge"])
    seen["fillet_edges"] = edges
    checks["fillet: Tab is still Select Similar"] = edges == 4 and active() == "edges"
    cc.app.key("Escape")
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT", json.dumps({"checks": checks, "seen": seen, "ok": all(checks.values())}, default=str))
cc.app.quit()

"""Smaller things, as clicked: an infinite line (Create > Infinite Line: two clicks, construction, drawn on past them);
Project with the Points filter (a body's corner alone, a fixed point); a construction line's midpoint snapped to from a
little way off along it; Circular Pattern starting on Bodies and turning to Features when one's clicked on the timeline.

    cleancad --no-recover --size 1400x900 --python tests/app/sketch_notes_ui.py

Prints RESULT {..., "ok": true|false}."""
import json

import cleancad as cc

checks = {}


def click(u, v, z=0.0):
    x, y = cc.app.project((u, v, z))
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(120)


try:
    d = cc.Design("notes")
    base = d.sketch("base", "XY")
    base.rect_center((0, 0), 40, 30)
    d.extrude("Block", base, 10)
    s = d.sketch("s", d.faces().normal("+Z").max("Z").first)
    s.point((70, 50))
    s.point((-70, -50))
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.command("snap_to_grid")
    cc.app.wait(200)
    z = 10.0
    # An infinite line through two clicks.
    cc.app.sketch_tool("infinite_line")
    click(-50, -40, z)
    click(-30, -45, z)
    cc.app.key("Escape")
    cc.app.wait(150)
    inf = [c for c in s._data()["curves"] if c.get("infinite")]
    checks["an infinite line, construction"] = len(inf) == 1 and inf[0].get("construction")
    # A construction line's midpoint, snapped to from along it (a point placed a little off the middle, on the line).
    c = s.line((-50, 35), (-10, 35))
    s.construction(c)
    cc.app.wait(150)
    cc.app.sketch_tool("point")
    click(-30 + 1.5, 35, z)
    cc.app.key("Escape")
    cons = [k for k in s._data().get("constraints", []) if k.get("type") == "midpoint" and str(c) in k.get("refs", [])]
    checks["a construction line's midpoint snapped to from along it"] = len(cons) == 1
    # Project, Points: a corner of the block alone.
    cc.app.sketch_tool("project")
    cc.app.wait(200)
    cc.app.set_widget("command:selection_filter", "Points")
    click(19, 14, z)   # near the block's (20, 15) corner, on its top face
    cc.app.key("Return")
    cc.app.wait(300)
    projected = [p for p in s.points if "." in p]
    curves = [k for k in s._data().get("projections", [])]
    checks["Project > Points: one fixed point, no curve"] = len(projected) == 1 and curves and "vertices" in curves[-1] \
        and not [cv for cv in s.curves if "." in cv["id"]]
    if projected:
        px, py = s.points[projected[0]]
        checks["at the corner"] = abs(px - 20) < 1e-6 and abs(py - 15) < 1e-6
    cc.app.finish_sketch()
    cc.app.wait(200)
    # Pattern: Bodies to start; a feature clicked on the timeline turns it to Features.
    cc.app.command("circular_pattern")
    cc.app.wait(200)
    checks["Circular Pattern starts on Bodies"] = cc.app.widget_text("command:pattern_type") == "Bodies"
    i = [t[0] for t in d.timeline()].index("Block")
    cc.app.mouse("click", 20 + 30 * i, 18, widget="timeline")
    cc.app.wait(200)
    checks["a feature clicked on the timeline: Features"] = cc.app.widget_text("command:pattern_type") == "Features"
    cc.app.key("Escape")
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT", json.dumps({"checks": checks, "ok": all(checks.values())}))
cc.app.quit()

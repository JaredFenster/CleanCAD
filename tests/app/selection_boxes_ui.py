"""SolidWorks' selection boxes, everywhere: each selection field lists what it holds, a row each with an x that takes it out,
single picks too (a circular pattern's axis had no way out), an edited feature's stored picks as well, and the sketch's own
dialogs (the circular pattern's centre point) the same.
"""
import json, math, os, traceback

import cleancad as cc

SP = os.environ.get("CLEANCAD_SHOTS", ".")
out = {}
vis = lambda n: bool(cc.app.visible_widget(n))
try:
    d = cc.Design("Boxes")
    s = d.sketch("s", "XY"); s.circle((0, 0), d="60 mm"); d.extrude("Disc", s, 5)
    k = d.sketch("k", "XY"); k.circle((20, 0), d="6 mm"); d.extrude("Hole", k, 5, op="cut")
    cc.app.view("iso"); cc.app.fit(); cc.app.wait(300)
    cc.app.command("circular_pattern"); cc.app.wait(500)
    cc.app.set_widget("command:pattern_type", "Faces"); cc.app.wait(200)   # (it opens on Bodies: the hole's face is wanted)
    hole = [f for f in d.faces("Body1").type("cylinder") if abs(f.get("r", 0) - 3) < 1e-6][0]["topo"]
    for deg in range(0, 360, 20):
        a = math.radians(deg); p = (20 + 2.99 * math.cos(a), 2.99 * math.sin(a), 2.5)
        x, y = cc.app.project(p); h = cc.app.pick(x, y)
        if h and h.get("topo") == hole:
            cc.app.mouse("move", x, y); cc.app.mouse("click", x, y); break
    cc.app.wait(300)
    # The axis: Z (shown for an Axis field), clicked.
    cc.app.mouse("click", 5, 5, widget="command:axis"); cc.app.wait(200)
    x, y = cc.app.project((0, 0, 9)); cc.app.mouse("move", x, y); cc.app.mouse("click", x, y); cc.app.wait(500)
    # (A compact field, SolidCraft's: its picks folded out by its arrow, and so they stay.)
    if vis("command:axis:list") and not vis("command:axis:rows"):
        cc.app.mouse("click", 5, 5, widget="command:axis:list"); cc.app.wait(200)
    out["axis_row"] = vis("command:remove_axis_0")
    cc.app.screenshot(SP + "/jboxes1.png", -1)
    cc.app.mouse("click", 5, 5, widget="command:remove_axis_0"); cc.app.wait(400)
    out["axis_removed"] = not vis("command:remove_axis_0")
    out["axis_field"] = cc.app.widget_text("command:axis") if False else None
    # Picked again, then OK; edited from the timeline: the stored axis listed, and removable.
    x, y = cc.app.project((0, 0, 9)); cc.app.mouse("move", x, y); cc.app.mouse("click", x, y); cc.app.wait(400)
    cc.app.key("Return"); cc.app.wait(800)
    out["made"] = [t[:3] for t in d.timeline()]
    n = len(d.timeline())
    cc.app.mouse("double", 20 + 30 * (n - 1), 18, widget="timeline"); cc.app.wait(800)
    out["edit_axis_row"] = vis("command:remove_axis_0")
    cc.app.screenshot(SP + "/jboxes2.png", -1)
    cc.app.key("Escape"); cc.app.wait(300)
    # The sketch's Circular Pattern: the centre listed and removable.
    q = d.sketch("q", "XY"); c = q.circle((10, 0), r=2); q.point((0, 0))
    cc.app.edit_sketch(q); cc.app.view("top"); cc.app.wait(300)
    cc.app.sketch_tool("circular_pattern"); cc.app.wait(400)
    x, y = cc.app.project((12, 0, 0)); cc.app.mouse("move", x, y); cc.app.mouse("click", x, y); cc.app.wait(300)
    out["sketch_items_row"] = vis("command:remove_objects_0")
    cc.app.mouse("click", 5, 5, widget="command:center_point"); cc.app.wait(200)
    x, y = cc.app.project((0, 0, 0)); cc.app.mouse("move", x, y); cc.app.mouse("click", x, y); cc.app.wait(300)
    out["sketch_center_row"] = vis("command:remove_center_point_0")
    cc.app.screenshot(SP + "/jboxes3.png", -1)
    if out["sketch_center_row"]:
        cc.app.mouse("click", 5, 5, widget="command:remove_center_point_0"); cc.app.wait(300)
        out["sketch_center_removed"] = not vis("command:remove_center_point_0")
except Exception:
    out["error"] = traceback.format_exc()
want = ["axis_row", "axis_removed", "edit_axis_row", "sketch_items_row", "sketch_center_row", "sketch_center_removed"]
failed = [k for k in want if not out.get(k)] + (["error"] if "error" in out else [])
print("RESULT", json.dumps({"checks": len(want), "failed": failed, "out": out if failed else None, "ok": not failed}, default=str))
cc.app.quit()

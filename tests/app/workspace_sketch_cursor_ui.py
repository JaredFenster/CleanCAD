"""A split must not add the top-level window position to the sketch input a second time."""
import json
import math
import traceback

import cleancad as cc


checks = {}


def check(name, ok, detail):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", detail, flush=True)


def main_pane():
    panes = cc.app.ui_state()["workspace"]["panes"]
    return next(p for p in panes if p["id"] == 0)


def main():
    first = cc.Design("First")
    first.sketch("Profile", "XY")
    second = cc.Design("Second")
    sketch = second.sketch("Profile", "YZ")
    # A maximized window can mask the error along one axis.
    cc.app.post_input([dict(at=0, kind="move_window", pane=0, x=147, y=87)])
    cc.app.wait(200)
    origin = main_pane()["view_rect"][:2]
    for command in ("split_right", "split_below"):
        cc.app.command(command)
        cc.app.wait(250)
        pane = main_pane()
        check(command + " keeps the first viewport anchored",
              pane["view_rect"][:2] == origin and len(cc.app.ui_state()["workspace"]["panes"]) == 2,
              (origin, pane["view_rect"]))
        cc.app.command("move_to_main_window")
        cc.app.wait(200)
        pane = main_pane()
        check(command + " rejoins without shifting the viewport",
              pane["view_rect"][:2] == origin and len(cc.app.ui_state()["workspace"]["panes"]) == 1,
              (origin, pane["view_rect"]))

    cc.app.view("left")
    cc.app.edit_sketch(sketch)
    cc.app.wait(450)
    for grid, uv in ((True, (20, 20)), (False, (-31.25, -22.75))):
        if cc.app.ui_state()["snap_to_grid"] != grid:
            cc.app.command("snap_to_grid")
        cc.app.sketch_tool("point")
        x, y = cc.app.project(sketch.to_world(uv))
        # Anchor input to the original screen location. Using only the view's
        # local project/mouse round trip would cancel a bad global offset.
        left, top = main_pane()["view_rect"][:2]
        click = (origin[0] + x - left, origin[1] + y - top)
        cc.app.mouse("move", *click)
        cc.app.wait(50)
        snap = cc.app.ui_state()["sketch_editor"]["snap"]
        label = "grid on" if grid else "grid off"
        hover = cc.app.project(sketch.to_world((snap["u"], snap["v"])))
        check(label + " crosshair under pointer", snap["grid"] == grid and math.dist(hover, (x, y)) < 0.8,
              ((x, y), hover))
        before = set(sketch.points)
        cc.app.mouse("click", *click)
        cc.app.wait(100)
        placed = [cc.app.project(sketch.to_world(p)) for p in set(sketch.points) - before]
        check(label + " click places the point under pointer",
              len(placed) == 1 and math.dist(placed[0], (x, y)) < 0.8, ((x, y), placed))
    cc.app.finish_sketch()


try:
    main()
except Exception:
    traceback.print_exc()
    checks["ran to end"] = False
print("RESULT", json.dumps({"ok": all(checks.values()), "checks": len(checks),
                            "failed": [k for k, v in checks.items() if not v]}), flush=True)
cc.app.quit()

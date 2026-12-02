"""Live meshes and the length legend through pending drive, play, and undo."""
import faulthandler
import json
import os
from pathlib import Path
import traceback
import cleancad as cc

faulthandler.dump_traceback_later(45)
checks = []
shots = Path(os.environ.get("CLEANCAD_SHOTS", "."))


def check(name, ok):
    checks.append((name, bool(ok)))
    print("CHECK", name, bool(ok), flush=True)


try:
    print("Create private mechanism", flush=True)
    d = cc.Design("Live display")
    fixed = d.component("Base")
    d.box("Base body", 4, 4, 2)
    d.activate()
    moving = d.component("Lid")
    d.box("Lid body", 10, 2, 2)
    d.activate()
    d.ground(fixed)
    d.as_built_joint("Hinge", "revolute", fixed, moving, origin=d.origin(point=(0, 0, 0), z=(0, 0, 1)))
    print("Create attached tendon", flush=True)
    t = cc.tendon.create(d, "Cable", path=[cc.tendon.anchor((20, 0, 0)), cc.tendon.anchor((10, 0, 0), occurrence=moving)])
    print("Show mechanism", flush=True)
    cc.app.show(d)
    cc.app.view("top")
    cc.app.fit()
    cc.app.wait(80)
    print("Capture reference", flush=True)
    cc.tendon.length_reference(d, capstan_radius=5, scale=2)
    cc.app.wait(80)
    check("readout appears", cc.app.visible_widget("tendon:lengths"))
    print("Drive", flush=True)
    d.drive("Hinge", 60, commit=False)
    cc.app.wait(80)
    row = cc.app.ui_state()["tendons"][0]
    print("ROW", row, flush=True)
    check("live tube moves", row["visible"] and row["bounds_max_mm"][1] > 8)
    check("live change and turns", row["change_mm"] > 7 and row["capstan_turns"] > .2)
    for theme in ("light", "dark"):
        cc.app.theme(theme)
        cc.app.screenshot(str(shots / ("live-" + theme + ".png")))
    d.revert_position()
    cc.app.command("multiple_views")
    cc.app.command("activate_view_4")
    cc.app.play("Hinge", from_=0, to=20, duration=.3)
    state = cc.app.ui_state()
    row = state["tendons"][0]
    check("play updates tube and readout", row["visible"] and row["bounds_max_mm"][1] > 3 and abs(row["length_mm"] - t.length()) < 1e-7)
    check("live tendon playback survives pane activation", state["active_view"] == 3 and len(state["view_panes"]) == 4 and
          all(p["objects"] > 0 and p["frames"] > 0 for p in state["view_panes"]))
    cc.app.screenshot(str(shots / "live-four-views.png"))
    cc.tendon.length_display(d, False)
    cc.app.wait(80)
    check("readout hides", not cc.app.visible_widget("tendon:lengths"))
    cc.app.command("single_view")
    cc.app.close(d, answer="discard")
except Exception:
    traceback.print_exc()
    checks.append(("exception", False))
faulthandler.cancel_dump_traceback_later()
print("RESULT", json.dumps(dict(ok=all(ok for _, ok in checks), checks=checks)), flush=True)
cc.app.quit()

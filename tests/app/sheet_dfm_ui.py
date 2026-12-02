"""Sheet metal in the window: the Flange dialog's Wall Profile, Height Type (To Object), Bend Position and Align a Face, and
Inspect > Sheet Metal Check's panel (a row clicked selects its faces).

cleancad --no-recover --size 1400x900 --python tests/app/sheet_dfm_ui.py
"""
import json
import math
import os
import traceback

import cleancad as cc

checks = []
T, R, K = 2.0, 1.0, 0.44


def check(name, ok, info=""):
    checks.append((name, bool(ok), info))
    print(("ok   " if ok else "FAILED ") + name + ("  " + str(info) if info and not ok else ""), flush=True)


def until(fn, ms=6000):
    for _ in range(ms // 50):
        if fn():
            return True
        cc.app.wait(50)
    return fn()


def click(p):
    cc.app.mouse("move", p[0], p[1])
    cc.app.wait(80)
    cc.app.mouse("click", p[0], p[1])
    cc.app.wait(150)


def bbox(d):
    return d.bodies[0]["bbox"]


def scenario():
    shots = os.environ.get("CLEANCAD_SHOTS", "")
    d = cc.Design("sheet dfm")
    d.sheet_rule("Rule", thickness=T, bend_radius=R, k_factor=K)
    s = d.sketch("sk", "XY")
    s.rect((0, 0), (80, 50))
    s.circle((40, 3), d=3.4)                          # too near the front edge: a finding
    d.flange("Base", s)
    leg = d.sketch("leg", "XY")
    leg.polyline((80, 10), (110, 20), (110, 30), (80, 40), closed=True)   # a tapered leg past the right edge
    blk = d.sketch("blk", "XY")
    blk.rect((-20, 0), (-10, 50))
    d.extrude("Block", blk, 30, op="new")             # what the left wall sits against, and reaches up to
    assert not d.errors, d.errors
    sheet = d.bodies[0]["name"]

    # ---- A wall from a profile: the edge, then Wall Profile and the leg's region.
    cc.app.view("top")
    cc.app.wait(300)
    cc.app.command("flange")
    cc.app.wait(150)
    check("Wall Profile is offered", cc.app.visible_widget("command:wall_profile"))
    check("Bend Position is offered", cc.app.visible_widget("command:bend_position"))
    check("Height Type is offered", cc.app.visible_widget("command:height_type"))
    check("Bend Relief is offered", cc.app.visible_widget("command:bend_relief"))
    click(cc.app.project((80, 45, T)))                # the right edge (clear of the leg)
    cc.app.mouse("click", 5, 5, widget="command:wall_profile")
    cc.app.wait(100)
    click(cc.app.project((95, 25, 0)))                # the leg's region
    cc.app.wait(200)
    check("with a profile the height goes", not cc.app.visible_widget("command:height"), cc.app.ui_state().get("feature_dialog"))
    cc.app.wait(300)
    cc.app.key("Return")
    sector = math.pi / 4 * ((R + T) ** 2 - R ** 2)
    plate = (80 * 50 - math.pi * 1.7 ** 2) * T
    expected = plate + sector * 30 + (30 + 10) / 2 * 30 * T
    check("the leg is a wall", until(lambda: len(d.timeline()) == 7 and abs(d.bodies[0]["volume"] - expected) < 0.5),
          (d.bodies[0]["volume"], expected, d.errors))
    data = d._feature(d.timeline()[-1][0])["data"]
    check("its data has the profile", "profile" in data and "height" not in data, data)
    check("as high as drawn", abs(bbox(d)[1][2] - (T + R + 30)) < 1e-3, bbox(d))
    if shots:
        cc.app.view("home")
        cc.app.mouse("move", 3, 3)
        cc.app.wait(200)
        cc.app.screenshot(os.path.join(shots, "sheet_wall_profile.png"))

    # Edited: the profile comes back; Bend Position Inside puts its outside face where the edge was.
    n = len(d.timeline())
    cc.app.mouse("double", 20 + 30 * (n - 1), 18, widget="timeline")
    cc.app.wait(300)
    check("edit shows the profile", "1" in cc.app.widget_text("command:wall_profile") or "region" in cc.app.widget_text("command:wall_profile").lower(),
          cc.app.widget_text("command:wall_profile"))
    cc.app.set_widget("command:bend_position", "Inside")
    cc.app.set_widget("command:bend_relief", "Rectangular")
    cc.app.wait(300)
    cc.app.key("Return")
    check("inside: the wall's outside face on the edge", until(lambda: abs(bbox(d)[1][0] - 80) < 1e-3 and not d.errors), (bbox(d), d.errors))
    data = d._feature(d.timeline()[-1][0])["data"]
    check("its data: inside, with relief", data.get("position") == "inside" and data.get("relief") == "rectangular", data)
    relief = [f for f in d.sheet_check() if f["rule"].startswith("relief")]
    check("its relief passes the check", not relief, relief)

    # ---- The left edge: up to the block's top (To Object), its outside face on the block's far side (Align a Face).
    cc.app.view("top")
    cc.app.wait(300)
    cc.app.command("flange")
    cc.app.wait(150)
    click(cc.app.project((0, 25, T)))
    cc.app.set_widget("command:height_type", "To Object")
    cc.app.wait(150)
    check("To Object: Up To instead of Height", cc.app.visible_widget("command:up_to") and not cc.app.visible_widget("command:height"))
    cc.app.mouse("click", 5, 5, widget="command:up_to")
    cc.app.wait(100)
    click(cc.app.project((-15, 25, 30)))              # the block's top
    cc.app.set_widget("command:bend_position", "Align a Face")
    cc.app.wait(150)
    check("Align a Face: Align To and Aligned Face", cc.app.visible_widget("command:align_to") and cc.app.visible_widget("command:aligned_face"))
    cc.app.view("left")
    cc.app.wait(300)
    cc.app.mouse("click", 5, 5, widget="command:align_to")
    cc.app.wait(100)
    click(cc.app.project((-20, 25, 15)))              # the block's far side
    cc.app.wait(400)
    cc.app.key("Return")
    check("the left wall: up to z 30, its outside face at x -20",
          until(lambda: len(d.timeline()) == 8 and not d.errors and abs(bbox(d)[0][0] + 20) < 1e-3),
          (bbox(d), d.errors))
    wall = d.sheet_info(sheet)["walls"][-1]
    check("its top on the block's top", abs(wall["top"]["point"][2] - 30) < 1e-6, wall["top"])
    check("its outside face on the block's side", abs(wall["outer"]["point"][0] + 20) < 1e-6, wall["outer"])
    data = d._feature(d.timeline()[-1][0])["data"]
    check("its data: to, align_to, align", "to" in data and "align_to" in data and data.get("align") == "outside" and "height" not in data, data)
    if shots:
        cc.app.view("home")
        cc.app.mouse("move", 3, 3)
        cc.app.wait(200)
        cc.app.screenshot(os.path.join(shots, "sheet_align.png"))

    # ---- Sheet Metal Check: the panel, a row clicked selects its faces.
    cc.app.view("home")
    cc.app.wait(200)
    specs = {c["id"]: c for c in cc.app.command_specs()}
    check("Sheet Metal Check is a command", "sheet_metal_check" in specs, sorted(k for k in specs if "sheet" in k))
    cc.app.command("sheet_metal_check")
    check("it checks off the window's thread, then lists", until(lambda: (cc.app.ui_state().get("view_tool") or {}).get("busy") is False))
    state = cc.app.ui_state().get("view_tool") or {}
    found = state.get("findings", [])
    check("the panel lists findings", state.get("tool") == "sheet_check" and found, state)
    py = d.sheet_check()
    check("the same as d.sheet_check", sorted(f["rule"] for f in found) == sorted(f["rule"] for f in py), (found, py))
    edge = next((i for i, f in enumerate(found) if f["rule"] == "hole_edge"), None)
    check("the hole near the edge is there", edge is not None, found)
    check("status says how many", str(len(found)) in cc.app.widget_text("sheetcheck:status"), cc.app.widget_text("sheetcheck:status"))
    if edge is not None:
        cc.app.set_widget("sheetcheck:list", edge)
        cc.app.wait(200)
        sel = cc.app.selection()
        want = set(found[edge]["faces"])
        check("a row selects its faces and edge", {s["topo"] for s in sel if s["kind"] == "face"} == want and any(s["kind"] == "edge" for s in sel),
              (sel, found[edge]))
    if shots:
        cc.app.mouse("move", 3, 3)
        cc.app.wait(200)
        cc.app.screenshot(os.path.join(shots, "sheet_check_panel.png"))
    # Fixed in the design, the panel follows.
    d.edit("Rule", checks={"hole_edge": None, "relief_width": None, "relief_depth": None, "flange_length": None, "hole_bend": None})
    check("the rules kept on the sheet rule take", until(lambda: not [f for f in (cc.app.ui_state().get("view_tool") or {}).get("findings", [])
                                                                      if f["rule"] == "hole_edge"]), cc.app.ui_state().get("view_tool"))
    cc.app.mouse("click", 5, 5, widget="sheetcheck:close")
    cc.app.wait(200)
    check("closed", not cc.app.visible_widget("sheetcheck:panel"))


try:
    scenario()
except Exception:
    traceback.print_exc()
    checks.append(("scenario ran", False, "exception"))
bad = [c for c in checks if not c[1]]
print("RESULT " + json.dumps({"ok": not bad, "passed": len(checks) - len(bad), "failed": [c[0] for c in bad]}), flush=True)
cc.app.quit()

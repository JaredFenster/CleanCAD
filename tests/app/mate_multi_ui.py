"""SolidWorks' Mate dialog kept open: several mates between the same two parts in one Mate feature (Add Mate), listed
with an x each, the moving part's freedom said as they're added ("Fully constrained" at the end), Flip, and the feature
opened again from the timeline with its mates listed. A third pick adds the pair picked; one that would over-constrain is left out. A block standing flush on a grounded plate's corner, so no mate
moves it: front faces coincident, right faces coincident, its top 10 mm over the plate's.

    cleancad --no-recover --size 1400x900 --python tests/app/mate_multi_ui.py

Prints RESULT {..., "ok": true|false}."""
import json, os, traceback

import cleancad as cc

SP = os.environ.get("CLEANCAD_SHOTS", ".")
out = {}
checks = {}


def click(p):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(250)


def what(p):
    x, y = cc.app.project(p)
    h = cc.app.pick(x, y)
    return (h or {}).get("body"), (h or {}).get("kind")


def dof():
    cc.app.wait(900)
    return cc.app.widget_text("command:mate_dof") if cc.app.visible_widget("command:mate_dof") else ""


try:
    d = cc.Design("MultiMate")
    s = d.sketch("plate", "XY")
    s.rect_center((0, 0), 60, 40)
    d.extrude("Plate", s, 5, op="component")
    plate = d.occurrences[0]["path"]
    d.ground(plate, True)
    k = d.sketch("block", "XY")
    k.rect((20, -20), (30, -10))
    d.extrude("Block", k, 10, op="component")
    block = [o["path"] for o in d.occurrences if o["path"] != plate][0]
    d.move_occurrence(block, z=5)
    cc.app.view("iso")
    cc.app.fit()
    cc.app.wait(300)
    out["faces_seen"] = [what(p) for p in [(25, -20, 10), (0, -20, 2.5), (30, -15, 10), (30, 0, 2.5), (27, -12, 15), (-15, 12, 5)]]

    cc.app.command("mate")
    cc.app.wait(300)
    out["no_dof_before_picks"] = dof()
    # 1. The fronts.
    click((25, -20, 10))
    click((0, -20, 2.5))
    out["kind1"] = cc.app.widget_text("command:standard_mates")
    out["dof1"] = dof()
    cc.app.mouse("click", 10, 10, widget="command:add_mate")
    cc.app.wait(300)
    out["mates_after_1"] = cc.app.visible_widget("command:remove_mate_0")
    out["entities_cleared"] = not cc.app.visible_widget("command:remove__entities_0")
    # 2. The right faces; then the next pick (the block's top) adds them, as a third pick does.
    click((30, -15, 10))
    click((30, 0, 2.5))
    out["dof2"] = dof()
    click((27, -12, 15))
    cc.app.wait(300)
    out["mates_after_2"] = [cc.app.visible_widget("command:remove_mate_%d" % i) for i in range(3)]
    out["third_pick_kept"] = cc.app.visible_widget("command:remove__entities_0") and not cc.app.visible_widget("command:remove__entities_1")
    # 3. ... and the plate's top, 10 mm apart.
    click((-15, 12, 5))
    cc.app.mouse("click", 10, 10, widget="command:standard_mates:distance")
    cc.app.wait(200)
    cc.app.set_widget("command:distance", "10 mm")
    out["dof3"] = dof()
    # Flip: the alignment the other way, and back.
    before = cc.app.widget_text("command:mate_alignment")
    cc.app.mouse("click", 10, 10, widget="command:flip")
    cc.app.wait(200)
    flipped = cc.app.widget_text("command:mate_alignment")
    cc.app.mouse("click", 10, 10, widget="command:flip")
    cc.app.wait(200)
    out["flip"] = [before, flipped, cc.app.widget_text("command:mate_alignment")]
    out["dof3_again"] = dof()
    cc.app.screenshot(SP + "/mate_multi1.png", -1)
    click((25, -20, 10))   # the block's front: the distance mate is added
    click((-15, 12, 5))    # with the plate's top: coincident, which can't hold with the others
    cc.app.wait(600)
    click((30, -15, 10))   # a next pick: that pair isn't added
    cc.app.wait(400)
    out["refused"] = cc.app.widget_text("prompt:text")
    out["listed_after_refusal"] = [cc.app.visible_widget("command:remove_mate_%d" % i) for i in range(4)]
    w0 = d.world(block)
    cc.app.key("Return")
    cc.app.wait(900)
    out["dialog_after_ok"] = cc.app.ui_state().get("dialog")
    out["timeline"] = [t[:3] for t in d.timeline()]
    out["errors"] = d.errors
    out["moved"] = max(abs(a - b) for a, b in zip(w0, d.world(block)))
    occ = {o.get("path"): o for o in d.assembly().get("occurrences", [])}
    out["block_dof"] = (occ.get(block, {}).get("free_dof"), occ.get(block, {}).get("fully_constrained"))
    out["rows"] = [r["text"] for r in cc.app.rows("browser:tree") if r["key"].startswith("occurrence:")]
    # Edited from the timeline: the first mate in the fields, the other two listed.
    names = [t[0] for t in d.timeline()]
    mate = [t[0] for t in d.timeline() if t[1] == "joint"][0]
    cc.app.mouse("double", 20 + 30 * names.index(mate), 18, widget="timeline")
    cc.app.wait(700)
    out["edit_listed"] = [cc.app.visible_widget("command:remove_mate_%d" % i) for i in range(4)]
    out["edit_picks_empty"] = not cc.app.visible_widget("command:remove__entities_0")
    out["edit_dof"] = dof()
    cc.app.screenshot(SP + "/mate_multi2.png", -1)
    # One taken out: no longer fully held.
    cc.app.mouse("click", 5, 5, widget="command:remove_mate_1")
    cc.app.wait(300)
    out["dof_after_remove"] = dof()
    cc.app.key("Escape")
    cc.app.wait(300)
    out["after_cancel"] = len([t for t in d.timeline() if t[1] == "joint"]), d.errors
except Exception:
    out["error"] = traceback.format_exc()

print("OUT", json.dumps(out, default=str))
checks["no error"] = "error" not in out
checks["the counter there before the picks"] = "pick two entities" in str(out.get("no_dof_before_picks"))
checks["coincident suggested"] = out.get("kind1") == "Coincident"
checks["one mate: three free"] = "<b>3</b>" in str(out.get("dof1"))
checks["added: listed, the picks cleared"] = out.get("mates_after_1") is True and out.get("entities_cleared") is True
checks["two mates: one free"] = "<b>1</b>" in str(out.get("dof2"))
checks["a third pick adds the pair, and starts the next"] = out.get("mates_after_2") == [True, True, False] and out.get("third_pick_kept") is True
checks["a pair that over-constrains isn't added, and says why"] = "isn't added" in str(out.get("refused")) and out.get("listed_after_refusal") == [True, True, True, False]
checks["three mates: fully constrained"] = "fully constrained" in str(out.get("dof3"))
checks["flip turns the alignment and back"] = (len(set(out.get("flip", [])[:2])) == 2 and out["flip"][0] == out["flip"][2])
checks["closed on OK"] = not out.get("dialog_after_ok")
checks["one Mate feature"] = len([t for t in out.get("timeline", []) if t[1] == "joint"]) == 1 and out.get("errors") == {}
checks["the block stays where it stood"] = out.get("moved", 1) < 1e-6
checks["the block fully constrained"] = out.get("block_dof") == (0, True)
checks["no mark on a fully held part, (f) on the grounded one"] = sorted(r[:3] for r in out.get("rows", [])) == ["(f)", "Com"]
checks["edited: all three listed, the picks empty for the next"] = out.get("edit_listed") == [True, True, True, False] and out.get("edit_picks_empty") is True
checks["edited: fully constrained"] = "fully constrained" in str(out.get("edit_dof"))
checks["one taken out: free again"] = "<b>1</b>" in str(out.get("dof_after_remove"))
checks["cancel keeps the feature as it was"] = out.get("after_cancel") == (1, {}) or out.get("after_cancel") == [1, {}]
for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT", json.dumps({"checks": checks, "ok": all(checks.values())}))
cc.app.quit()

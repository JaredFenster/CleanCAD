"""Tendon add-in forms, ordered picking, preview, undo, motion and lifecycle."""
import json
import os
from pathlib import Path
import traceback
import faulthandler

import cleancad as cc
from cleancad import addins
faulthandler.dump_traceback_later(45)

# Exercise bundled discovery through the ordinary Scripts and Add-ins panel.
shots = Path(os.environ.get("CLEANCAD_SHOTS", "."))
checks = []


def check(name, ok):
    checks.append((name, bool(ok)))
    print(("ok " if ok else "FAILED ") + name, flush=True)


def click(name):
    cc.app.mouse("click", 5, 5, widget=name)
    cc.app.wait(80)


def scenario():
    d = cc.Design("Tendon UI")
    d.cylinder("Guide", 10, 3)
    results = cc.app.screenshots([{"view": (0, 89), "path": str(shots / "tuple-view.png")}])
    check("dictionary screenshot accepts yaw and pitch", len(results) == 1 and Path(results[0]).is_file())
    before = d._definition()
    addins.start("tendon")
    cc.app.command("tendon_rebind")
    check("reference rebinding command opens", cc.app.visible_widget("addin:tendon_rebind:panel"))
    click("addin:tendon_rebind:cancel")
    cc.app.command("tendon_new")
    check("editor opens", cc.app.visible_widget("addin:tendon_editor:panel"))
    cc.app.set_widget("addin:tendon_editor:point", "-20, -5.4, 0")
    click("addin:tendon_editor:add_point")
    cc.app.set_widget("addin:tendon_editor:kind", "roller")
    edge = d.edges("Body1").type("circle").min("Z").first
    cc.app.select([edge])
    click("addin:tendon_editor:pick")
    cc.app.set_widget("addin:tendon_editor:kind", "anchor")
    cc.app.set_widget("addin:tendon_editor:point", "20, 5.4, 0")
    click("addin:tendon_editor:add_point")
    click("addin:tendon_editor:preview")
    check("preview leaves document unchanged", d._definition() == before)
    cc.app.grab_panel("addin:tendon_editor:panel", str(shots / "editor-light.png"))
    click("addin:tendon_editor:ok")
    check("OK creates a native tendon body", len(cc.tendon.all_tendons(d)) == 1 and len(d.bodies) == 2)
    check("view selection appends the roller", cc.tendon.all_tendons(d)[0].data["path"][1]["radius"] == 5.4)
    d.undo()
    check("one undo removes tendon", not cc.tendon.all_tendons(d) and len(d.bodies) == 1)
    d.redo()
    cc.app.command("tendon_edit")
    click("addin:tendon_choose:ok")
    cc.app.set_widget("addin:tendon_editor:index", "3")
    click("addin:tendon_editor:load")
    cc.app.set_widget("addin:tendon_editor:point", "30, 5.4, 0")
    click("addin:tendon_editor:replace")
    click("addin:tendon_editor:ok")
    check("edit replaces an ordered element", cc.tendon.all_tendons(d)[0].data["path"][2]["point"][0] == 30)
    d.undo()
    cc.app.command("tendon_display")
    cc.app.set_widget("addin:tendon_display:visibility", "Hide")
    click("addin:tendon_display:ok")
    check("display visibility is saved and undoable", not cc.tendon.all_tendons(d)[0].data["visible"])
    d.undo()
    cc.app.command("tendon_new")
    cc.app.key("Escape", widget="addin:tendon_editor:name")
    check("Esc discards draft", len(cc.tendon.all_tendons(d)) == 1)
    cc.app.command("tendon_hardware")
    click("addin:tendon_hardware:preview")
    cc.app.grab_panel("addin:tendon_hardware:panel", str(shots / "roller-light.png"))
    cc.app.theme("dark")
    cc.app.grab_panel("addin:tendon_hardware:panel", str(shots / "roller-dark.png"))
    click("addin:tendon_hardware:cancel")
    cc.app.theme("light")
    cc.app.command("tendon_hardware")
    cc.app.set_widget("addin:tendon_hardware:kind", "Post kit")
    click("addin:tendon_hardware:fields")
    cc.app.set_widget("addin:tendon_hardware:sites", "15, 0, 0")
    click("addin:tendon_hardware:preview")
    cc.app.grab_panel("addin:tendon_hardware:panel", str(shots / "post-kit-light.png"))
    click("addin:tendon_hardware:ok")
    kit = cc.app.design()
    check("MF63 dialog creates seven assembled bodies", len(kit.bodies) == 7 and not kit.errors)
    cc.app.close(kit, answer="discard")
    print("Building motion fixture", flush=True)
    # A dynamic tendon is deformed in every native motion frame.
    assembly = cc.Design("Tendon motion UI")
    fixed = assembly.component("Fixed")
    assembly.box("Base", 5, 5, 2)
    assembly.activate()
    moving = assembly.component("Moving")
    assembly.box("Arm", 5, 2, 2)
    assembly.activate()
    assembly.ground(fixed)
    assembly.as_built_joint("Pitch", "revolute", fixed, moving, origin=assembly.origin(point=(0, 0, 0), z=(0, 0, 1)))
    t = cc.tendon.create(assembly, "Cable", path=[cc.tendon.anchor((20, 0, 0)), cc.tendon.anchor((10, 0, 0), occurrence=moving)])
    assembly.save_pose("Closed")
    cc.app.fit()
    print("Opening length display form", flush=True)
    cc.app.command("tendon_display")
    cc.app.set_widget("addin:tendon_display:mode", "Length change")
    cc.app.set_widget("addin:tendon_display:capstan_radius", "5")
    cc.app.set_widget("addin:tendon_display:scale", "2")
    print("Accepting length display form", flush=True)
    click("addin:tendon_display:ok")
    check("live readout opens", cc.app.visible_widget("tendon:lengths"))
    closed = cc.app.ui_state()["tendons"][0]
    assembly.drive("Pitch", 60, commit=False)
    cc.app.wait(80)
    live = cc.app.ui_state()["tendons"][0]
    check("pending move replaces visible mesh", live["visible"] and live["bounds_max_mm"][1] > 8 and closed["bounds_max_mm"][1] < 1)
    check("live table follows pending drive", abs(live["length_mm"] - t.length()) < 1e-7 and live["change_mm"] > 7 and live["capstan_turns"] > .2)
    check("length legend colours saturate", live["color"] == "#dc4232")
    cc.app.grab_panel("tendon:readout", str(shots / "length-light.png"))
    cc.app.theme("dark")
    cc.app.grab_panel("tendon:readout", str(shots / "length-dark.png"))
    cc.app.theme("light")
    assembly.revert_position()
    cc.app.wait(50)
    check("revert restores live mesh and readout", abs(cc.app.ui_state()["tendons"][0]["change_mm"]) < 1e-7)
    cc.app.play("Pitch", from_=0, to=20, duration=.3)
    check("native motion updates length", t.length() > 10.5)
    played = cc.app.ui_state()["tendons"][0]
    check("native play deforms the displayed body", played["visible"] and played["bounds_max_mm"][1] > 3)
    check("native play updates length and turns", abs(played["length_mm"] - t.length()) < 1e-7 and played["capstan_turns"] > 0)
    cc.app.screenshot(str(shots / "motion.png"))
    assembly.pose("Closed")
    cc.app.wait(50)
    check("pose restores reference display", abs(cc.app.ui_state()["tendons"][0]["change_mm"]) < 1e-7)
    cc.tendon.length_display(assembly, False)
    cc.app.wait(50)
    check("length display can be stopped", not cc.app.visible_widget("tendon:lengths"))
    addins.stop("tendon")
    check("stop removes commands", cc.app.command("tendon_new") is False)
    addins.start("tendon")
    cc.app.command("tendon_new")
    check("restart restores commands", cc.app.visible_widget("addin:tendon_editor:panel"))
    addins.stop("tendon")
    cc.app.close(assembly, answer="discard")
    cc.app.close(d, answer="discard")


try:
    scenario()
except Exception:
    traceback.print_exc()
    checks.append(("scenario completed", False))
bad = [name for name, ok in checks if not ok]
faulthandler.cancel_dump_traceback_later()
print("RESULT " + json.dumps(dict(ok=not bad, passed=len(checks)-len(bad), failed=bad)), flush=True)
cc.app.quit()

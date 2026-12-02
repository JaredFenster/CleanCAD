"""Preferences > Keybindings, driven through the actual manager and keys, in an isolated headless app."""
import json
import os
import time
import traceback
import cleancad as cc

checks = {}


def check(name, ok, detail=""):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if ok else str(detail)[:600], flush=True)


def click(widget):
    cc.app.mouse("click", 6, 6, widget=widget)
    cc.app.wait(40)


def manager():
    cc.app.preferences("Keybindings")
    cc.app.wait(120)
    return {e["id"]: e for e in cc.app.ui_state()["keybindings"]}


def close_manager():
    cc.app.key("Escape", widget="preferences")
    cc.app.wait(80)


def assign(action, primary, alternate="", value="", replace=False):
    entries = manager()
    assert action in entries, (action, list(entries)[:20])
    cc.app.set_widget("keybindings:search", action)
    cc.app.click_row("keybindings:tree", action)
    cc.app.set_widget("keybindings:primary", primary)
    cc.app.set_widget("keybindings:alternate", alternate)
    if entries[action]["takes_value"]:
        cc.app.set_widget("keybindings:value", value)
    click("keybindings:replace" if replace else "keybindings:apply")
    message = cc.app.widget_text("keybindings:message")
    close_manager()
    return message


def ran(key, action):
    cc.app.triggered()
    cc.app.key(key)
    cc.app.wait(50)
    return action in cc.app.triggered()


try:
    d = cc.Design("Keybinding manager")
    s = d.sketch("Base", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("Block", s, 10)
    cc.app.view("home")
    cc.app.fit()
    entries = manager()
    reset_start = time.perf_counter()
    click("keybindings:reset_all")
    print("RESET_SECONDS", time.perf_counter() - reset_start, flush=True)
    check("commands and unopened feature fields are in the manager", "extrude" in entries and
          "control/tool/extrude/command:direction/symmetric" in entries, len(entries))
    check("navigation activities are bindable", "view/orbit/left" in entries and "activity/cancel" in entries)
    for action in ("control/tool/reference_manager/refs:locate", "control/tool/drive_joints/drive:mode/loop",
                   "control/tool/derive/derive:mirror/across_yz", "jog/rotation/increase",
                   "activity/panel/drawing/fit_drawing"):
        check("unopened activity is declared: " + action, action in entries)
    check("unopened tool is unavailable until opened", not entries["control/tool/reference_manager/refs:locate"]["available"])
    if os.environ.get("CLEANCAD_SHOTS"):
        cc.app.grab_widget("preferences", os.path.join(os.environ["CLEANCAD_SHOTS"], "keybindings.png"))
    close_manager()

    check("primary and alternate can be saved", "saved" in assign("fit", "Ctrl+Alt+1", "Ctrl+Alt+2").lower())
    check("new primary runs once", ran("Ctrl+Alt+1", "fit"))
    check("alternate runs", ran("Ctrl+Alt+2", "fit"))
    cc.app.view("top")
    cc.app.wait(350)
    camera = {k: v for k, v in cc.app.ui_state()["camera"].items() if k in ("yaw", "pitch", "distance", "target")}
    check("old command key is freed", not ran("F6", "fit"))
    if camera:
        check("old hardcoded fit fallback is freed", {k: v for k, v in cc.app.ui_state()["camera"].items() if k in camera} == camera)

    assign("home", "Ctrl+K, Ctrl+H")
    cc.app.triggered()
    cc.app.key("Ctrl+K")
    check("chord prefix does not run the action", "home" not in cc.app.triggered())
    check("chord completion runs the action", ran("Ctrl+H", "home"))
    message = assign("home", "Ctrl+Alt+1")
    check("conflict is explained without changing the binding", "conflict" in message.lower(), message)
    message = assign("home", "Ctrl+Alt+1", replace=True)
    check("replace transfers only the conflicting binding", ran("Ctrl+Alt+1", "home") and ran("Ctrl+Alt+2", "fit"), message)

    callbacks = []
    cc.app.add_command("keybindings_late_addin", "Late add-in command", lambda: callbacks.append("ran"))
    assign("keybindings_late_addin", "Ctrl+Alt+9")
    cc.app.key("Ctrl+Alt+9")
    check("new add-in commands are bindable", callbacks == ["ran"], callbacks)
    cc.app.remove_command("keybindings_late_addin")

    assign("control/tool/extrude/command:direction/symmetric", "Alt+1")
    assign("control/tool/extrude/command:flip", "Alt+2")
    assign("control/tool/extrude/command:distance", "Alt+3", value="7 mm")
    cc.app.command("extrude")
    cc.app.wait(100)
    x, y = cc.app.project((20, 15, 10))
    cc.app.mouse("click", x, y)
    cc.app.wait(150)
    cc.app.key("Alt+2")
    check("checkbox action is bindable", cc.app.ui_state()["feature_dialog"]["values"]["flip"])
    cc.app.key("Alt+2")
    check("checkbox binding toggles back", not cc.app.ui_state()["feature_dialog"]["values"]["flip"])
    cc.app.key("Alt+1")
    check("specific tool choice can be bound before opening the tool", cc.app.widget_text("command:direction") == "Symmetric")
    cc.app.key("Alt+3")
    check("a binding can enter a saved dimension", cc.app.widget_text("command:distance") == "7 mm")
    cc.app.key("Alt+1")
    check("choice binding is idempotent", cc.app.widget_text("command:direction") == "Symmetric")
    assign("gesture/tool/extrude/toggle_symmetric_direction", "Alt+4")
    cc.app.key("Alt+4")
    check("former hardcoded tool shortcut can be rebound", cc.app.widget_text("command:direction") == "One Side")
    cc.app.key("Alt+4")
    check("rebound tool shortcut toggles back", cc.app.widget_text("command:direction") == "Symmetric")
    cc.app.set_widget("command:distance", "f")
    cc.app.key("F", widget="command:distance")
    check("text fields keep typed letters", "ff" in cc.app.widget_text("command:distance").lower())
    cc.app.key("Escape")
    cc.app.wait(100)

    assign("activity/cancel", "Ctrl+Alt+0")
    cc.app.command("extrude")
    cc.app.key("Ctrl+Alt+0")
    cc.app.wait(80)
    check("cancel activity can be rebound", not cc.app.ui_state()["feature"])
    cc.app.select([])
    cc.app.command("create_sketch")
    cc.app.key("Ctrl+Alt+0")
    check("rebound Cancel also cancels picking a sketch plane", "Create Sketch cancelled" in cc.app.widget_text("prompt:text"))
    manager(); cc.app.set_widget("keybindings:search", ""); click("keybindings:reset_all"); close_manager()

    # The callback must resolve each currently selected joint, never the row used while assigning the key.
    a = cc.Design("Keybound joints")
    sk = a.sketch("Arm profile", "XY"); sk.rect((14, -6), (54, 6))
    a.extrude("Arm", sk, 4, op="component")
    arm = a.occurrences[0]["path"]
    a.joint("Pivot", "revolute", a=("", a.origin(point=(0, 0, 0))), b=arm)
    j = next(j for j in a.joints if j["name"] == "Pivot")
    cc.app.expand_row("browser:tree", "joints")
    cc.app.click_row("browser:tree", "joint:" + j["id"])
    jog_entries = manager()
    jog_step = "jog/rotation/increase"  # the revolute handle; other joint types are declared upfront too
    close_manager()
    assign(jog_step, "Ctrl+Alt+J", value="10")
    cc.app.click_row("browser:tree", "joint:" + j["id"])
    cc.app.key("Ctrl+Alt+J")
    check("joint handles have keyboard jog steps", abs(a.joint_value("Pivot") - 10) < 1e-6 and a.position_pending)
    assign("menu/browser/lock", "Ctrl+Alt+L")
    assign("menu/browser/unlock", "Ctrl+Alt+U")
    cc.app.expand_row("browser:tree", "joints")
    cc.app.click_row("browser:tree", "joint:" + j["id"])
    cc.app.key("Ctrl+Alt+L")
    check("browser context action runs directly", next(j for j in a.joints if j["name"] == "Pivot")["locked"])
    cc.app.key("Ctrl+Alt+J")
    check("a keyboard jog respects joint locks", abs(a.joint_value("Pivot") - 10) < 1e-6)
    cc.app.key("Ctrl+Alt+U")
    check("browser unlock follows current state", not next(j for j in a.joints if j["name"] == "Pivot")["locked"])
    assign("menu/timeline/lock", "Ctrl+Alt+T")
    a.lock_joint("Pivot", False)
    cell = next(c for c in json.loads(cc.app.widget_text("timeline"))["cells"] if c["name"] == "Pivot")
    cc.app.mouse("click", cell["x"] + 14, cell["y"] + 14, widget="timeline")
    cc.app.key("Ctrl+Alt+T")
    check("timeline context action runs directly", next(j for j in a.joints if j["name"] == "Pivot")["locked"])
    a.lock_joint("Pivot", False)
    assign("menu/view/lock", "Ctrl+Alt+G")
    cc.app.click_row("browser:tree", "joint:" + j["id"])
    cc.app.key("Ctrl+Alt+G")
    check("3D context action runs directly", next(j for j in a.joints if j["name"] == "Pivot")["locked"])
    check("context binding opens no marking menu", not cc.app.visible_widget("marking:menu"))
    manager(); click("keybindings:reset_all"); close_manager()
    check("reset restores defaults", ran("F6", "fit"))
except Exception:
    traceback.print_exc()
    check("completed without exception", False)
print("RESULT", json.dumps({"ok": all(checks.values()), "checks": len(checks), "failed": [k for k, v in checks.items() if not v]}), flush=True)
cc.app.quit()

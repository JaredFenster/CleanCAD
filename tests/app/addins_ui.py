"""Utilities > Scripts and Add-ins: a script, a Python add-in with a command of its own, a C++ plugin.

cleancad --no-recover --size 1400x900 --python tests/app/addins_ui.py
"""
import glob
import json
import os
import shutil
import sys
import tempfile
import traceback

folder = tempfile.mkdtemp(prefix="cc_addins_")
os.environ["CLEANCAD_ADDINS_DIR"] = folder

import cleancad as cc  # noqa: E402
from cleancad import addins  # noqa: E402

checks = []


def check(name, ok, info=""):
    checks.append((name, bool(ok), info))
    print(("ok   " if ok else "FAILED ") + name + ("  " + str(info) if info and not ok else ""), flush=True)


def button(name):
    cc.app.mouse("click", 5, 5, widget=name)
    cc.app.wait(150)


def write(name, text):
    with open(os.path.join(folder, name), "w", encoding="utf-8") as f:
        f.write(text)


def row(name):
    """The row number of an entry in the panel's list."""
    for i, line in enumerate(cc.app.widget_text("scripts:list").splitlines()):
        if name in line:
            return i
    raise KeyError(name)


def scenario():
    write("make_box.py", "import cleancad as cc\ncc.app.design().box('FromScript', 10, 10, 10)\n")
    write("broken.py", "raise ValueError('it broke')\n")
    write("my_tools.py", """import cleancad as cc

def box():
    cc.app.design().box('FromAddin', 5, 5, 5)

def run(context):
    cc.app.add_command("my_tools_box", "My Box", box)

def stop(context):
    cc.app.remove_command("my_tools_box")
""")
    d = cc.Design("addins")
    cc.app.command("scripts_and_add_ins")
    cc.app.wait(150)
    check("the panel opens", cc.app.visible_widget("scripts:panel"))
    text = cc.app.widget_text("scripts:list")
    check("it lists them", "make_box" in text and "my_tools" in text, text)
    check("it tells them apart", "Script" in text and "Add-in" in text, text)

    # A script.
    cc.app.set_widget("scripts:list", row("make_box"))
    button("scripts:run")
    check("a script runs", len(d.bodies) == 1, d.bodies)
    check("it says so", "Ran make_box" in cc.app.widget_text("scripts:message"), cc.app.widget_text("scripts:message"))
    d.undo()
    check("what it did undoes", d.bodies == [])

    # One that fails says why, and nothing's lost.
    cc.app.set_widget("scripts:list", row("broken"))
    button("scripts:run")
    check("a failure says why", "it broke" in cc.app.widget_text("scripts:message"), cc.app.widget_text("scripts:message"))

    # An add-in and its command.
    cc.app.set_widget("scripts:list", row("my_tools"))
    button("scripts:run")
    check("an add-in starts", "running" in cc.app.widget_text("scripts:list"), cc.app.widget_text("scripts:list"))
    check("its command runs", cc.app.command("my_tools_box") is not False and len(d.bodies) == 1, d.bodies)
    # The S key finds it.
    cc.app.command("command_search")
    cc.app.wait(100)
    cc.app.set_widget("search:field", "My Box")
    cc.app.wait(100)
    check("search finds it", "My Box" in cc.app.widget_text("search:list"), cc.app.widget_text("search:list"))
    cc.app.key("Escape", widget="search:field")
    cc.app.wait(100)
    cc.app.set_widget("scripts:list", row("my_tools"))
    button("scripts:stop")
    check("an add-in stops", "running" not in cc.app.widget_text("scripts:list"), cc.app.widget_text("scripts:list"))
    n = len(d.bodies)
    check("its command goes with it", not cc.app.command("my_tools_box") and len(d.bodies) == n)

    # Started with the app, if ticked.
    cc.app.set_widget("scripts:list", row("my_tools"))
    cc.app.wait(50)
    cc.app.set_widget("scripts:autostart", "1")
    cc.app.wait(50)
    check("remembered for next time", "my_tools" in cc.app.autostart_addins(), cc.app.autostart_addins())
    cc.app.set_widget("scripts:autostart", "0")
    check("and forgotten", "my_tools" not in cc.app.autostart_addins(), cc.app.autostart_addins())

    # ---- A C++ plugin.
    exe_dir = os.environ.get("CLEANCAD_TEST_BUILD_DIR", os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(__file__))), "build", "windows"))
    # (This platform's: a Linux run from a Windows checkout sees the Windows build's DLL too.)
    if sys.platform == "win32":
        found = glob.glob(os.path.join(exe_dir, "**", "hello_plugin*.dll"), recursive=True)
    else:
        found = glob.glob(os.path.join(exe_dir, "**", "libhello_plugin*.so"), recursive=True)
    check("the test plugin is built", bool(found), exe_dir)
    if found:
        shutil.copy(found[0], folder)
        button("scripts:refresh")
        plugin = os.path.splitext(os.path.basename(found[0]))[0]
        check("listed", plugin in cc.app.widget_text("scripts:list"), cc.app.widget_text("scripts:list"))
        cc.app.set_widget("scripts:list", row(plugin))
        button("scripts:run")
        check("started", "running" in cc.app.widget_text("scripts:list").splitlines()[row(plugin)], cc.app.widget_text("scripts:list"))
        cc.app.command("hello_plugin_add")
        cc.app.wait(100)
        check("its command works on the design", d.params.get("from_plugin") == 12, d.params)
        d.undo()
        check("undoable, as any op", "from_plugin" not in d.params)

    # A file that isn't a plugin says so.
    write("nonsense.dll", "not a library")
    button("scripts:refresh")
    cc.app.set_widget("scripts:list", row("nonsense"))
    button("scripts:run")
    check("a bad library says so", "nonsense" in cc.app.widget_text("scripts:message"), cc.app.widget_text("scripts:message"))

    button("scripts:close")
    # The checked-in starter is usable through the ordinary add-in loader.
    root = os.path.dirname(os.path.dirname(os.path.dirname(__file__)))
    shutil.copy(os.path.join(root, "examples", "addins", "hello_box.py"), folder)
    addins.start("hello_box")
    check("the example command runs", cc.app.command("example_hello_box") is not False)
    example = cc.app.design()
    check("the example makes its own coloured part", len(example.bodies) == 1 and example.bodies[0]["color"] == "#3896cb")
    check("the example has the documented volume", abs(example.bodies[0]["volume"] - 40 * 24 * 8) < 1e-6)
    example.undo()
    check("one undo removes the example", not example.bodies)
    addins.stop("hello_box")
    check("stopping the example removes its command", cc.app.command("example_hello_box") is False)
    cc.app.close(example, answer="discard")
    check("nothing pending anywhere", cc.app.pending_commands() == [], cc.app.pending_commands())


try:
    scenario()
except Exception:
    traceback.print_exc()
    checks.append(("scenario ran", False, "exception"))
bad = [c for c in checks if not c[1]]
print("RESULT " + json.dumps({"ok": not bad, "passed": len(checks) - len(bad), "failed": [c[0] for c in bad]}), flush=True)
cc.app.quit()

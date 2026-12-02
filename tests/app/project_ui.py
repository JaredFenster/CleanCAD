"""The Data Panel, Reference Manager, Derive, notifications and opening an inserted design, as clicked.

cleancad --no-recover --size 1400x900 --python tests/app/project_ui.py
"""
import json
import os
import shutil
import tempfile
import traceback

import cleancad as cc

checks = []


def check(name, ok, info=""):
    checks.append((name, bool(ok), info))
    print(("ok   " if ok else "FAILED ") + name + ("  " + str(info) if info and not ok else ""), flush=True)


def until(fn, ms=5000):
    for _ in range(ms // 50):
        if fn():
            return True
        cc.app.wait(50)
    return fn()


def button(name):
    cc.app.mouse("click", 5, 5, widget=name)
    cc.app.wait(150)


def scenario(folder):
    # A part, saved to the project through the panel.
    part = cc.Design("bracket")
    part.param("w", "20 mm")
    part.box("B", "w", 10, 5)
    part.sketch("Outline", "XY").rect((0, 0), (5, 5))
    cc.app.view("home")
    cc.app.wait(200)
    cc.app.command("show_data_panel")
    cc.app.wait(100)
    check("the data panel opens", cc.app.visible_widget("project:panel"))
    cc.app.next_folder(folder)
    button("project:choose")
    check("a folder chosen", folder.replace("\\", "/") in cc.app.widget_text("project:folder").replace("\\", "/"), cc.app.widget_text("project:folder"))
    cc.app.set_widget("project:name", "bracket")
    button("project:save")
    check("saved a version", "version 1" in cc.app.widget_text("project:message"), cc.app.widget_text("project:message"))
    check("there's a picture", os.path.exists(os.path.join(folder, ".thumbnails", "bracket.png")))
    part.set(w="30 mm")
    button("project:save")
    check("and a second", "version 2" in cc.app.widget_text("project:message"), cc.app.widget_text("project:message"))
    check("the list shows it", "bracket" in cc.app.widget_text("project:list"), cc.app.widget_text("project:list"))
    cc.app.set_widget("project:list", 0)
    cc.app.wait(100)
    check("its versions", cc.app.widget_text("project:versions").count("v") >= 2, cc.app.widget_text("project:versions"))
    path = os.path.join(folder, "bracket.ccd")

    # ---- Insert into a new design from the panel.
    top = cc.Design("top")
    cc.app.set_widget("project:versions", -1)
    button("project:insert")
    check("inserted", until(lambda: len(top.references) == 1), top.references)
    check("its geometry", until(lambda: top.bodies and abs(top.bodies[0]["volume"] - 1500) < 1), top.bodies)
    cc.app.command("show_data_panel")   # closes
    cc.app.wait(100)
    check("the panel closes", not cc.app.visible_widget("project:panel"))

    # ---- Out of date shows on the bell; Update from the manager.
    check("nothing to tell yet", cc.app.notifications() == [], cc.app.notifications())
    src = cc.open(path, show=False)
    src.set(w="40 mm")
    src.save(path)
    check("the bell knows", until(lambda: any("out of date" in n for n in cc.app.notifications())), cc.app.notifications())
    cc.app.command("reference_manager")
    cc.app.wait(100)
    check("the manager lists it", "out of date" in cc.app.widget_text("refs:list"), cc.app.widget_text("refs:list"))
    check("not updated by itself", abs(top.bodies[0]["volume"] - 1500) < 1)
    button("refs:update")
    check("update takes", until(lambda: abs(top.bodies[0]["volume"] - 2000) < 1), top.bodies[0]["volume"])
    check("now up to date", "up to date" in cc.app.widget_text("refs:list"), cc.app.widget_text("refs:list"))
    check("the bell's quiet", until(lambda: cc.app.notifications() == []), cc.app.notifications())

    # Pin.
    button("refs:pin")
    check("pinned", "pinned" in cc.app.widget_text("refs:list"), cc.app.widget_text("refs:list"))
    button("refs:pin")
    check("unpinned", "up to date" in cc.app.widget_text("refs:list"), cc.app.widget_text("refs:list"))

    # ---- Open: the source in a tab of its own, saved there; Update brings it in.
    top = cc.app.design()
    button("refs:open")
    check("the source opens in a tab", until(lambda: cc.app.design().name == "bracket"), cc.app.design().name)
    here = cc.app.design()
    here.set(w="50 mm")
    here.save(path)
    cc.app.show(top)
    check("back in the top design", until(lambda: cc.app.design().name == "top"), cc.app.design().name)
    back = cc.app.design()
    back.update_references()
    check("and it's updated", until(lambda: abs(back.bodies[0]["volume"] - 2500) < 1), back.bodies[0]["volume"])
    check("the source was saved", abs(cc.open(path, show=False).bodies[0]["volume"] - 2500) < 1)

    # Break link.
    cc.app.command("reference_manager")
    cc.app.wait(100)
    button("refs:break")
    check("break link", back.references == [] and abs(back.bodies[0]["volume"] - 2500) < 1, back.references)
    button("refs:close")

    # ---- Derive through its panel.
    d = cc.Design("derived")
    cc.app.next_file(path)
    cc.app.command("insert_derive")
    cc.app.wait(200)
    check("derive lists what's there", "Body: Body1" in cc.app.widget_text("derive:list"), cc.app.widget_text("derive:list"))
    text = cc.app.widget_text("derive:list").splitlines()
    cc.app.set_widget("derive:list", "check:" + "Parameter: w")
    cc.app.set_widget("derive:list", "check:" + "Sketch: Outline")
    cc.app.wait(100)
    button("derive:ok")
    check("derived", until(lambda: d.bodies and "w" in d.params and any(t[1] == "sketch" for t in d.timeline())), (d.bodies, d.params, d.timeline()))
    check("no errors", not d.errors, d.errors)

    # ---- Help and the bell open.
    cc.app.command("about_cleancad")
    cc.app.wait(100)
    check("about", cc.app.visible_widget("help:about"))
    cc.app.key("Escape", widget="help:about")
    cc.app.wait(100)
    check("about closes", not cc.app.visible_widget("help:about"))


folder = tempfile.mkdtemp(prefix="cc_project_")
try:
    scenario(folder)
except Exception:
    traceback.print_exc()
    checks.append(("scenario ran", False, "exception"))
finally:
    shutil.rmtree(folder, ignore_errors=True)
bad = [c for c in checks if not c[1]]
print("RESULT " + json.dumps({"ok": not bad, "passed": len(checks) - len(bad), "failed": [c[0] for c in bad]}), flush=True)
cc.app.quit()

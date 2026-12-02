"""The Data Panel by hand: a folder from the start, true dates, folders, each save a version, opening in a tab, old versions safe, rename and delete. cleancad --no-recover --size 1400x900 --python <this>"""
import datetime
import json
import os
import tempfile
import traceback

import cleancad as cc

results = []
SHOTS = os.environ.get("CLEANCAD_SHOTS") or tempfile.gettempdir()


def check(name, ok, detail=""):
    results.append((name, bool(ok), str(detail)))
    if not ok:
        print("FAILED", name, detail, flush=True)


def press(name):
    cc.app.mouse("click", 4, 4, widget=name)
    cc.app.wait(150)


def tabs():
    return json.loads(cc.app.widget_text("docTabs"))


def box(d, w=40, name="sk"):
    s = d.sketch(name, "XY")
    s.rect_center((0, 0), w, 30)
    d.extrude("E", s, 8)
    cc.app.wait(250)


def main():
    d = cc.Design("Bracket")
    box(d)

    cc.app.command("show_data_panel")
    cc.app.wait(200)
    check("it opens", cc.app.visible_widget("project:panel"))
    check("with a folder from the start, nothing to choose first", os.path.isdir(cc.app.widget_text("project:folder")), cc.app.widget_text("project:folder"))
    check("and says what to do while it's empty", cc.app.visible_widget("project:empty") or cc.app.widget_text("project:list") != "")

    folder = tempfile.mkdtemp()
    cc.app.next_folder(folder)
    press("project:choose")
    check("a project of your choosing", folder.replace("\\", "/") in cc.app.widget_text("project:folder").replace("\\", "/"), cc.app.widget_text("project:folder"))
    check("empty, it says so", cc.app.visible_widget("project:empty"))
    check("nothing to open yet", cc.app.widget_text("project:list") == "")

    # Save: no name typed means the design's own. Each save a version; a comment goes with it.
    press("project:save")
    check("saved", "version 1" in cc.app.widget_text("project:message"), cc.app.widget_text("project:message"))
    check("in the list", "Bracket" in cc.app.widget_text("project:list"), cc.app.widget_text("project:list"))
    check("the empty note's gone", not cc.app.visible_widget("project:empty"))
    year = str(datetime.date.today().year)
    check("dated today, not the year 2395", year in cc.app.widget_text("project:list") and "2395" not in cc.app.widget_text("project:list"), cc.app.widget_text("project:list"))
    check("its tab's no longer marked", "●" not in tabs()[0]["text"], tabs())

    d.set()  # (nothing)
    d.edit("E", distance="12 mm")
    cc.app.wait(250)
    cc.app.set_widget("project:comment", "thicker")
    press("project:save")
    check("the second version", "version 2" in cc.app.widget_text("project:message"), cc.app.widget_text("project:message"))
    cc.app.set_widget("project:list", 0)
    cc.app.wait(100)
    versions = cc.app.widget_text("project:versions")
    check("both versions listed, newest first", versions.index("v2") < versions.index("v1"), versions)
    check("with its comment", "thicker" in versions, versions)
    check("dated today too", year in versions and "2395" not in versions, versions)

    # Ctrl+S in a project is a version too.
    d.edit("E", distance="14 mm")
    cc.app.wait(250)
    cc.app.command("save")
    cc.app.wait(250)
    check("Save in a project keeps a version", os.path.exists(os.path.join(folder, ".versions", "Bracket", "v3.ccd")), os.listdir(os.path.join(folder, ".versions", "Bracket")))
    cc.app.wait(400)

    # Already open: it's bold in the list, and opening it goes to its tab.
    n = len(tabs())
    cc.app.set_widget("project:list", 0)
    cc.app.set_widget("project:versions", -1)
    press("project:open")
    check("open again: its own tab, no second one", len(tabs()) == n, tabs())

    # An old version opens in its own tab, says so, and saving it can't overwrite it.
    cc.app.set_widget("project:list", 0)
    cc.app.wait(50)
    cc.app.set_widget("project:versions", 2)   # v1
    cc.app.wait(50)
    press("project:open")
    cc.app.wait(400)
    current = [t for t in tabs() if t["current"]][0]["text"]
    check("an old version in a tab of its own", len(tabs()) == n + 1 and "v1" in current, tabs())
    old = cc.app.design()
    check("as it was", abs(old.bodies[0]["volume"] - 40 * 30 * 8) < 1, old.bodies[0]["volume"])
    v1 = os.path.getmtime(os.path.join(folder, ".versions", "Bracket", "v1.ccd"))
    v1_bytes = open(os.path.join(folder, ".versions", "Bracket", "v1.ccd"), "rb").read()
    old.edit("E", distance="9 mm")
    cc.app.wait(250)
    cc.app.command("save")
    cc.app.wait(300)
    check("saving it doesn't touch that version", open(os.path.join(folder, ".versions", "Bracket", "v1.ccd"), "rb").read() == v1_bytes)
    check("it's the design's next", os.path.exists(os.path.join(folder, ".versions", "Bracket", "v4.ccd")), os.listdir(os.path.join(folder, ".versions", "Bracket")))
    cc.app.close(old, answer="discard")
    cc.app.wait(200)

    # Make an old version current: nothing lost. Refused while it's open.
    cc.app.set_widget("project:list", 0)
    cc.app.wait(50)
    cc.app.set_widget("project:versions", 3)   # v1
    cc.app.wait(50)
    press("project:promote")
    check("not while it's open", "close its tab" in cc.app.widget_text("project:message"), cc.app.widget_text("project:message"))
    for t in cc.app.designs():
        if t.name == "Bracket":
            cc.app.close(t, answer="discard")
    cc.app.wait(200)
    cc.app.set_widget("project:list", 0)
    cc.app.wait(50)
    cc.app.set_widget("project:versions", 3)
    cc.app.wait(50)
    press("project:promote")
    check("made current as a new version", "version 5" in cc.app.widget_text("project:message"), cc.app.widget_text("project:message"))
    check("every version still there", all(os.path.exists(os.path.join(folder, ".versions", "Bracket", "v%d.ccd" % i)) for i in range(1, 6)))
    press("project:open")
    cc.app.wait(400)
    check("and that's what opens", abs(cc.app.design().bodies[0]["volume"] - 40 * 30 * 8) < 1, cc.app.design().bodies)
    cc.app.close(answer="discard")
    cc.app.wait(150)

    # Folders: made, entered, saved into, left.
    cc.app.next_answer("Fixtures")
    press("project:new_folder")
    check("a folder's made", os.path.isdir(os.path.join(folder, "Fixtures")), os.listdir(folder))
    text = cc.app.widget_text("project:list")
    check("listed first", text.splitlines()[0].startswith("Fixtures") or text.startswith("> Fixtures"), text)
    cc.app.set_widget("project:list", 0)
    cc.app.wait(50)
    press("project:open")
    check("and entered", cc.app.widget_text("project:folder").replace("\\", "/").endswith("Fixtures"), cc.app.widget_text("project:folder"))
    check("empty in there", cc.app.visible_widget("project:empty"))
    e = cc.Design("Clamp")
    box(e)
    press("project:save")
    check("saved into it", os.path.exists(os.path.join(folder, "Fixtures", "Clamp.ccd")), os.listdir(os.path.join(folder, "Fixtures")))
    press("project:up")
    check("and back up", cc.app.widget_text("project:folder").replace("\\", "/").rstrip("/") == folder.replace("\\", "/").rstrip("/"), cc.app.widget_text("project:folder"))
    cc.app.next_answer("bad/name")
    press("project:new_folder")
    check("a bad name says so", "name" in cc.app.widget_text("project:message"), cc.app.widget_text("project:message"))

    # What appears in the folder from outside shows up by itself.
    e.save(os.path.join(folder, "Dropped.ccd"))
    cc.app.wait(900)
    check("a file from elsewhere appears", "Dropped" in cc.app.widget_text("project:list"), cc.app.widget_text("project:list"))

    # A bad name refuses, and nothing changes.
    cc.app.set_widget("project:name", "no/way")
    press("project:save")
    check("a bad name's refused", "name" in cc.app.widget_text("project:message"), cc.app.widget_text("project:message"))
    cc.app.set_widget("project:name", "")

    # Insert.
    host = cc.Design("Host")
    box(host)
    rows = cc.app.widget_text("project:list").splitlines()
    index = [i for i, r in enumerate([r for r in rows if not r.startswith(("20", "1", "2", "3", "4", "5", "6", "7", "8", "9"))]) if "Bracket" in r]
    cc.app.wait(100)

    # The panel's look.
    cc.app.grab_widget("project:panel", os.path.join(SHOTS, "data_panel.png"))
    press("project:close")
    check("the X closes it", not cc.app.visible_widget("project:panel"))
    cc.app.command("show_data_panel")
    cc.app.wait(150)
    cc.app.key("Escape", widget="project:panel")
    cc.app.wait(100)
    check("Escape closes it", not cc.app.visible_widget("project:panel"))


def rename_and_delete():
    folder = tempfile.mkdtemp()
    d = cc.Design("Keep")
    box(d)
    p = cc.Project(folder)
    p.save(d, "One")
    p.save(d, "One")
    p.save(d, "Two")
    cc.app.close(d, answer="discard")
    cc.app.wait(150)
    cc.app.next_folder(folder)
    cc.app.command("show_data_panel")
    cc.app.wait(150)
    press("project:choose")
    names = [x["name"] for x in p.designs]
    check("both listed", sorted(names) == ["One", "Two"], names)
    row = [i for i, r in enumerate(l for l in cc.app.widget_text("project:list").splitlines() if l.lstrip("> ").startswith(("One", "Two"))) if "One" in r][0]
    cc.app.set_widget("project:list", row)
    cc.app.wait(80)
    p.rename("One", "Uno")
    cc.app.wait(900)
    check("a rename: the file, its versions", os.path.exists(os.path.join(folder, "Uno.ccd")) and os.path.exists(os.path.join(folder, ".versions", "Uno", "v2.ccd")), os.listdir(folder))
    check("and the panel follows", "Uno" in cc.app.widget_text("project:list"), cc.app.widget_text("project:list"))
    p.delete("Uno")
    cc.app.wait(900)
    check("a delete takes it all", not os.path.exists(os.path.join(folder, "Uno.ccd")) and not os.path.exists(os.path.join(folder, ".versions", "Uno")), os.listdir(folder))
    check("gone from the panel", "Uno" not in cc.app.widget_text("project:list"), cc.app.widget_text("project:list"))
    press("project:close")


try:
    main()
    rename_and_delete()
except Exception:
    traceback.print_exc()
    check("ran through", False, traceback.format_exc()[-500:])
ok = all(r[1] for r in results)
print("RESULT", json.dumps({"passed": sum(1 for r in results if r[1]), "total": len(results), "ok": ok}), flush=True)
cc.app.quit()

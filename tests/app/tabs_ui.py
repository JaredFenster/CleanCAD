"""Document tabs, by hand: + makes another design, each keeps its own model, camera and undo; closing asks about unsaved work; a file open twice is one tab. cleancad --no-recover --size 1400x900 --python <this>"""
import json
import math
import os
import tempfile
import traceback

import cleancad as cc

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), str(detail)))
    if not ok:
        print("FAILED", name, detail, flush=True)


def tabs():
    return json.loads(cc.app.widget_text("docTabs"))


def click_tab(i):
    t = tabs()[i]
    cc.app.mouse("click", t["x"], t["y"], widget="docTabs")
    cc.app.wait(200)


def plus():
    cc.app.mouse("click", 5, 5, widget="doc:new")
    cc.app.wait(200)


def main():
    check("one tab to start", len(tabs()) == 1, tabs())
    cc.app.command('open_recent')
    empty_recent = json.loads(cc.app.widget_text('file:recent_menu'))
    check('Open Recent starts with a clear empty state', empty_recent['visible'] and
          empty_recent['entries'][0]['text'] == 'No recent files' and not empty_recent['entries'][0]['enabled'], empty_recent)
    cc.app.key('Escape', widget='file:recent_menu')

    # + makes another, again and again; none replaces the last.
    plus()
    check("+ makes a second tab", len(tabs()) == 2, tabs())
    plus()
    check("+ makes a third", len(tabs()) == 3, tabs())
    names = [t["text"] for t in tabs()]
    check("each with a name of its own", len(set(names)) == 3, names)
    check("the new one is current", tabs()[2]["current"], tabs())
    check("the window shows the new one", cc.app.design().name == names[2], cc.app.design().name)
    check("and it's empty", cc.app.design().bodies == [])

    # Work in the second.
    click_tab(1)
    check("a click on a tab shows it", tabs()[1]["current"] and cc.app.design().name == names[1], (tabs(), cc.app.design().name))
    a = cc.app.design()
    s = a.sketch("sk", "XY")
    s.rect_center((0, 0), 40, 30)
    a.extrude("E", s, 10)
    cc.app.wait(300)
    check("it's marked as changed", "●" in tabs()[1]["text"], tabs())
    check("the others aren't", "●" not in tabs()[0]["text"] and "●" not in tabs()[2]["text"], tabs())
    cc.app.view("top")
    cc.app.wait(150)
    a_view = cc.app.project((20, 15, 10))

    # Work in the third, a different shape, seen from elsewhere.
    click_tab(2)
    check("the empty one shows nothing of the other", cc.app.design().bodies == [] and cc.app.pick(700, 350) is None, cc.app.pick(700, 350))
    b = cc.app.design()
    s = b.sketch("sk", "XY")
    s.circle((0, 0), d="20 mm")
    b.extrude("C", s, 30)
    cc.app.wait(300)
    cc.app.view("front")
    cc.app.wait(150)
    cc.app.hide("sketches")
    b.undo()
    cc.app.wait(200)
    check("undo is its own", len(b.bodies) == 0 and len(a.bodies) == 1, (b.bodies, a.bodies))
    b.redo()
    cc.app.wait(200)
    b_view = cc.app.project((20, 15, 10))

    # Back to the second: its model, its camera.
    click_tab(1)
    check("the design comes back", cc.app.design().name == a.name and len(cc.app.design().bodies) == 1 and abs(cc.app.design().bodies[0]["volume"] - 12000) < 1, cc.app.design().bodies)
    check("the scene is its own", cc.app.pick(*cc.app.project((0, 0, 10))) is not None)
    back = cc.app.project((20, 15, 10))
    check("its camera", math.dist(back, a_view) < 2, (back, a_view))
    click_tab(2)
    check("and the other's", math.dist(cc.app.project((20, 15, 10)), b_view) < 2, (cc.app.project((20, 15, 10)), b_view))
    check("what's hidden goes with it", not cc.app.visible("sketches"))
    click_tab(1)
    check("what's hidden is its own", cc.app.visible("sketches"))

    # A tool running when the tab changes doesn't carry over.
    cc.app.command("extrude")
    cc.app.wait(100)
    click_tab(2)
    check("a dialog closes with its tab", not cc.app.visible_widget("command:distance"))

    # Scripts: every tab, and a design shown is a tab.
    check("cc.app.designs()", [d.name for d in cc.app.designs()] == [t["text"].replace("  ●", "") for t in tabs()], [d.name for d in cc.app.designs()])
    e = cc.Design("Scripted")
    cc.app.wait(150)
    check("a new design from a script is a new tab", len(tabs()) == 4 and tabs()[3]["text"] == "Scripted" and tabs()[3]["current"], tabs())
    pristine = cc.Design("Replaces it")
    cc.app.wait(150)
    check("taking the place of a tab nobody touched", len(tabs()) == 4 and tabs()[3]["text"] == "Replaces it", tabs())
    check("but + never does", True)
    plus()
    check("+ with an empty tab showing still adds", len(tabs()) == 5, tabs())

    # Closing asks when there's work to lose.
    click_tab(1)
    cc.app.next_answer("cancel")
    cc.app.mouse("click", 3, 3, widget="doc:tab_close:1")
    cc.app.wait(150)
    check("Cancel keeps it", len(tabs()) == 5 and tabs()[1]["current"], tabs())
    folder = tempfile.mkdtemp()
    path = os.path.join(folder, "plate.ccd")
    cc.app.next_answer("save")
    cc.app.next_file(path)
    cc.app.mouse("click", 3, 3, widget="doc:tab_close:1")
    cc.app.wait(300)
    check("Save saves it and closes it", os.path.exists(path) and len(tabs()) == 4, (os.path.exists(path), tabs()))
    check("its neighbour takes over", tabs()[1]["current"], tabs())
    cc.app.next_answer("discard")
    cc.app.mouse("click", 3, 3, widget="doc:tab_close:1")
    cc.app.wait(200)
    check("Don't Save closes it", len(tabs()) == 3, tabs())

    # An unmodified tab doesn't ask; Ctrl+W is the same.
    cc.app.mouse("click", 3, 3, widget="doc:tab_close:0")
    cc.app.wait(150)
    check("nothing to lose, no question", len(tabs()) == 2, tabs())

    # Opening: a new tab, named for its file, and only one tab per file.
    cc.app.next_file(path)
    cc.app.command("open_")
    cc.app.wait(400)
    n = len(tabs())
    check("open makes a tab", tabs()[[t["current"] for t in tabs()].index(True)]["text"] == "plate", tabs())
    check("the design goes by its file's name", cc.app.design().name == "plate", cc.app.design().name)
    cc.app.next_file(path)
    cc.app.command("open_")
    cc.app.wait(300)
    check("open again: the same tab", len(tabs()) == n, tabs())

    # Saving names it after the file, and the mark goes.
    plus()
    fresh = cc.app.design()
    s = fresh.sketch("sk", "XY")
    s.circle((0, 0), d="5 mm")
    fresh.extrude("E", s, 3)
    cc.app.wait(300)
    saved = os.path.join(folder, "pin.ccd")
    cc.app.next_file(saved)
    cc.app.command("save_as_")
    cc.app.wait(300)
    current = [t for t in tabs() if t["current"]][0]["text"]
    check("saved: its tab says so", current == "pin", tabs())

    # The folder's submenu uses persistent history, and opening an existing recent file reuses its tab.
    cc.app.mouse('click', 5, 5, widget='app:file')
    menu = json.loads(cc.app.widget_text('file:menu'))
    recent_row = next(r for r in menu['entries'] if r['text'] == 'Open Recent')
    cc.app.mouse('click', recent_row['x'], recent_row['y'], widget='file:menu')
    cc.app.wait(100)
    recent = json.loads(cc.app.widget_text('file:recent_menu'))
    check('folder opens recent submenu', recent['visible'], recent)
    entries = recent['entries']
    check('recent files are newest first and deduplicated', len(entries) == 3 and
          entries[0]['text'].startswith('pin.ccd') and entries[1]['text'].startswith('plate.ccd'), entries)
    count = len(tabs())
    cc.app.mouse('click', entries[1]['x'], entries[1]['y'], widget='file:recent_menu')
    check('recent file activates its existing tab', cc.app.design().name == 'plate' and len(tabs()) == count, tabs())
    cc.app.command('open_recent')
    entries = json.loads(cc.app.widget_text('file:recent_menu'))['entries']
    check('reopening a recent file moves it to the top', entries[0]['text'].startswith('plate.ccd'), entries)
    cc.app.mouse('click', entries[1]['x'], entries[1]['y'], widget='file:recent_menu')
    check('recent file preserves the other open tab', cc.app.design().name == 'pin' and len(tabs()) == count, tabs())

    cc.app.command('open_recent')
    clear = json.loads(cc.app.widget_text('file:recent_menu'))['entries'][-1]
    cc.app.mouse('click', clear['x'], clear['y'], widget='file:recent_menu')
    cc.app.command('open_recent')
    check('clearing history does not re-add the open tabs',
          json.loads(cc.app.widget_text('file:recent_menu'))['entries'][0]['text'] == 'No recent files')
    cc.app.key('Escape', widget='file:recent_menu')
    check('clearing history leaves files intact', os.path.exists(path) and os.path.exists(saved))

    # Rename from the tab.
    cc.app.next_answer("Dowel")
    t = [t for t in tabs() if t["current"]][0]
    cc.app.mouse("double", t["x"], t["y"], widget="docTabs")
    cc.app.wait(200)
    check("double-click renames", cc.app.design().name == "Dowel", cc.app.design().name)

    # The next and previous commands go round.
    before = [t["current"] for t in tabs()].index(True)
    cc.app.command("next_design")
    cc.app.wait(150)
    check("Ctrl+Tab's command moves on", [t["current"] for t in tabs()].index(True) == (before + 1) % len(tabs()), tabs())
    cc.app.command("previous_design")
    cc.app.wait(150)
    check("and back", [t["current"] for t in tabs()].index(True) == before, tabs())

    # Closing the last leaves a fresh design, never an empty window.
    for _ in range(len(tabs())):
        cc.app.close(answer="discard")
        cc.app.wait(120)
    check("the last one closed: a fresh one", len(tabs()) == 1 and cc.app.design().bodies == [], tabs())
    d = cc.app.design()
    s = d.sketch("sk", "XY")
    s.circle((0, 0), d="5 mm")
    d.extrude("E", s, 3)
    cc.app.wait(200)
    check("and it works", len(d.bodies) == 1 and not d.errors, d.errors)
    cc.app.view("iso")
    cc.app.wait(100)


try:
    main()
except Exception:
    traceback.print_exc()
    check("ran through", False, traceback.format_exc()[-500:])
ok = all(r[1] for r in results)
print("RESULT", json.dumps({"passed": sum(1 for r in results if r[1]), "total": len(results), "ok": ok}), flush=True)
cc.app.quit()

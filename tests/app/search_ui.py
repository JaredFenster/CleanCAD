# The S key's command search, driven as a user would: run with
#   cleancad --no-recover --size 1400x900 --python tests/app/search_ui.py
# Prints RESULT {..., "ok": ...}; pictures go in CLEANCAD_SEARCH_SHOTS when it's set.
import json
import os
import traceback

import cleancad as cc

checks = {}
SHOTS = os.environ.get("CLEANCAD_SEARCH_SHOTS")


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def names():
    return [line.removeprefix("> ").split("\t")[0] for line in cc.app.widget_text("search:list").splitlines()]


def current():
    for line in cc.app.widget_text("search:list").splitlines():
        if line.startswith("> "):
            return line[2:].split("\t")[0]
    return None


def opened():
    return cc.app.visible_widget("search:popup")


def search(text):
    cc.app.set_widget("search:field", text)
    cc.app.wait(10)


def press(key):
    cc.app.key(key, widget="search:field")
    cc.app.wait(30)


def shot(name):
    if SHOTS:
        cc.app.wait(30)
        cc.app.grab_widget("search:popup", os.path.join(SHOTS, name))


def run():
    d = cc.Design("search")
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), "40 mm", "20 mm")
    d.extrude("plate", s, "5 mm")
    d.errors
    cc.app.wait(30)

    # The S key opens it, in place of any other command.
    check("closed at first", not opened())
    cc.app.key("S")
    cc.app.wait(30)
    check("S opens it", opened())
    check("empty: all the commands", len(names()) > 20, len(names()))
    pending = set(cc.app.pending_commands())
    offered = {n.lower().replace(" ", "_") for n in names()}
    check("nothing to come is on offer", not (pending & offered), pending & offered)
    check("no sketch tools outside a sketch", "Line" not in names() and "Center Diameter Circle" not in names(), None)
    check("not itself", "Command Search" not in names())
    all_rows = names()[names().index("All Commands") + 1:] if "All Commands" in names() else names()
    check("a command once", all_rows.count("Change Parameters") == 1, all_rows.count("Change Parameters"))
    shot("search_empty.png")

    # How names match.
    for query, want in [
        ("fil", "Fillet"),           # the start of it
        ("param", "Change Parameters"),   # a word's start
        ("chang", "Change Parameters"),
        ("round", "Fillet"),         # the word another CAD program uses
        ("boss", "Extrude"),
        ("FILLET", "Fillet"),        # whatever the case
        ("extrd", "Extrude"),         # its letters in order
    ]:
        search(query)
        check("'%s' finds %s" % (query, want), current() == want, names()[:4])
    search("cp")   # initials: both that have them
    check("initials", {"Change Parameters", "Circular Pattern"} <= set(names()[:2]), names()[:4])
    search("fil")
    shot("search_fil.png")

    # Nothing matches: said; Enter does nothing, Escape closes, and nothing has run.
    search("zzqq")
    check("no match said", names() == ["No command matches"] and current() is None, names())
    press("Return")
    check("Enter on no match stays open", opened())
    press("Escape")
    check("Escape closes", not opened())
    check("Escape runs nothing", not cc.app.visible_widget("command:radius"))

    # Enter runs the first; its dialog opens.
    cc.app.command("command_search")
    search("fil")
    press("Return")
    cc.app.wait(50)
    check("Enter closes it", not opened())
    check("Enter runs the command", cc.app.visible_widget("command:radius"), None)
    cc.app.key("Escape")
    cc.app.wait(50)
    check("its dialog cancels as usual", not cc.app.visible_widget("command:radius"))
    check("nothing added", [t[0] for t in d.timeline()] == ["base", "plate"], d.timeline())

    # What was used comes first, next time.
    cc.app.command("command_search")
    n = names()
    check("Recent", n[0] == "Recent" and n[1] == "Fillet" and "All Commands" in n, n[:4])
    check("the first row is ready, past the heading", current() == "Fillet", current())
    # Down / Up move past the headings and round the ends.
    press("Up")
    check("Up from the first goes round", current() == n[-1], current())
    press("Down")
    check("Down comes back", current() == "Fillet", current())
    first_all = n[n.index("All Commands") + 1]
    for _ in range(n.index("All Commands") - 1):
        press("Down")
    check("Down skips the heading", current() == first_all, current())

    # A click on a row runs it (the real mouse path, in the list's viewport).
    search("change par")
    check("words typed", current() == "Change Parameters", names()[:3])
    cc.app.mouse("click", 40, 15, widget="search:list_view")
    cc.app.wait(50)
    check("a click runs it", not opened() and cc.app.visible_widget("params:tree"))
    cc.app.mouse("click", 5, 5, widget="params:close")

    # Typing S in a value doesn't open it: the field keeps the key.
    cc.app.command("change_parameters")
    cc.app.mouse("click", 5, 5, widget="params:add")
    cc.app.key("S", widget="params:new_name")
    cc.app.wait(30)
    check("S typed in a field stays there", cc.app.widget_text("params:new_name").lower() == "s" and not opened(), cc.app.widget_text("params:new_name"))
    cc.app.mouse("click", 5, 5, widget="params:close")

    # In a sketch: a sketch's own come first, and its tools run.
    cc.app.edit_sketch(s)
    cc.app.wait(50)
    cc.app.key("S")
    cc.app.wait(30)
    check("S opens it in a sketch", opened())
    check("the sketch tools are there", "Line" in names() and "Trim" in names())
    search("fillet")
    check("the sketch's Fillet first", cc.app.widget_text("search:list").splitlines()[0].split("\t")[1].startswith("Sketch"), names()[:3])
    check("and the solid one too", any(l.split("\t")[1].startswith("Solid") for l in cc.app.widget_text("search:list").splitlines()), cc.app.widget_text("search:list"))
    search("line")
    check("Line first", current() == "Line", names()[:3])
    shot("search_sketch.png")
    press("Return")
    cc.app.wait(50)
    check("closes in a sketch", not opened())
    before = len(s.curves)
    a = cc.app.project((-30, -30, 0))
    b = cc.app.project((-30, 30, 0))
    cc.app.mouse("click", a[0], a[1])
    cc.app.wait(20)
    cc.app.mouse("click", b[0], b[1])
    cc.app.wait(20)
    cc.app.key("Escape")
    cc.app.key("Escape")
    cc.app.wait(30)
    check("the tool it ran draws", len(s.curves) > before, (before, len(s.curves)))
    cc.app.finish_sketch()
    cc.app.wait(50)
    cc.app.key("S")
    cc.app.wait(30)
    check("no sketch tools after the sketch", "Line" not in names())
    press("Escape")


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

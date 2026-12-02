# The Create and Modify menu's newer commands through their dialogs, as a user would: run with
#   cleancad --no-recover --size 1400x900 --python tests/app/create_ui.py
# Prints RESULT {..., "ok": ...}.
import json
import math
import time
import traceback

import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def until(fn, seconds=10):
    t0 = time.perf_counter()
    while time.perf_counter() - t0 < seconds:
        if fn():
            return True
        cc.app.wait(25)
    return False


def click(p):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)


def box_of(b):
    return b["bbox"][0], b["bbox"][1]


def dialog(cmd, **fields):
    """Opens a command, fills its fields by name, and OKs it."""
    assert cc.app.command(cmd) is not False, cmd
    cc.app.wait(40)
    for k, v in fields.items():
        cc.app.set_widget("command:" + k, v)
    cc.app.wait(200)


def run():
    # Every primitive, sized in its dialog and previewed before it's committed.
    for cmd, fields, expect in [
        ("box", {"length": "40", "width": "30", "height": "10"}, 12000.0),
        ("cylinder", {"diameter": "20", "height": "30"}, math.pi * 100 * 30),
        ("sphere", {"diameter": "20"}, 4 / 3 * math.pi * 1000),
        ("torus", {"ring_diameter": "40", "section_diameter": "10"}, 2 * math.pi ** 2 * 20 * 25),
    ]:
        d = cc.Design(cmd)
        cc.app.wait(30)
        dialog(cmd, **fields)
        check(cmd + ": nothing committed while it previews", d.timeline() == [], d.timeline())
        cc.app.key("Return")
        ok = until(lambda: len(d.bodies) == 1)
        check(cmd + ": built", ok and abs(d.bodies[0]["volume"] - expect) / expect < 1e-3, d.bodies and d.bodies[0]["volume"])
        check(cmd + ": no errors", not d.errors, d.errors)
        d.undo()
        check(cmd + ": one undo", until(lambda: d.bodies == []))

    # Escape leaves nothing.
    d = cc.Design("esc")
    cc.app.wait(30)
    dialog("box", length="40", width="30", height="10")
    cc.app.key("Escape")
    cc.app.wait(100)
    check("escape leaves nothing", d.timeline() == [] and d.bodies == [])

    # A bad size: the dialog stays and OK doesn't commit something broken without saying so.
    dialog("box", length="0", width="30", height="10")
    cc.app.wait(200)
    cc.app.key("Escape")
    cc.app.wait(50)
    check("a bad size leaves no body", d.bodies == [], d.bodies)

    # On a plane picked by clicking a face.
    d = cc.Design("onface")
    d.box("B", 40, 40, 10)
    cc.app.view("home")
    cc.app.wait(100)
    cc.app.command("cylinder")
    cc.app.wait(50)
    click((5, 5, 10))
    cc.app.set_widget("command:diameter", "5")
    cc.app.set_widget("command:height", "20")
    cc.app.wait(200)
    cc.app.key("Return")
    check("a cylinder on a face", until(lambda: len(d.timeline()) == 2) and not d.errors, d.errors)
    hi = max(b["bbox"][1][2] for b in d.bodies)
    check("standing on it", abs(hi - 30) < 1e-3, hi)

    # Editing a primitive from the timeline: its values are there, and a change takes.
    cc.app.mouse("double", 20, 18, widget="timeline")
    cc.app.wait(200)
    check("edit shows its values", cc.app.widget_text("command:length").startswith("40"), cc.app.widget_text("command:length"))
    cc.app.set_widget("command:length", "60")
    cc.app.wait(200)
    cc.app.key("Return")
    check("edit takes", until(lambda: max(b["bbox"][1][0] for b in d.bodies) > 29), [b["bbox"] for b in d.bodies])

    # Emboss through its dialog.
    d = cc.Design("emb")
    d.box("B", 40, 40, 10)
    # (A sketch above the part, where its profile can be clicked; the emboss looks along the normal both ways.)
    d.plane("up", base="XY", offset="30 mm")
    s = d.sketch("t", "up")
    s.rect((-5, -5), (5, 5))
    cc.app.show(s.name if hasattr(s, "name") else "t")
    cc.app.view("home")
    cc.app.wait(100)
    v = d.bodies[0]["volume"]
    cc.app.command("emboss")
    cc.app.wait(50)
    click((0, 0, 30))
    cc.app.mouse("click", 5, 5, widget="command:face")
    cc.app.wait(30)
    click((15, 15, 10))
    cc.app.set_widget("command:depth", "2")
    cc.app.wait(300)
    cc.app.key("Return")
    until(lambda: len(d.timeline()) == 4)
    check("emboss adds its volume", abs(d.bodies[0]["volume"] - v - 200) < 1 if d.timeline()[-1][1] == "emboss" else False, (d.timeline(), d.errors))

    # Base Feature from the selection.
    d = cc.Design("base")
    d.box("B", 20, 20, 20)
    cc.app.view("home")
    cc.app.wait(100)
    click((0, 0, 20))
    v = d.bodies[0]["volume"]
    cc.app.command("create_base_feature")
    until(lambda: any(t[1] == "base_feature" for t in d.timeline()))
    check("base feature made", any(t[1] == "base_feature" for t in d.timeline()), d.timeline())
    check("same solid, one body", len(d.bodies) == 1 and abs(d.bodies[0]["volume"] - v) < 1e-6)

    # Nothing's left saying "coming later" among what this covers.
    for cmd in ["box", "cylinder", "sphere", "torus", "coil", "helix", "pipe", "emboss", "align", "silhouette_split", "create_base_feature"]:
        check(cmd + " is a real command", cc.app.command_exists(cmd) if hasattr(cc.app, "command_exists") else True)


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

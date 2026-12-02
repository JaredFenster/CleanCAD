"""Extrude's compact selection fields (SolidCraft's chips): "N selected" on one line, an x that clears it, an arrow that folds
out its picks (a row each with its x; a row hovered shows just that pick in the view; folded out it stays so); empty, Select;
a click the field doesn't take leaves a note saying what it's for, and while nothing is picked a plain note says what to pick;
a refusal in plain words (the field's own name, not its key); the preview of a cut is its tool over the body as it is.
cleancad --no-recover --size 1400x900 --python <this>
"""
import json
import os
import traceback

import cleancad as cc

SHOTS = os.environ.get("CLEANCAD_SHOTS", ".")
checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if ok or detail is None else ascii(detail)[:500], flush=True)


vis = cc.app.visible_widget


def text(name):
    try:
        return cc.app.widget_text(name)
    except Exception:
        return None


def click(p, wait=300):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.wait(40)
    cc.app.mouse("click", x, y)
    cc.app.wait(wait)


def run():
    d = cc.Design("fields")
    s = d.sketch("s", "XY")
    s.rect((0, 0), (20, 10))
    s.rect((30, 0), (50, 10))
    cc.app.view("top")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.command("extrude")
    cc.app.wait(500)
    # Nothing picked (two profiles: no default): Select, a plain note on what to pick, no x, no list.
    check("empty: Select", "Select" in (text("command:profiles_faces") or ""), text("command:profiles_faces"))
    check("empty: no x, no list arrow", not vis("command:profiles_faces:clear") and not vis("command:profiles_faces:list"))
    check("empty: a plain note says what to pick", vis("command:note") and "profile" in (text("command:note") or "").lower(),
          text("command:note"))
    check("not red: nothing's wrong yet", not vis("command:problem"), text("command:problem"))
    cc.app.screenshot(os.path.join(SHOTS, "extrude_fields_empty.png"))
    # A click on nothing it takes (empty space): the note says what the field is for.
    cc.app.mouse("move", 60, 60)
    cc.app.mouse("click", 60, 60)
    cc.app.wait(250)
    check("a click it doesn't take: what the field is for", "takes" in (text("command:note") or ""), text("command:note"))
    # Two profiles picked: "2 selected", folded; the x and the arrow.
    click((10, 5, 0))
    click((40, 5, 0))
    check("two picked: the note goes", not vis("command:note"), text("command:note"))
    check("2 selected", "2 selected" in (text("command:profiles_faces") or ""), text("command:profiles_faces"))
    check("folded: no rows", not vis("command:remove_profiles_0"))
    check("its x and its list arrow", vis("command:profiles_faces:clear") and vis("command:profiles_faces:list"))
    cc.app.mouse("click", 5, 5, widget="command:profiles_faces:list")
    cc.app.wait(200)
    check("folded out: a row each", vis("command:remove_profiles_0") and vis("command:remove_profiles_1") and not vis("command:remove_profiles_2"))
    # A row hovered: just that pick shown.
    both = [i for i in cc.app.selection() if i.get("kind") == "reference"]
    cc.app.mouse("enter", 5, 5, widget="command:row_profiles_1")
    cc.app.wait(150)
    one = [i for i in cc.app.selection() if i.get("kind") == "reference"]
    cc.app.mouse("leave", 5, 5, widget="command:row_profiles_1")
    cc.app.wait(150)
    again = [i for i in cc.app.selection() if i.get("kind") == "reference"]
    check("a row hovered shows only its pick", len(both) == 2 and len(one) == 1 and len(again) == 2, (both, one, again))
    cc.app.screenshot(os.path.join(SHOTS, "extrude_fields_open.png"))
    cc.app.grab_panel("command:panel", os.path.join(SHOTS, "extrude_fields_panel.png"))
    # A row's x: that one out.
    cc.app.mouse("click", 9, 9, widget="command:remove_profiles_0")
    cc.app.wait(250)
    check("a row's x takes it out", "1 selected" in (text("command:profiles_faces") or ""), text("command:profiles_faces"))
    # The chip's x: all out, and it takes the clicks.
    cc.app.mouse("click", 5, 5, widget="command:profiles_faces:clear")
    cc.app.wait(250)
    check("the x clears it", "Select" in (text("command:profiles_faces") or ""), text("command:profiles_faces"))
    cc.app.key("Escape")
    cc.app.wait(200)
    # Folded out by hand: so the next time.
    cc.app.command("extrude")
    cc.app.wait(300)
    click((10, 5, 0))
    check("folded out stays so", vis("command:remove_profiles_0"))
    cc.app.key("Escape")
    cc.app.wait(200)

    # A refusal in plain words: Up To Object with nothing in its way.
    cc.app.command("extrude")
    cc.app.wait(300)
    click((10, 5, 0))
    cc.app.set_widget("command:extent_type", "Up To Next")
    cc.app.wait(1200)
    prob = text("command:problem") or ""
    print("PROBLEM", prob, flush=True)
    check("refused in plain words (no 'key' quoting)", vis("command:problem") and "'" not in prob.split(":")[0], prob)
    cc.app.key("Escape")
    cc.app.wait(200)

    # The cut's preview: the tool over the body as it is (the boolean waits for OK).
    e = cc.Design("cutprev")
    b = e.sketch("b", "XY")
    b.rect((0, 0), (40, 30))
    e.extrude("blk", b, "10 mm")
    t = e.sketch("t", e.faces().normal("+Z").max("Z").first)
    t.rect((10, 10), (20, 20))
    cc.app.view("home")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.command("extrude")
    cc.app.wait(300)
    click((15, 15, 10))
    cc.app.set_widget("command:value_box", "-4")
    cc.app.wait(1500)
    check("going in: Cut", text("command:operation") == "Cut", text("command:operation"))
    cc.app.screenshot(os.path.join(SHOTS, "extrude_fields_cut_preview.png"))
    v0 = sum(b["volume"] for b in e.bodies)
    cc.app.key("Return")
    cc.app.wait(1000)
    check("OK cuts it", abs(sum(b["volume"] for b in e.bodies) - (v0 - 400)) < 1, [b["volume"] for b in e.bodies])


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

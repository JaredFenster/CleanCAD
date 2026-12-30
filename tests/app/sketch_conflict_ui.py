"""Constraint conflicts and redundancy in the window (SolidCraft's policy): a constraint the sketch
already implies is added and drawn dimmed, the status line saying what implies it; one that
conflicts is refused, the status line naming what it conflicts with and those drawn red (till Esc);
a dimension the sketch already determines is added driven, nothing asked; a sketch that can't be
solved (a parameter set out of reach) shows the constraints that don't hold red, as its status
line says.

    cleancad --no-recover --size 1400x900 --python tests/app/sketch_conflict_ui.py

Screenshots go to $CLEANCAD_SHOTS (else the temp folder): sketch_conflict_*.png. Prints RESULT {..., "ok": true|false}."""
import json
import os
import tempfile

import cleancad as cc

checks = {}
info = {}
shots = os.environ.get("CLEANCAD_SHOTS", tempfile.gettempdir())


def at(u, v):
    return cc.app.project((u, v, 0.0))


def click(u, v):
    x, y = at(u, v)
    cc.app.mouse("move", x, y)
    cc.app.wait(60)
    cc.app.mouse("click", x, y)
    cc.app.wait(200)


def editor():
    return cc.app.ui_state().get("sketch_editor", {})


def prompt():
    return cc.app.widget_text("prompt:text")


try:
    d = cc.Design("conflicts")
    d.param("a", "30 mm")
    d.param("b", "25 mm")
    d.param("c", "25 mm")
    s = d.sketch("s", "XY")
    bottom, right, top, left = s.rect((-60, -10), (-20, 20))
    l1 = s.line((10, 0), (30, 0))
    l2 = s.line((10, 15), (30, 22))
    s.horizontal(l1)
    s.distance(l1, value=20)
    s.distance(l2, value=20)
    s.parallel(l1, l2)
    par = s._data()["constraints"][-1]["id"]
    # A triangle held by three lengths (a, b, c), to set out of reach later.
    t1 = s.line((10, -40), (40, -40))
    t2 = s.line(t1.p1, (25, -20))
    t3 = s.line(t2.p1, t1.p0)
    s.horizontal(t1)
    s.length(t1, "a")
    s.length(t2, "b")
    s.length(t3, "c")
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.command("snap_to_grid")
    cc.app.wait(300)

    # Redundant: Parallel on the rectangle's top and bottom (level already). Added, dimmed, said.
    n = len(s._data()["constraints"])
    cc.app.sketch_tool("parallel")
    click(-40, -10)
    click(-40, 20)
    cc.app.wait(200)
    cons = s._data()["constraints"]
    added = cons[n:]
    st = editor()
    checks["redundant: added"] = len(added) == 1 and added[0]["type"] == "parallel"
    if added:
        checks["redundant: shown dimmed (the editor has it redundant)"] = added[0]["id"] in st.get("redundant", [])
    checks["redundant: the status line says what implies it"] = "redundant" in prompt() and "implied by" in prompt()
    info["redundant_prompt"] = prompt()
    cc.app.screenshot(os.path.join(shots, "sketch_conflict_redundant.png"))
    cc.app.key("Escape")

    # A conflict: Perpendicular on l1 and l2, which are parallel (and can't shrink). Refused, named, red.
    n = len(s._data()["constraints"])
    cc.app.sketch_tool("perpendicular")
    (ax, ay), (bx, by) = s.points[l1.p0], s.points[l1.p1]
    click((ax + bx) / 2 + 2, (ay + by) / 2)
    (ax, ay), (bx, by) = s.points[l2.p0], s.points[l2.p1]
    click((ax + bx) / 2 + 2 * (bx - ax) / 20, (ay + by) / 2 + 2 * (by - ay) / 20)
    cc.app.wait(200)
    st = editor()
    checks["conflict: refused (nothing added)"] = len(s._data()["constraints"]) == n
    checks["conflict: the status line names what it conflicts with"] = "conflicts with" in prompt() and par in prompt()
    checks["conflict: those shown red"] = par in st.get("conflicts", [])
    info["conflict_prompt"] = prompt()
    cc.app.screenshot(os.path.join(shots, "sketch_conflict_red.png"))
    cc.app.key("Escape")
    cc.app.key("Escape")
    checks["conflict: Esc takes the red away"] = not editor().get("conflicts")

    # A dimension the sketch already determines: added driven at once, no question.
    s.distance(bottom, value=40)
    cc.app.wait(200)
    nd = len(s.dimensions)
    cc.app.sketch_tool("dimension")
    click(-40, 20)
    click(-40, 30)
    cc.app.wait(300)
    dims = s.dimensions
    checks["a determined dimension: added driven"] = len(dims) == nd + 1 and dims[-1].get("driven")
    checks["... and said so, nothing asked"] = "driven" in prompt()
    cc.app.key("Escape")
    cc.app.key("Escape")

    # Out of reach: c longer than a + b. The sketch can't be solved; what doesn't hold is red, as said.
    d.set(c="80 mm")
    cc.app.wait(500)
    st = editor()
    checks["can't be solved: the failing ones listed"] = bool(st.get("failed"))
    checks["... and the status line says they're red"] = "red" in prompt()
    info["failed"] = st.get("failed")
    info["failed_prompt"] = prompt()
    cc.app.screenshot(os.path.join(shots, "sketch_conflict_failed.png"))
    d.set(c="25 mm")
    cc.app.wait(500)
    checks["back in reach: nothing red"] = not editor().get("failed")
    cc.app.finish_sketch()

    # A height beside a short step: the two offsets hold the widths, while
    # the lower edge can travel down to give the requested height.
    d = cc.Design("Height")
    s = d.sketch("Step", "XY")
    axis = s.line((0, -45), (0, 45), hold=True, construction=True)
    short, shelf, side, base = s.polyline((20, 2), (20, 0), (39, 0), (39, -12), (0, -12))
    s.vertical(short)
    s.horizontal(shelf)
    s.vertical(side)
    s.horizontal(base)
    s.coincident(base.p1, axis)
    s.distance(side, axis, value=39)
    s.distance(short, axis, value=20)
    cc.app.view("top")
    cc.app.edit_sketch(s)
    cc.app.wait(450)
    cc.app.sketch_tool("dimension")
    click(39, -6)
    click(48, -7)
    cc.app.type("30")
    cc.app.key("Return")
    cc.app.wait(200)
    height = s.dimensions[-1]
    checks["typed height drives without a preliminary drag"] = (
        height["refs"] == [str(side)] and not height["driven"] and abs(height["value"] - 30) < 1e-6)
    checks["short step survives height change"] = abs(s.points[short.p0][1] - s.points[short.p1][1] - 2) < 1e-6
    cc.app.key("Escape")
    cc.app.finish_sketch()

    # The two sides get their directions from different reference lines.
    # Changing the right-hand relation is enough. Leave its length driving.
    d = cc.Design("Parallel sides")
    s = d.sketch("Sides", "XY")
    fixed = s.line((-30, 0), (-25, 20), hold=True)
    left = s.line((-15, 0), (-10, 20))
    right = s.line((10, 0), (10, 20))
    base = s.line((0, -10), (20, -10), hold=True)
    s.parallel(left, fixed)
    s.perpendicular(right, base)
    block = s._data()["constraints"][-1]["id"]
    s.length(right, "20 mm")
    before = s._data()
    cc.app.edit_sketch(s)
    cc.app.view("top")
    cc.app.fit()
    cc.app.wait(450)
    menu = "sketch:parallel_conflict"
    for choice in ("Cancel", "Replace Perpendicular with Parallel"):
        cc.app.sketch_tool("parallel")
        click(-12.5, 10)
        click(10, 10)
        checks["only the blocking perpendicular is red before " + choice] = (
            editor()["conflicts"] == [block] and cc.app.visible_widget(menu))
        cc.app.mouse("trigger", 0, 0, button=choice, widget=menu)
        cc.app.wait(250)
        if choice == "Cancel":
            checks["cancel keeps every relation"] = s._data() == before
    after = s._data()
    checks["replace just one relation"] = (
        after["constraints"][:-1] == before["constraints"][:-1] and
        after["constraints"][-1]["type"] == "parallel" and
        set(after["constraints"][-1]["refs"]) == {str(left), str(right)})
    checks["length still drives and both sides solve"] = (
        s.status()["solved"] and not editor()["conflicts"] and after["dimensions"] == before["dimensions"])
    d.undo()
    cc.app.wait(200)
    checks["undo restores perpendicular in one step"] = s._data() == before
    cc.app.finish_sketch()
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

ok = bool(checks) and all(checks.values())
print("RESULT " + json.dumps({"checks": checks, "info": info, "ok": ok}, default=str))
cc.app.quit()

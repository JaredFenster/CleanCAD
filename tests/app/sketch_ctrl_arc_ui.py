"""The line tool's tangent arc on Ctrl, as CleanCAD has always had it: holding Ctrl while a line chain is
being drawn previews the next segment as a tangent arc off the chain's end, a click places it (tangent
to the segment before, the chain going on from its end), letting go is a line again. Snapping stays on
with Ctrl (the arc's end takes an existing point); Alt is what turns snapping off. The drag off the
chain's end still makes one too.

    cleancad --no-recover --size 1400x900 --python tests/app/sketch_ctrl_arc_ui.py

Screenshots go to $CLEANCAD_SHOTS (else the temp folder): sketch_ctrl_arc_*.png. Prints RESULT {..., "ok": true|false}."""
import json
import math
import os
import tempfile

import cleancad as cc

checks = {}
shots = os.environ.get("CLEANCAD_SHOTS", tempfile.gettempdir())
info = {}


def at(u, v):
    return cc.app.project((u, v, 0.0))


def move(u, v, mods=""):
    x, y = at(u, v)
    cc.app.mouse("move", x, y, modifiers=mods)
    cc.app.wait(60)
    return cc.app.ui_state().get("sketch_editor", {})


def click(u, v, mods=""):
    x, y = at(u, v)
    cc.app.mouse("move", x, y, modifiers=mods)
    cc.app.wait(60)
    cc.app.mouse("click", x, y, modifiers=mods)
    cc.app.wait(150)


def kinds(s, t):
    return [c for c in s.curves if c["type"] == t]


try:
    d = cc.Design("ctrl_arc")
    s = d.sketch("s", "XY")
    P = s.point((60, 30))                 # an existing point for an arc to end on
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.command("snap_to_grid")        # grid snap off (as UI tests have it)
    cc.app.wait(250)

    cc.app.sketch_tool("line")
    click(0, 0)
    click(30, 0)
    st = move(40, 12)
    checks["no Ctrl: the next segment is a line"] = st.get("arc_mode") is False
    st = move(40, 12, "ctrl")
    checks["Ctrl held: the next segment previews as a tangent arc"] = st.get("arc_mode") is True
    checks["Ctrl held: snapping isn't off"] = st.get("suppressed") is False
    cc.app.screenshot(os.path.join(shots, "sketch_ctrl_arc_preview.png"))
    st = move(40, 12)
    checks["Ctrl let go: a line again"] = st.get("arc_mode") is False

    # Ctrl + click: the arc, tangent to the line, from its end.
    narcs = len(kinds(s, "arc"))
    click(40, 12, "ctrl")
    arcs = kinds(s, "arc")
    checks["Ctrl + click: a tangent arc"] = len(arcs) == narcs + 1
    line0 = kinds(s, "line")[0]
    if arcs:
        arc = arcs[-1]
        checks["Construction off makes a normal Ctrl arc"] = not arc.get("construction", False)
        tangent = [k for k in s._data().get("constraints", []) if k["type"] == "tangent" and arc["id"] in k["refs"]]
        checks["... tangent to the line before"] = any(line0["id"] in k["refs"] for k in tangent)
        checks["... starting at the line's end"] = line0["p1"] in (arc["start"], arc["end"]) or any(
            k["type"] == "coincident" and line0["p1"] in k["refs"] for k in s._data().get("constraints", []))
        info["arc"] = arc
    # The chain goes on from the arc's end: a plain click is a line from there.
    nlines = len(kinds(s, "line"))
    click(40, 40)
    lines = kinds(s, "line")
    checks["the chain goes on from the arc's end, a line"] = len(lines) == nlines + 1
    if arcs and len(lines) == nlines + 1:
        ends = {arcs[-1]["start"], arcs[-1]["end"]}
        new = lines[-1]
        joined = bool({new["p0"], new["p1"]} & ends) or any(
            k["type"] == "coincident" and set(k["refs"]) & ends and set(k["refs"]) & {new["p0"], new["p1"]}
            for k in s._data().get("constraints", []))
        checks["... joined to the arc's end"] = joined
    # Change the linetype mid-chain. The toggle, not the previous segment,
    # determines whether the tangent arc participates in the profile.
    cc.app.command("construction")
    narcs = len(kinds(s, "arc"))
    st = move(60 + 0.4, 30 + 0.3, "ctrl")
    checks["Ctrl: the arc's end snaps to an existing point"] = (st.get("snap") or {}).get("point") == str(P) and st.get("arc_mode")
    click(60 + 0.4, 30 + 0.3, "ctrl")
    arcs = kinds(s, "arc")
    checks["... a second tangent arc, ending on that point"] = len(arcs) == narcs + 1 and str(P) in (arcs[-1]["start"], arcs[-1]["end"]) \
        if len(arcs) == narcs + 1 else False
    checks["Ctrl arc from a normal line respects Construction"] = len(arcs) == narcs + 1 and arcs[-1].get("construction", False)
    checks["switching on leaves the preceding line normal"] = not kinds(s, "line")[-1].get("construction", False)
    # Alt: snapping off (the arc's modifier isn't).
    st = move(75, 10, "alt")
    checks["Alt: snapping off, no arc"] = st.get("suppressed") is True and st.get("arc_mode") is False
    cc.app.key("Escape")
    # The drag off a construction line's end creates a construction arc too.
    click(-40, -20)
    click(-20, -20)
    narcs = len(kinds(s, "arc"))
    end, far = at(-20, -20), at(-10, -10)
    cc.app.mouse("press", end[0], end[1])
    for k in range(1, 9):
        cc.app.mouse("drag", end[0] + (far[0] - end[0]) * k / 8, end[1] + (far[1] - end[1]) * k / 8)
        cc.app.wait(20)
    cc.app.mouse("release", far[0], far[1])
    cc.app.wait(150)
    arcs = kinds(s, "arc")
    checks["a drag off the chain's end: a tangent arc"] = len(arcs) == narcs + 1
    checks["construction line and dragged arc"] = kinds(s, "line")[-1].get("construction", False) and arcs[-1].get("construction", False)
    click(-10, 10)
    click(0, 20, "ctrl")
    arcs = kinds(s, "arc")
    checks["construction line and Ctrl arc"] = (len(arcs) == narcs + 2 and
        kinds(s, "line")[-1].get("construction", False) and arcs[-1].get("construction", False))
    click(15, 20)
    cc.app.command("construction")
    click(25, 30, "ctrl")
    arcs = kinds(s, "arc")
    checks["toggle off mid-chain makes a normal Ctrl arc"] = (len(arcs) == narcs + 3 and
        kinds(s, "line")[-1].get("construction", False) and not arcs[-1].get("construction", False))
    cc.app.key("Escape")
    cc.app.key("Escape")
    cc.app.sketch_tool("tangent_arc")
    cc.app.command("construction")
    click(-40, -20)
    click(-50, -10)
    arcs = kinds(s, "arc")
    checks["standalone Tangent Arc respects Construction"] = len(arcs) == narcs + 4 and arcs[-1].get("construction", False)
    cc.app.key("Escape")
    checks["the sketch solves"] = s.status()["solved"]
    info["status"] = s.status()
    cc.app.finish_sketch()
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

ok = bool(checks) and all(checks.values())
print("RESULT " + json.dumps({"checks": checks, "info": info, "ok": ok}, default=str))
cc.app.quit()

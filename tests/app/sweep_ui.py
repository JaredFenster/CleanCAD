"""Every command on the ribbon, run on a real model the way a person would: opened, a pick, then cancelled; opened, a pick, then OK. What's asked of each isn't what it does but
that it behaves: Escape leaves the model as it was and nothing open, OK is one undo step that undoes cleanly, nothing raises, and nothing stays on screen for the next command.
Writes what it found to sweep_ui.json beside the shots. CLEANCAD_TEST_MODALS=1 cleancad --no-recover --size 1400x900 --python <this>"""
import json
import os
import tempfile
import time
import traceback

import cleancad as cc

SHOTS = os.environ.get("CLEANCAD_SHOTS") or tempfile.gettempdir()
LOG = os.path.join(SHOTS, "sweep_ui.json")
ONLY = [x for x in os.environ.get("CLEANCAD_SWEEP_ONLY", "").split(",") if x]

# What leaves the app, or isn't a command on the model.
SKIP = {"quit", "exit", "new_design", "new_assembly", "close_design", "next_design", "previous_design", "show_data_panel", "command_search"}
# What only means anything with a sheet open.
DRAWING = {"base_view", "projected_view", "section_view", "detail_view", "smart_dimension", "overall_dimensions", "note", "bill_of_materials", "title_block", "sheet_settings",
           "export_pdf", "export_dxf", "export_svg", "close_drawing"}
findings = []
ran = []


def finding(command, kind, detail=""):
    findings.append({"command": command, "kind": kind, "detail": str(detail)[:400]})
    print("FINDING", command, kind, str(detail)[:200], flush=True)


def model():
    d = cc.Design("Sweep")
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), 80, 50)
    s.circle((20, 0), d="12 mm")
    d.extrude("Plate", s, 12)
    k = d.sketch("boss", d.faces().normal("+Z").max("Z").first)
    k.circle((-20, 0), d="18 mm")
    d.extrude("Boss", k, 15, op="join")
    d.fillet("Round", d.edges().parallel("Z").max("X"), "3 mm")
    d.plane("Datum", base="XY", offset=40)
    q = d.sketch("loose", "Datum")
    q.rect_center((0, 0), 30, 20)
    q.point((5, 5))
    cc.app.wait(400)
    cc.app.show("base", "boss", "loose")
    cc.app.view("iso")
    cc.app.wait(200)
    assert not d.errors, d.errors
    return d


def state(d):
    return {"features": [t[0] for t in d.timeline()], "statuses": [t[2] for t in d.timeline()], "volumes": [round(b["volume"], 2) for b in d.bodies], "undo": d._doc.undo_label if d._doc.can_undo else ""}


def clean_up():
    """Whatever's left, closed the way a person would."""
    for _ in range(4):
        ui = cc.app.ui_state()
        if not (ui["feature"] or ui["tool"] or ui["sketch"] or ui["panels"]):
            return
        cc.app.key("Escape")
        cc.app.wait(40)
    ui = cc.app.ui_state()
    if ui["sketch"]:
        cc.app.finish_sketch()


def pick_model():
    """A click on the model's top, as selecting something for the dialog does."""
    x, y = cc.app.project((0, 15, 12))
    cc.app.mouse("move", x, y)
    cc.app.wait(30)
    cc.app.mouse("click", x, y)
    cc.app.wait(160)


def sweep(d, command):
    before = state(d)
    cc.app.next_file("")
    cc.app.next_folder("")
    t0 = time.perf_counter()
    try:
        ok = cc.app.command(command)
    except Exception as e:
        finding(command, "raises when run", e)
        return
    cc.app.wait(120)
    ms = (time.perf_counter() - t0) * 1000
    modals = cc.app.modals()
    if modals:
        ran.append({"command": command, "modal": modals})
    if not ok:
        finding(command, "not run", "the command wasn't found or was disabled")
        return
    if ms > 2500:
        finding(command, "slow to open", "%.0f ms" % ms)

    # Cancelling.
    ui = cc.app.ui_state()
    if ui["feature"] or ui["tool"]:
        pick_model()
        cc.app.key("Escape")
        cc.app.wait(60)
    clean_up()
    cc.app.wait(60)
    if cc.app.modals():
        pass
    after = state(d)
    ui = cc.app.ui_state()
    if ui["feature"] or ui["tool"] or ui["panels"]:
        finding(command, "still open after Escape", ui)
        cc.app.command("select")
    if after != before:
        changed = {k: (before[k], after[k]) for k in before if before[k] != after[k]}
        # Some commands act at once and that's what they're for: an undo must take it back.
        d.undo()
        cc.app.wait(150)
        if state(d)["features"] != before["features"] or state(d)["volumes"] != before["volumes"]:
            finding(command, "acting at once and undo doesn't restore it", (changed, state(d)))
            return False
        ran.append({"command": command, "acted": list(changed)})


def commit(d, command):
    """Opened, a pick, then OK."""
    before = state(d)
    cc.app.next_file("")
    cc.app.next_folder("")
    if not cc.app.command(command):
        return
    cc.app.wait(100)
    if not cc.app.ui_state()["feature"]:
        clean_up()
        if state(d) != before and d._doc.can_undo:
            d.undo()   # (it acted at once: the first pass has looked at that)
            cc.app.wait(150)
        return
    pick_model()
    cc.app.wait(200)
    cc.app.key("Return")
    cc.app.wait(500)
    cc.app.modals()
    ui = cc.app.ui_state()
    after = state(d)
    if len(after["features"]) > len(before["features"]):
        bad = [t for t in d.timeline() if t[2] == "error"]
        if bad:
            finding(command, "OK left a red feature on the timeline", [str(t[3])[:160] for t in bad])
        d.undo()
        cc.app.wait(250)
        now = state(d)
        if now["features"] != before["features"] or now["volumes"] != before["volumes"] or now["statuses"] != before["statuses"]:
            finding(command, "OK then undo doesn't restore the model", (before, now))
    elif ui["feature"]:
        # Still open: it wants more than one pick. That's fine, but it has to cancel.
        cc.app.key("Escape")
        cc.app.wait(80)
    clean_up()
    if state(d)["features"] != before["features"]:
        finding(command, "the model changed without a feature to undo", (before, state(d)))
        return False


def sketch_tools(d):
    """Every sketch tool: into it, a click or two, out, and the sketch is where it was or an undo takes it back."""
    d2 = d.sketch("playground", "XY")
    cc.app.edit_sketch(d2)
    cc.app.wait(200)
    cc.app.view("top")
    cc.app.wait(120)
    tools = ["line", "midpoint_line", "rectangle", "center_rectangle", "circle", "arc3", "point", "dimension", "slot", "polygon", "tangent_arc", "fillet", "trim", "mirror", "offset", "ellipse", "spline",
             "fit_spline", "conic", "extend", "circular_pattern", "rectangular_pattern", "project", "break", "text", "rect3", "circle2", "circle3", "arc_center", "tangent_circle", "chamfer", "intersect",
             "circumscribed_polygon", "edge_polygon", "tangent_circle2", "slot_overall", "slot_center", "slot_arc3", "slot_arc_center", "coincident", "horizontal_vertical", "parallel", "tangent", "curvature"]
    def point(x, y):
        return cc.app.project((x, y, 0))
    for tool in tools:
        if ONLY and "sketch:" + tool not in ONLY:
            continue
        print("sketch tool", tool, flush=True)
        before = (len(d2.curves), len(d2.points), len(d2.dimensions))
        try:
            cc.app.sketch_tool(tool)
            cc.app.wait(60)
            for at in ((-30, -20), (10, 15), (35, -5)):
                x, y = point(*at)
                cc.app.mouse("move", x, y)
                cc.app.wait(15)
                cc.app.mouse("click", x, y)
                cc.app.wait(30)
            cc.app.modals()
            cc.app.key("Escape")
            cc.app.wait(30)
            cc.app.key("Escape")
            cc.app.wait(30)
            cc.app.sketch_tool("select")
            cc.app.wait(20)
        except Exception as e:
            finding("sketch:" + tool, "raises", e)
        if not cc.app.ui_state()["sketch"]:
            finding("sketch:" + tool, "left sketch mode", cc.app.ui_state())
            cc.app.edit_sketch(d2)
            cc.app.wait(120)
        status = d2.status()
        if not status.get("solved", True):
            finding("sketch:" + tool, "the sketch no longer solves", status)
    cc.app.finish_sketch()
    cc.app.wait(120)
    # All of it back, and on.
    for _ in range(400):
        if not d._doc.can_undo or "playground" not in [t[0] for t in d.timeline()]:
            break
        d.undo()
    cc.app.wait(200)
    if "playground" in [t[0] for t in d.timeline()]:
        finding("sketch tools", "undo didn't take the sketch away", d.timeline())


def drawing_commands(d):
    cc.app.command("drawing")
    cc.app.wait(400)
    for command in sorted(DRAWING - {"close_drawing"}):
        if ONLY and command not in ONLY:
            continue
        print("drawing command", command, flush=True)
        cc.app.next_file("")
        try:
            cc.app.command(command)
            cc.app.wait(150)
            cc.app.modals()
            cc.app.key("Escape")
            cc.app.wait(80)
        except Exception as e:
            finding("drawing:" + command, "raises", e)
    cc.app.command("close_drawing")
    cc.app.wait(200)
    for _ in range(4):
        if d.drawings and d._doc.can_undo:
            d.undo()
    ui = cc.app.ui_state()
    if ui["tool"] or ui["panels"]:
        finding("drawing", "something left open", ui)
    clean_up()


def tab_switching(d):
    """A tab changed with each kind of thing open: nothing carried over."""
    other = cc.Design("Other")
    s = other.sketch("sk", "XY")
    s.circle((0, 0), d="30 mm")
    other.extrude("E", s, 10)
    cc.app.wait(250)
    for command in ("extrude", "fillet", "joint", "measure", "interference", "section_analysis", "change_parameters", "appearance"):
        cc.app.show(d)
        cc.app.wait(120)
        cc.app.command(command)
        cc.app.wait(120)
        cc.app.show(other)
        cc.app.wait(150)
        ui = cc.app.ui_state()
        if ui["feature"] or ui["tool"]:
            finding("tabs:" + command, "still open in the other tab", ui)
        if cc.app.design().name != "Other" or len(cc.app.design().bodies) != 1:
            finding("tabs:" + command, "the wrong design showing", cc.app.design().name)
        clean_up()
    cc.app.show(d)
    cc.app.edit_sketch(d._sketch_for_sweep)
    cc.app.wait(150)
    cc.app.show(other)
    cc.app.wait(150)
    if cc.app.ui_state()["sketch"]:
        finding("tabs:sketch", "sketch mode carried to the other tab", cc.app.ui_state())
    cc.app.show(d)
    cc.app.wait(150)
    cc.app.close(other, answer="discard")
    cc.app.wait(150)


def main():
    d = model()
    d._sketch_for_sweep = d.sketch_of("loose")
    baseline = state(d)
    specs = cc.app.command_specs()
    # (Disabled ones are for the other kind of design: an assembly's in this part.)
    commands = [s["id"] for s in specs if s["id"] not in SKIP and not s.get("pending") and not s.get("sketch") and s["id"] not in DRAWING
                and s.get("enabled", True)]
    pending = [s["id"] for s in specs if s.get("pending")]
    if pending:
        finding("ribbon", "still says it's coming later", pending)
    print("commands", len(commands), flush=True)
    for command in commands:
        if ONLY and command not in ONLY:
            continue
        print("command", command, flush=True)
        started = time.perf_counter()
        if command == "drawing":
            continue   # (drawing_commands)
        try:
            if sweep(d, command) is False or commit(d, command) is False:
                d = model()
                d._sketch_for_sweep = d.sketch_of("loose")
                baseline = state(d)
        except Exception as e:
            finding(command, "raised", traceback.format_exc()[-400:])
            clean_up()
        # Some commands open another design, or close it.
        if cc.app.design().name != "Sweep" or state(cc.app.design())["features"] != baseline["features"]:
            ran.append({"command": command, "left": cc.app.design().name})
            if cc.app.design().name != "Sweep":
                cc.app.close(answer="discard")
                cc.app.wait(150)
            if cc.app.design().name != "Sweep" or state(cc.app.design())["features"] != baseline["features"]:
                d = model()
                d._sketch_for_sweep = d.sketch_of("loose")
                baseline = state(d)
            else:
                d = cc.app.design()
                d._sketch_for_sweep = d.sketch_of("loose")
        cc.app.select([])
        if time.perf_counter() - started > 8:
            finding(command, "slow", "%.1f s" % (time.perf_counter() - started))
        with open(LOG, "w", encoding="utf-8") as f:
            json.dump({"findings": findings, "ran": ran}, f, indent=1)
    sketch_tools(d)
    drawing_commands(d)
    tab_switching(d)
    with open(LOG, "w", encoding="utf-8") as f:
        json.dump({"findings": findings, "ran": ran}, f, indent=1)


ok = True
try:
    main()
except Exception:
    traceback.print_exc()
    finding("sweep", "ran through", traceback.format_exc()[-500:])
    ok = False
print("RESULT", json.dumps({"findings": len(findings), "ok": ok and not findings}), flush=True)
cc.app.quit()

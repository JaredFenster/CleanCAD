"""Every feature dialog given what it asks for, by clicks, then OK: does the feature it makes actually build? Counting features isn't enough: Plane at Angle on a sketch line was added red for as long as it existed.
Each select field gets a click on something of the kind it wants. Reports each dialog's outcome to dialogs_ui.json beside the shots; what can't be built from these simple picks is listed, and those the model should
have been able to satisfy are failures. CLEANCAD_TEST_MODALS=1 cleancad --no-recover --size 1400x900 --python <this>"""
import json
import os
import re
import tempfile
import traceback

import cleancad as cc

SHOTS = os.environ.get("CLEANCAD_SHOTS") or tempfile.gettempdir()
ONLY = [x for x in os.environ.get("CLEANCAD_SWEEP_ONLY", "").split(",") if x]
outcomes = {}
edits = {}
hidden_after_undo = []

# Where a click finds each kind of thing on the model below, in turn for a dialog asking for several of one kind.
PICKS = {
    "Profiles": [(0, 0, 40), (-30, -15, 0)],
    "EdgesProfiles": [(40, 0, 12)],
    "Faces": [(25, 15, 12), (40, 0, 6), (0, -25, 6)],
    "Edges": [(0, 25, 12), (0, -25, 12), (-40, 0, 12)],
    "EdgesFaces": [(0, 25, 12)],
    "Bodies": [(25, 15, 12)],
    "Plane": [(25, 15, 12), (40, 0, 6), (0, -25, 6)],
    "Round": [(-13.6, -6.4, 20)],
    "Axis": [(0, 10, 40), (15, 0, 40)],
    "Point": [(5, 5, 40), (15, 10, 40), (-15, 10, 40)],
    "Path": [(0, 10, 40)],
    "SketchPoints": [(5, 5, 40)],
    "SketchCurves": [(0, 10, 40), (15, 0, 40)],
    "Target": [(25, 15, 12)],
    "JointOrigin": [(25, 15, 12), (0, -25, 6)],
}


# What wants a round face.
ROUND = {"thread", "tangent_plane", "axis_through_cylinder_cone_torus"}

# Kinds that come from one stock: a second field of either takes the next spot (a draft's faces aren't its plane).
SHARED = {"Plane": "Faces", "Faces": "Faces", "Path": "Path", "Axis": "Path"}

# Dialogs that need more than the plain model: a mesh body (the plate tessellated), a sheet metal part, one unfolded.
MESH = {"repair", "generate_face_groups", "remesh", "reduce", "plane_cut", "convert_mesh"}
SHEET = {"unfold", "create_flat_pattern"}
UNFOLDED = {"refold_faces"}
SHEET_PICKS = {"Faces": [(20, 10, 2), (40, 0, 1)], "Bodies": [(20, 10, 2)], "Edges": [(40, 0, 2)], "EdgesFaces": [(40, 0, 2)], "Plane": [(20, 10, 2)]}


def variant(command):
    return "mesh" if command in MESH else "sheet" if command in SHEET else "unfolded" if command in UNFOLDED else "plain"


def model(kind="plain"):
    if kind in ("sheet", "unfolded"):
        d = cc.Design("Dialogs")
        d.sheet_rule("Rule", thickness=2, bend_radius=2)
        s = d.sketch("base", "XY")
        s.rect_center((0, 0), 80, 50)
        d.flange("Base", s)
        d.flange("Side", edges=[d.edges().parallel("Y").max("X").max("Z").first], height=20)
        if kind == "unfolded":
            d.unfold("U")
        cc.app.wait(400)
        cc.app.view("iso")
        cc.app.wait(250)
        assert not d.errors, d.errors
        return d
    d = cc.Design("Dialogs")
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), 80, 50)
    s.circle((20, 0), d="12 mm")
    d.extrude("Plate", s, 12)
    k = d.sketch("boss", d.faces().normal("+Z").max("Z").first)
    k.circle((-20, 0), d="18 mm")
    d.extrude("Boss", k, 15, op="join")
    d.plane("Datum", base="XY", offset=40)
    q = d.sketch("loose", "Datum")
    q.rect_center((0, 0), 30, 20)
    q.point((5, 5))
    cc.app.wait(400)
    if kind == "mesh":
        d.tessellate("Mesh", deflection=0.05)
    cc.app.show("loose")
    cc.app.view("iso")
    cc.app.wait(250)
    assert not d.errors, d.errors
    return d


def click(p):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.wait(20)
    cc.app.mouse("click", x, y)
    cc.app.wait(90)


def run(d, spec):
    command = spec["id"]
    before = [t[0] for t in d.timeline()]
    if "loose" in before:
        if not cc.app.visible("loose"):
            hidden_after_undo.append(command)
        cc.app.show("loose")
    cc.app.view("iso")
    cc.app.wait(60)
    cc.app.next_file("")
    cc.app.next_folder("")
    cc.app.command(command)
    cc.app.wait(90)
    if not cc.app.ui_state()["feature"]:
        return "no dialog"
    used = {}
    # (Of those with one label, Objects by the type chosen, the first: Bodies.)
    selects = [f for f in spec["fields"] if f["kind"] == "select" and not f.get("optional") and f["key"] not in ("_faces", "_features")]
    if not selects:   # (all optional: the first, as the dialog starts with it)
        selects = [f for f in spec["fields"] if f["kind"] == "select"][:1]
    for i, field in enumerate(selects):
        kind = field.get("pick", "Faces")
        if command in ROUND and kind == "Faces":
            kind = "Round"
        table = SHEET_PICKS if variant(command) in ("sheet", "unfolded") else PICKS
        spots = table.get(kind, table["Faces"])
        stock = SHARED.get(kind, kind)
        n = used.get(stock, 0)
        used[stock] = n + 1
        # Into its field, as a person would.
        name = "command:" + re.sub("[^a-z0-9]+", "_", field["label"].lower())
        if cc.app.visible_widget(name):
            cc.app.mouse("click", 6, 6, widget=name)
            cc.app.wait(40)
        click(spots[min(n, len(spots) - 1)])
        if field.get("multi") and kind == "Point":
            click(spots[1])
            click(spots[2])
        if field.get("multi") and command == "point_through_three_planes":
            for spot in spots[1:3]:
                click(spot)
    cc.app.wait(300)
    cc.app.modals()
    cc.app.key("Return")
    cc.app.wait(500)
    problem = ""
    if cc.app.ui_state()["feature"] and cc.app.visible_widget("command:problem"):
        problem = cc.app.widget_text("command:problem")
    now = d.timeline()
    made = [t for t in now if t[0] not in before]
    still = cc.app.ui_state()["feature"]
    if still:
        cc.app.key("Escape")
        cc.app.wait(60)
    for _ in range(4):
        ui = cc.app.ui_state()
        if not (ui["feature"] or ui["tool"]):
            break
        cc.app.key("Escape")
        cc.app.wait(40)
    if made:
        statuses = [t[2] for t in made]
        messages = [str(t[3])[:200] for t in made if t[3]]
        if statuses == ["ok"]:
            edits[command] = edit_round_trip(d, made[0][0])
        d.undo()
        cc.app.wait(200)
        return "built" if statuses == ["ok"] else "%s: %s" % (statuses, messages)
    if problem:
        return "refused: " + re.sub(r"<[^>]+>", "", problem)[:240]
    return "wanted more: " + cc.app.status_text()[:120] if hasattr(cc.app, "status_text") else "wanted more"


def _comparable(d, name):
    f = dict(d._feature(name))
    for k in ("id", "parameters"):
        f.pop(k, None)
    return json.dumps(f, sort_keys=True), sorted((b["name"], round(b["volume"], 3), round(b["area"], 2)) for b in d.bodies)


def edit_round_trip(d, name):
    """Its dialog again, from a double-click on the timeline, and OK with nothing touched: the same feature and the same model."""
    data, bodies = _comparable(d, name)
    depth = d._doc.undo_depth
    index = [t[0] for t in d.timeline()].index(name)
    cc.app.mouse("double", 20 + 30 * index, 18, widget="timeline")
    cc.app.wait(400)
    cc.app.modals()
    if not cc.app.ui_state()["feature"]:
        return "no edit dialog"
    cc.app.key("Return")
    cc.app.wait(500)
    stuck = ""
    if cc.app.ui_state()["feature"]:
        stuck = cc.app.widget_text("command:problem") if cc.app.visible_widget("command:problem") else "the dialog stayed"
        cc.app.key("Escape")
        cc.app.wait(60)
    data2, bodies2 = _comparable(d, name)
    while d._doc.undo_depth > depth:
        d.undo()
    cc.app.wait(150)
    if stuck:
        return "OK refused: " + re.sub(r"<[^>]+>", "", stuck)[:200]
    if data2 != data:
        a, b = json.loads(data), json.loads(data2)
        return "data changed: " + json.dumps({k: (a.get(k), b.get(k)) for k in set(a) | set(b) if a.get(k) != b.get(k)})[:400]
    if bodies2 != bodies:
        return "model changed: %s -> %s" % (bodies, bodies2)
    return "same"


def main():
    kind = "plain"
    d = model()
    shape = [t[0] for t in d.timeline()]
    specs = [s for s in cc.app.command_specs() if s.get("feature_type") and not s.get("sketch") and not s.get("pending")]
    order = ["plain", "mesh", "sheet", "unfolded"]
    specs.sort(key=lambda s: order.index(variant(s["id"])))
    print("dialogs", len(specs), flush=True)
    for spec in specs:
        if ONLY and spec["id"] not in ONLY:
            continue
        print("dialog", spec["id"], flush=True)
        if variant(spec["id"]) != kind:
            kind = variant(spec["id"])
            for x in cc.app.designs():
                cc.app.close(x, answer="discard")
            d = model(kind)
            shape = [t[0] for t in d.timeline()]
        try:
            outcomes[spec["id"]] = {"type": spec["feature_type"], "outcome": run(d, spec), "fields": [(f["key"], f.get("pick")) for f in spec["fields"] if f["kind"] == "select"]}
        except Exception:
            outcomes[spec["id"]] = {"outcome": "raised: " + traceback.format_exc()[-300:]}
        if cc.app.design().name != "Dialogs" or [t[0] for t in cc.app.design().timeline()] != shape:
            outcomes[spec["id"]]["left"] = [t[0] for t in cc.app.design().timeline()]
            for x in cc.app.designs():
                cc.app.close(x, answer="discard")
            d = model(kind)
        if spec["id"] in edits:
            outcomes[spec["id"]]["edit"] = edits[spec["id"]]
        with open(os.path.join(SHOTS, "dialogs_ui.json"), "w", encoding="utf-8") as f:
            json.dump(outcomes, f, indent=1)


ok = True
try:
    main()
except Exception:
    traceback.print_exc()
    ok = False
if hidden_after_undo:
    print("FAILED the sketch stayed hidden after what used it was undone, before:", hidden_after_undo[:6], flush=True)
bad = {k: v["outcome"] for k, v in outcomes.items() if v["outcome"].startswith(("raised", "['error"))}
for k, v in bad.items():
    print("FAILED", k, v[:300], flush=True)
bad_edits = {k: v for k, v in edits.items() if v != "same"}
for k, v in bad_edits.items():
    print("FAILED edit", k, v[:400], flush=True)
print("RESULT", json.dumps({"dialogs": len(outcomes), "built": sum(1 for v in outcomes.values() if v["outcome"] == "built"), "bad": len(bad), "edited": len(edits), "bad_edits": len(bad_edits), "ok": ok and not bad and not bad_edits}), flush=True)
cc.app.quit()

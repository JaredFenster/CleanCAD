'CleanCAD regression coverage.'
import json
import math
import os
import shutil
import tempfile
import sys
from pathlib import Path
import traceback

import cleancad as cc

checks = []
failed = []


def check(name, ok, detail=""):
    checks.append(name)
    print("CHECK", name, bool(ok), "" if ok else detail, flush=True)
    if not ok:
        failed.append({"check": name, "detail": str(detail)[:600]})


def rows():
    return cc.app.rows("browser:tree")


def row(key):
    for r in rows():
        if r["key"] == key:
            return r
    return None


def children(key):
    """The rows right under `key` (by depth, in order)."""
    out, depth, inside = [], None, False
    for r in rows():
        if inside:
            if r["depth"] <= depth:
                break
            if r["depth"] == depth + 1:
                out.append(r)
        elif r["key"] == key:
            inside, depth = True, r["depth"]
    return out


def wait_trees(timeout=60000):
    waited = 0
    while waited < timeout:
        st = cc.app.ui_state()["part_trees"]
        if st["pending"] == 0 and st["trees"]:
            return st
        cc.app.wait(200)
        waited += 200
    return cc.app.ui_state()["part_trees"]


def selected_objects():
    return sorted(s["body"] + "@" + s["occurrence"] for s in cc.app.selection() if s["kind"] == "body")


def quick_measure():
    return cc.app.widget_text("measure:quick") if cc.app.visible_widget("measure:quick") else ""


try:
    folder = tempfile.mkdtemp(prefix="asm_browser_")
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "fixtures"))
    from assemblies import nested
    fixture = nested(folder)
    plate_path, pin_path, sub_path, mid_path, top_path = (fixture["paths"][n] for n in ("Plate", "Pin", "Sub", "Mid", "Top"))
    plate, pin, sub, mid, top, qm, qp, hinge = (fixture[n] for n in ("plate", "pin", "sub", "mid", "top", "qm", "qp", "hinge"))
    check("the pin has two bodies", len(pin.bodies) == 2, pin.bodies)
    os.environ["CLEANCAD_TEST_PART_TREE_DELAY_MS"] = "3000"
    cc.app.show(top)
    cc.app.view("top")
    early = cc.app.project((-15, 0, 27))
    check("part-tree arrival is delayed for the early-click regression", cc.app.ui_state()["part_trees"]["pending"] > 0,
          cc.app.ui_state()["part_trees"])
    cc.app.mouse("click", *early)   # before explicitly waiting for the asynchronous part tree
    check("a pending part click does not start a quick measure", quick_measure() == "", quick_measure())
    pending_selection = cc.app.selection()
    cc.app.key("V")
    check("V while a component pick is pending never hides just its provisional body",
          cc.app.selection() == pending_selection and all(cc.app.visible("body:" + s["body"] + "@" + s["occurrence"])
                                                        for s in pending_selection))

    st = wait_trees()
    check("the rigid sub-assembly's parts are worked out", st["pending"] == 0 and any(t and t["nodes"] == 5 and t["bodies"] == 6
                                                                                    for t in st["trees"].values()), st)
    check("a click before the tree wait resolves to the Pin, never the entire rigid insert",
          len(selected_objects()) == 2 and (cc.app.ui_state()["part_pick"] or {}).get("bodies") == 2,
          (selected_objects(), cc.app.ui_state()["part_pick"]))
    cc.app.select([])
    os.environ.pop("CLEANCAD_TEST_PART_TREE_DELAY_MS", None)

    # ---- 2. the tree: occurrence -> its occurrences -> (a sub-assembly's) parts -> bodies
    cc.app.expand_row("browser:tree", "occurrence:" + qm)
    under = children("occurrence:" + qm)
    check("the sub-assembly opens out to its own occurrences, no bodies",
          [r["text"] for r in under] == ["Sub:1", "Plate:1"] and all(r["key"].startswith("part:") for r in under),
          [(r["text"], r["key"]) for r in under])
    sub_key = next((r["key"] for r in under if r["text"] == "Sub:1"), "")
    cc.app.expand_row("browser:tree", sub_key)
    parts = children(sub_key)
    check("a sub-assembly inside it opens out to its part files",
          [r["text"] for r in parts] == ["Plate:1", "Pin:1", "Pin:2"] and all(r["key"].startswith("part:") for r in parts),
          [(r["text"], r["key"]) for r in parts])
    pin1 = next((r["key"] for r in parts if r["text"] == "Pin:1"), "")
    check("a part's bodies aren't rows till it's opened out", not children(pin1), children(pin1))
    cc.app.expand_row("browser:tree", pin1)
    bodies = children(pin1)
    check("opened out, the part's two bodies", len(bodies) == 2 and all(r["key"].startswith("body:") for r in bodies),
          [(r["text"], r["key"]) for r in bodies])
    pin1_objects = sorted(r["key"][5:] for r in bodies)

    # ---- eyes and isolate on a part row
    cc.app.hide(pin1)
    check("a part row's eye hides its bodies",
          all(not cc.app.visible("body:" + o) for o in pin1_objects) and cc.app.visible(sub_key), [cc.app.visible("body:" + o) for o in pin1_objects])
    others = [r["key"] for r in children(sub_key) if r["key"] != pin1]
    cc.app.expand_row("browser:tree", others[0])
    other_body = children(others[0])[0]["key"]
    check("... and only its", cc.app.visible(other_body), other_body)
    cc.app.show(pin1)
    check("shown again", all(cc.app.visible("body:" + o) for o in pin1_objects))

    # ---- a single click: the part file whole; a double-click: just the body
    cc.app.view("top")
    cc.app.wait(300)
    x, y = cc.app.project((-15, 0, 27))   # (Pin:1's head, from above)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    sel = cc.app.selection()
    check("a click takes the whole lowest-level part file (both bodies of that Pin)", selected_objects() == pin1_objects, sel)
    pick = cc.app.ui_state()["part_pick"]
    check("... its part row selected in the browser", pick and pick["key"] == pin1 and (row(pin1) or {}).get("selected"),
          (pick, row(pin1)))
    check("a two-body part has no quick-measure readout", quick_measure() == "", quick_measure())
    # V keeps the semantic part pick, including when the cursor is still over its selected body.
    cc.app.key("V")
    check("V hides the selected nested component", not cc.app.visible(pin1) and cc.app.visible(other_body))
    check("hiding a component clears its selection", not cc.app.selection() and not cc.app.ui_state()["part_picks"])
    cc.app.show(pin1)
    check("showing the component restores its bodies", all(cc.app.visible("body:" + o) for o in pin1_objects))
    cc.app.hide("body:" + pin1_objects[0])
    cc.app.hide(pin1)
    cc.app.show(pin1)
    check("component visibility preserves an independently hidden body", not cc.app.visible("body:" + pin1_objects[0])
          and cc.app.visible("body:" + pin1_objects[1]))
    cc.app.key("Shift+V")
    cc.app.select([])
    cc.app.mouse("move", x, y)
    cc.app.key("V")
    check("hover V hides the lowest nested component, not one body or the containing assembly",
          not cc.app.visible(pin1) and cc.app.visible(sub_key) and cc.app.visible(other_body))
    cc.app.show(pin1)
    cc.app.mouse("click", x, y)
    cc.app.mouse("click", x + 1, y)
    check("a repeated part click within 4 px does not cycle to another body", selected_objects() == pin1_objects, selected_objects())
    # Mid's bodies share a placement (one rigid insert): drawn as one batch. The selected one (its range in the batch, tinted) shows
    # selected; the batch isn't broken up for it (ViewWindow's partial batches).
    vw, vh = cc.app.view_size()
    cc.app.mouse("move", 3, 3)   # (hover off it)
    cc.app.wait(200)
    shot = os.path.join(folder, "selected.png")
    cc.app.screenshot(shot)
    tinted = cc.app.image_pixel(shot, x / vw, y / vh)
    frame = cc.app.ui_state()["frame_stats"]
    cc.app.select([])
    cc.app.wait(200)
    cc.app.screenshot(shot)
    plain = cc.app.image_pixel(shot, x / vw, y / vh)
    check("a selected body inside a batch is drawn in the selection's tint", sum(abs(a - b) for a, b in zip(tinted, plain)) > 40,
          (tinted, plain))
    # (Mid's six bodies share its placement: one batch; broken up for the selected one, none would be batched.)
    check("... its batch still drawn as one (all six of Mid's bodies)", frame["batches"] == 1 and frame["batched_objects"] == 6, frame)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.mouse("double", x, y)
    sel = cc.app.selection()
    got = sorted(s_["body"] + "@" + s_["occurrence"] for s_ in sel)
    check("a double-click takes just the clicked body, including its final native release", len(got) == 1 and got[0] in pin1_objects, got)
    head_object = got[0]
    pick = cc.app.ui_state()["part_pick"]
    check("... its body row, not its part row, selected", pick is None and (row("body:" + head_object) or {}).get("selected")
          and not (row(pin1) or {}).get("selected"), (pick, row(pin1)))

    # A part placed as its own occurrence: that occurrence's bodies.
    xs, ys = cc.app.project((80, 10, 4))   # (the lone plate's top)
    cc.app.mouse("click", xs, ys)
    got = sorted(s_["body"] + "@" + s_["occurrence"] for s_ in cc.app.selection())
    check("a click on a part placed by itself takes its occurrence's bodies",
          len(got) == 1 and all(g.endswith("@" + qp) for g in got) and (cc.app.ui_state()["part_pick"] or {}).get("key") == "occurrence:" + qp, got)
    lone = got
    cc.app.mouse("click", x, y, modifiers="shift")
    check("Shift-click adds a whole part", selected_objects() == sorted(lone + pin1_objects), selected_objects())
    check("both part rows selected", (row(pin1) or {}).get("selected") and (row("occurrence:" + qp) or {}).get("selected"),
          cc.app.ui_state()["part_picks"])
    cc.app.mouse("click", x, y, modifiers="shift")
    check("Shift-click on a selected part keeps it", selected_objects() == sorted(lone + pin1_objects), selected_objects())
    cc.app.mouse("click", x, y, modifiers="ctrl")
    check("Ctrl-click removes the whole part", selected_objects() == lone, selected_objects())
    cc.app.mouse("click", x, y, modifiers="ctrl")
    check("Ctrl-click adds the whole part", selected_objects() == sorted(lone + pin1_objects), selected_objects())
    cc.app.key("V")
    check("V over a selected component hides all selected components",
          not cc.app.visible(pin1) and not cc.app.visible("occurrence:" + qp) and cc.app.visible(other_body))
    cc.app.key("Shift+V")
    cc.app.mouse("click", xs, ys)
    cc.app.mouse("click", x, y, modifiers="shift")
    cc.app.mouse("double", x, y, modifiers="ctrl")
    check("Ctrl-double-click on a whole selected part removes only its clicked body",
          selected_objects() == sorted(lone + [o for o in pin1_objects if o != head_object]), selected_objects())
    cc.app.mouse("double", x, y, modifiers="shift")
    check("Shift-double-click restores that body without changing its siblings", selected_objects() == sorted(lone + pin1_objects),
          selected_objects())
    cc.app.mouse("click", xs, ys)
    cc.app.mouse("double", x, y, modifiers="shift")
    check("Shift-double-click adds only the body, not the first click's whole part", selected_objects() == sorted(lone + [head_object]),
          selected_objects())
    cc.app.mouse("double", x, y, modifiers="ctrl")
    check("Ctrl-double-click removes only the body once", selected_objects() == lone, selected_objects())
    cc.app.mouse("double", x, y, modifiers="ctrl")
    check("Ctrl-double-click adds only the body once", selected_objects() == sorted(lone + [head_object]), selected_objects())
    cc.app.mouse("double", xs, ys)
    check("a single-body occurrence's double-click still selects its body row", cc.app.ui_state()["part_pick"] is None
          and (row("body:" + lone[0]) or {}).get("selected"), cc.app.ui_state()["part_pick"])

    # A dialog keeps its face picks; closing it restores assembly selection.
    cc.app.select([])
    cc.app.command("measure")
    cc.app.mouse("click", x, y)
    check("Measure keeps its ordinary face pick", not cc.app.ui_state()["bodies_first"]
          and all(s["kind"] == "face" for s in cc.app.selection()) and len(cc.app.selection()) == 1, cc.app.selection())
    cc.app.key("Escape")
    cc.app.wait(100)
    edge = cc.app.project((80, -20, 4))
    cc.app.mouse("double", *edge)
    chain = cc.app.selection()
    check("an assembly edge's double-click still selects its tangent chain", len(chain) == 8 and all(s["kind"] == "edge" for s in chain), chain)

    # A part row clicked: its bodies selected.
    cc.app.click_row("browser:tree", others[0])
    cc.app.wait(100)
    got = sorted(s_["body"] + "@" + s_["occurrence"] for s_ in cc.app.selection())
    check("a part row clicked selects its bodies", got == [other_body[5:]], got)
    cc.app.select([])

    # Isolate a part row: the rest hidden (the lone pin isn't picked any more).
    cc.app.context_menu("browser:tree", row=pin1, entry="Isolate")
    cc.app.wait(200)
    hit = cc.app.pick(xs, ys)
    check("Isolate on a part row hides everything else", hit is None or hit.get("occurrence") != qp, hit)
    cc.app.context_menu("browser:tree", row=pin1, entry="Exit Isolate")
    cc.app.wait(200)
    hit = cc.app.pick(xs, ys)
    check("Exit Isolate shows it again", hit is not None and hit.get("occurrence") == qp, hit)

    # ---- 3. the Joints folder
    jrows = children("joints")
    check("the Joints folder lists the joints", [r["text"] for r in jrows] == ["Hinge", "Spare"], [(r["text"], r["key"]) for r in jrows])
    spare_row = next((r for r in jrows if r["text"] == "Spare"), None)
    check("a suppressed joint's row says so", spare_row and "Suppressed" in spare_row["tip"], spare_row)
    hinge_key = next(r["key"] for r in jrows if r["text"] == "Hinge")
    items = [i["text"] for i in cc.app.context_menu("browser:tree", row=hinge_key, entry="")]
    check("a joint's menu: Edit, Drive, Suppress, Rename, Delete",
          all(e in items for e in ("Edit", "Drive", "Suppress", "Rename", "Delete")), items)
    items = [i["text"] for i in cc.app.context_menu("browser:tree", row=spare_row["key"], entry="")]
    check("a suppressed one's: Unsuppress", "Unsuppress" in items and "Drive" not in items, items)

    # The glyph, drawn through the model and picked there.
    cc.app.view("iso")
    cc.app.wait(300)
    glyphs = cc.app.ui_state()["joint_glyphs"]
    jkey = hinge_key.split(":", 1)[1]
    check("the hinge's glyph is drawn", jkey in glyphs, glyphs)
    gx, gy = cc.app.project(tuple(glyphs[jkey]))
    hits = cc.app.pick_list(gx, gy)
    first = hits[0] if hits else {}
    check("its glyph inside the plate is picked through the model (not hidden)",
          first.get("id") == "joint:" + jkey and not first.get("hidden"), hits[:3])
    cc.app.hide(hinge_key)
    check("its eye hides the glyph", jkey not in cc.app.ui_state()["joint_glyphs"], cc.app.ui_state()["joint_glyphs"])
    cc.app.show(hinge_key)

    # A click on its row: the jog handles; dragging the ring turns the pin.
    cc.app.click_row("browser:tree", hinge_key)
    cc.app.wait(200)
    jog = cc.app.ui_state()["jog"]
    check("a joint's row clicked shows its jog handles", jog and jog.get("joint") == jkey and jog.get("handles"), jog)
    before = top.world(qp)
    ring = next((h for h in (jog or {}).get("handles", []) if h["kind"] == "ring"), None)
    if ring:
        kx, ky = ring["knob"]
        cc.app.mouse("move", kx, ky)
        cc.app.mouse("press", kx, ky)
        for deg in (10, 20, 30, 40, 45):
            t = math.radians(deg)
            c, u, v, r = ring["center"], ring["u"], ring["v"], ring["radius"]
            px = cc.app.project(tuple(c[i] + r * (math.cos(t) * u[i] + math.sin(t) * v[i]) for i in range(3)))
            cc.app.mouse("drag", px[0], px[1])
        cc.app.mouse("release", px[0], px[1])
        cc.app.wait(200)
    after = top.world(qp)
    moved = before != after
    check("dragging the hinge's ring turns the plate", moved and abs(top.joint_value("Hinge")) > 1, (before, after, top.joint_value("Hinge")))
    if top.position_pending:
        top.revert_position()

    # Double-click its row: edited.
    cc.app.double_click_row("browser:tree", hinge_key)
    cc.app.wait(300)
    check("a joint's row double-clicked edits it", cc.app.ui_state().get("feature"), cc.app.ui_state().get("feature"))
    cc.app.key("Escape")
    cc.app.wait(200)

    # Suppress from the menu: greyed; undone.
    cc.app.context_menu("browser:tree", row=hinge_key, entry="Suppress")
    cc.app.wait(300)
    status = {n: st_ for n, _t, st_, _m in top.timeline()}
    check("Suppress from its row", status.get("Hinge") == "suppressed" and "Suppressed" in (row(hinge_key) or {}).get("tip", ""), status)
    top.undo()

    # ---- 4. opened again from its file (its kept state): the suppressed joint reads so
    cc.app.close(top, answer="discard")
    again = cc.open(top_path)
    status = {n: st_ for n, _t, st_, _m in again.timeline()}
    check("opened from its kept state, the suppressed joint is 'suppressed' (it read 'ok')", status.get("Spare") == "suppressed"
          and status.get("Hinge") == "ok" and again.info()["built"] == 0, (status, again.info()["built"]))
    check("d.joints leaves the suppressed one out", [j["name"] for j in again.joints] == ["Hinge"], [j["name"] for j in again.joints])

    # A second cold source: a pending single-click must never replace a subsequent body double-click when its tree arrives.
    cold_path = os.path.join(folder, "Mid cold.cca")
    shutil.copyfile(mid_path, cold_path)
    cold = cc.Design("Cold tree", kind="assembly", show=False)
    cold.insert_design(cold_path, grounded=True)
    cold.bodies
    os.environ["CLEANCAD_TEST_PART_TREE_DELAY_MS"] = "3000"
    cc.app.show(cold)
    cc.app.view("top")
    early = cc.app.project((-15, 0, 27))
    check("the stale-retry regression starts with a pending tree", cc.app.ui_state()["part_trees"]["pending"] > 0,
          cc.app.ui_state()["part_trees"])
    cc.app.mouse("click", *early)
    cc.app.mouse("double", *early)
    body_selection = selected_objects()
    wait_trees()
    check("a late part tree cannot replace a subsequent body double-click", len(body_selection) == 1
          and selected_objects() == body_selection and cc.app.ui_state()["part_pick"] is None,
          (body_selection, selected_objects(), cc.app.ui_state()["part_pick"]))

    switch_path = os.path.join(folder, "Mid switch.cca")
    shutil.copyfile(mid_path, switch_path)
    waiting = cc.Design("Waiting tree", kind="assembly", show=False)
    waiting.insert_design(switch_path, grounded=True)
    waiting.bodies
    cc.app.show(waiting)
    cc.app.view("top")
    check("the document-switch regression starts with a pending tree", cc.app.ui_state()["part_trees"]["pending"] > 0,
          cc.app.ui_state()["part_trees"])
    cc.app.mouse("click", *cc.app.project((-15, 0, 27)))
    old_selection = cc.app.selection()
    same_ids = cc.Design("Other document, same object IDs", kind="assembly", show=False)
    same_ids.insert_design(mid_path, grounded=True)
    same_ids.bodies
    cc.app.show(same_ids)
    cc.app.select(old_selection)
    before_tree = selected_objects()
    wait_trees()
    check("a prior document's pending click cannot expand the same IDs in another document", len(before_tree) == 1
          and selected_objects() == before_tree and cc.app.ui_state()["part_pick"] is None,
          (before_tree, selected_objects(), cc.app.ui_state()["part_pick"]))
    os.environ.pop("CLEANCAD_TEST_PART_TREE_DELAY_MS", None)
except Exception:
    failed.append({"check": "exception", "detail": traceback.format_exc()})
    print(traceback.format_exc(), flush=True)

print("RESULT", json.dumps({"checks": len(checks), "failed": failed, "ok": not failed}), flush=True)
cc.app.quit()

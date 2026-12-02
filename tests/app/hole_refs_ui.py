"""Hole: reference edges and personal presets (SolidCraft's, docs/solidcraft/solid-tools.md 3). On a face: Reference 1 / 2
take a straight edge each (clicked into first; after the first the next click goes to Reference 2); each picked edge is
measured from where the hole is now into its Distance row and its own value box by a dimension line in the view (10 px past
the edge, away from the hole), which takes the typing; a typed distance moves the hole; two places refused ("reference
edges place one hole"); OK stores the edges as persistent references; edited, they're picked again where they are. Presets:
Save New (a name asked), "* " before a modified one and Save enabled only then, a preset picked fills the form, Rename,
Delete (asked first); kept in the user's settings, not the design.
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


def state():
    return cc.app.ui_state().get("feature_dialog") or {}


def text(name):
    try:
        return cc.app.widget_text(name)
    except Exception:
        return None


def click(p, wait=500, modifiers=None):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.wait(40)
    if modifiers:
        cc.app.mouse("click", x, y, modifiers=modifiers)
    else:
        cc.app.mouse("click", x, y)
    cc.app.wait(wait)


def near(a, b, tol=1e-3):
    return a is not None and b is not None and all(abs(x - y) < tol for x, y in zip(a, b))


def hole_data(d):
    hs = [f for f in d._definition()["features"] if f["type"] == "hole"]
    return hs[-1]["data"] if hs else {}


def run():
    d = cc.Design("holerefs")
    s = d.sketch("s", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("blk", s, "20 mm")
    cc.app.view("top")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.command("hole")
    cc.app.wait(400)
    check("Reference 1 and 2 on the face placement", cc.app.visible_widget("command:reference_1") and cc.app.visible_widget("command:reference_2"))
    check("no Distance rows till an edge is picked", not cc.app.visible_widget("command:distance_1"))
    click((10, 10, 20))
    check("the place", "1 selected" in (text("command:face") or ""), text("command:face"))
    # Into Reference 1, then the edge along the front (y = 0).
    cc.app.mouse("click", 5, 5, widget="command:reference_1")
    cc.app.wait(200)
    click((22, 0, 20), 800)
    st = state()
    print("STATE1", json.dumps(st.get("hole_refs")), st.get("hole_place"), flush=True)
    r = (st.get("hole_refs") or [{}, {}])
    check("Reference 1 picked, measured from the hole: 10", r[0].get("picked") and abs(r[0].get("distance", 0) - 10) < 1e-4, r)
    check("its Distance 1 row", cc.app.visible_widget("command:distance_1") and (text("command:distance_1") or "").startswith("10"), text("command:distance_1"))
    check("its box in the view, taking the typing", r[0].get("box") is not None and r[0].get("armed") is True, r)
    if r[0].get("box") and r[0].get("foot"):
        hx, hy = cc.app.project(tuple(st["hole_place"]))
        check("the box past the edge, away from the hole", (r[0]["box"][1] - r[0]["foot"][1]) * (hy - r[0]["foot"][1]) < 0, (r[0], hx, hy))
    # Typed straight after the pick: Distance 1 (not the depth); the hole moves to 6 from the front edge.
    depth_before = text("command:depth")
    cc.app.type("6")
    cc.app.wait(1200)
    st = state()
    check("typed: Distance 1 is 6, the depth as it was", (text("command:distance_1") or "").startswith("6") and text("command:depth") == depth_before,
          (text("command:distance_1"), text("command:depth")))
    check("typed: the hole moves (10, 6)", near(st.get("hole_place"), [10, 6, 20], 1e-4), st.get("hole_place"))
    # The next click goes to Reference 2: the left edge (x = 0), measured from where the hole is now.
    click((0, 17, 20), 800)
    r = state().get("hole_refs") or [{}, {}]
    check("the next click: Reference 2, measured: 10", r[1].get("picked") and abs(r[1].get("distance", 0) - 10) < 1e-4, r)
    cc.app.set_widget("command:ref_box_2", "10")   # (the box typed in: exactly)
    cc.app.wait(1200)
    st = state()
    check("held at (10, 6)", near(st.get("hole_place"), [10, 6, 20]), st.get("hole_place"))
    check("the depth arrow follows it", st.get("frame") and near(st["frame"][:2], [10, 6]), st.get("frame"))
    cc.app.view("home")
    cc.app.wait(400)
    cc.app.screenshot(os.path.join(SHOTS, "hole_refs_view.png"))
    cc.app.grab_panel("command:panel", os.path.join(SHOTS, "hole_refs_panel.png"))
    cc.app.view("top")
    cc.app.wait(300)
    # A second place (Shift-click adds one: a plain click would move the hole): refused, in the spec's words.
    cc.app.mouse("click", 5, 5, widget="command:face")
    cc.app.wait(200)
    click((30, 22, 20), 2500, modifiers="shift")
    check("Shift-click: two places", "2 selected" in (text("command:face") or ""), text("command:face"))
    prob = (text("command:problem") or "") + " " + (text("prompt:text") or "")
    check("two places: reference edges place one hole", "one hole" in prob.lower(), prob)
    if not cc.app.visible_widget("command:remove__facepts_1"):   # (folded out by hand before: it stays so)
        cc.app.mouse("click", 5, 5, widget="command:face:list")
        cc.app.wait(200)
    cc.app.mouse("click", 5, 5, widget="command:remove__facepts_1")
    cc.app.wait(1500)
    check("back to one place: no problem", not (text("command:problem") or "").strip(), text("command:problem"))
    # A plain click: the one place moves there (no problem), its distances measured again from it.
    click((30, 22, 20), 1500)
    r = state().get("hole_refs") or [{}, {}]
    check("a plain click: still one place", "1 selected" in (text("command:face") or ""), text("command:face"))
    check("moved: no problem", not (text("command:problem") or "").strip(), text("command:problem"))
    check("its distances measured again (22, 30)", abs(r[0].get("distance", 0) - 22) < 1e-3 and abs(r[1].get("distance", 0) - 30) < 1e-3, r)
    # Typed back: held at (10, 6) again.
    cc.app.set_widget("command:distance_1", "6 mm")
    cc.app.set_widget("command:distance_2", "10 mm")
    cc.app.wait(1500)
    check("typed back: at (10, 6)", near(state().get("hole_place"), [10, 6, 20], 1e-4), state().get("hole_place"))
    cc.app.key("Return")
    cc.app.wait(1500)
    data = hole_data(d)
    refs = data.get("references", [])
    check("OK: two references, persistent edges", len(refs) == 2 and all(isinstance(x.get("edge"), dict) and "edge" in x["edge"] for x in refs), refs)
    walls = [f for f in d.faces().type("cylinder")]
    c = d.measure(walls[0])["centroid"] if walls else None
    check("the hole cut at (10, 6)", c and abs(c[0] - 10) < 1e-4 and abs(c[1] - 6) < 1e-4, c)
    # Edited: the edges picked again where they are, the distances as they were.
    tl = [t[0] for t in d.timeline()]
    cc.app.mouse("double", 20 + 30 * (len(tl) - 1), 18, widget="timeline")
    cc.app.wait(1000)
    r = state().get("hole_refs") or [{}, {}]
    check("edited: both references back", r[0].get("picked") and r[1].get("picked"), r)
    check("edited: the distances as they were", abs(r[0].get("distance", 0) - 6) < 1e-6 and abs(r[1].get("distance", 0) - 10) < 1e-6, r)
    cc.app.key("Escape")
    cc.app.wait(300)

    # ---- Presets.
    cc.app.command("hole")
    cc.app.wait(400)
    if not state().get("presets_open"):   # (the section remembers being opened)
        cc.app.mouse("click", 5, 5, widget="command:section")
        cc.app.wait(200)
    check("Personal Presets open: its Preset dropdown", state().get("presets_open") is True, state().get("presets_open"))
    check("Personal Presets: Select a preset", (state().get("preset") or "") == "Select a preset", state().get("preset"))
    # Clean slate (another run's).
    while len(state().get("preset_items", [])) > 1:
        cc.app.set_widget("command:preset", state()["preset_items"][1].lstrip("* "))
        cc.app.wait(100)
        cc.app.next_answer("yes")
        cc.app.mouse("click", 5, 5, widget="command:preset_delete")
        cc.app.wait(200)
    cc.app.set_widget("command:hole_type", "Counterbore")
    cc.app.set_widget("command:depth", "14 mm")
    cc.app.wait(200)
    cc.app.next_answer("Deep cbore")
    cc.app.mouse("click", 5, 5, widget="command:preset_new")
    cc.app.wait(300)
    st = state()
    check("Save New: the preset, selected", st.get("preset") == "Deep cbore" and "Deep cbore" in st.get("preset_items", []), st.get("preset_items"))
    check("unchanged: Save disabled", st.get("preset_save") is False, st.get("preset_save"))
    cc.app.set_widget("command:depth", "16 mm")
    cc.app.wait(200)
    st = state()
    check("modified: '* ' before its name, Save enabled", st.get("preset") == "* Deep cbore" and st.get("preset_save") is True, st)
    cc.app.mouse("click", 5, 5, widget="command:preset_save")
    cc.app.wait(200)
    st = state()
    check("saved: plain again", st.get("preset") == "Deep cbore" and st.get("preset_save") is False, st)
    # The form changed by hand, then the preset picked: it's filled again.
    cc.app.set_widget("command:hole_type", "Simple")
    cc.app.set_widget("command:depth", "3 mm")
    cc.app.wait(200)
    cc.app.set_widget("command:preset", "* Deep cbore")
    cc.app.wait(300)
    check("picked: the form filled", (text("command:depth") or "").startswith("16") and text("command:hole_type") == "Counterbore",
          (text("command:depth"), text("command:hole_type")))
    # A name taken (ignoring case) is refused.
    cc.app.next_answer("DEEP CBORE")
    cc.app.mouse("click", 5, 5, widget="command:preset_new")
    cc.app.wait(200)
    check("a name taken: refused", len(state().get("preset_items", [])) == 2, state().get("preset_items"))
    cc.app.next_answer("Shallow")
    cc.app.mouse("click", 5, 5, widget="command:preset_rename")
    cc.app.wait(200)
    check("renamed", state().get("preset") == "Shallow", state().get("preset"))
    cc.app.next_answer("no")
    cc.app.mouse("click", 5, 5, widget="command:preset_delete")
    cc.app.wait(200)
    check("delete asks first: no keeps it", "Shallow" in state().get("preset_items", []), state().get("preset_items"))
    cc.app.key("Escape")
    cc.app.wait(300)
    check("not in the design", "Shallow" not in json.dumps(d._definition()))
    # Kept for the next dialog (the user's profile).
    cc.app.command("hole")
    cc.app.wait(400)
    check("kept for the next hole", "Shallow" in state().get("preset_items", []), state().get("preset_items"))
    cc.app.set_widget("command:preset", "Shallow")
    cc.app.next_answer("yes")
    cc.app.mouse("click", 5, 5, widget="command:preset_delete")
    cc.app.wait(200)
    check("deleted", state().get("preset_items") == ["Select a preset"], state().get("preset_items"))
    cc.app.key("Escape")


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

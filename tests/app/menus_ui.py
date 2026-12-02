"""Every right-click menu, every entry in it: the browser's rows of every kind, the timeline's cells, the document tabs, the Data Panel. Each entry is run on a
model that has one of everything, and what it leaves is looked at: nothing raises, nothing stays open, and what it changed undo takes back. Writes menus_ui.json beside
the shots. CLEANCAD_TEST_MODALS=1 cleancad --no-recover --size 1400x900 --python <this>"""
import json
import os
import tempfile
import time
import traceback

import cleancad as cc

SHOTS = os.environ.get("CLEANCAD_SHOTS") or tempfile.gettempdir()
findings = []
ran = []

# What leaves the design for good or isn't about it, to look at but not run: their own tests cover them.
LOOK_ONLY = {"Close", "Close Others", "Show in Folder", "Show in File Manager", "Save", "Save As...", "Delete..."}


def finding(where, kind, detail=""):
    findings.append({"where": where, "kind": kind, "detail": str(detail)[:400]})
    print("FINDING", where, "|", kind, "|", str(detail)[:200], flush=True)


def model():
    d = cc.Design("Menus")
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), 80, 50)
    s.circle((20, 0), d="12 mm")
    d.extrude("Plate", s, 12)
    d.fillet("Round", d.edges().parallel("Z").max("X"), "3 mm")
    d.plane("Datum", base="XY", offset=40)
    d.axis("Spine", type="edge", edge=d.edges().parallel("X").max("Z").first) if False else None
    q = d.sketch("loose", "Datum")
    q.rect_center((0, 0), 30, 20)
    d.extrude("Lid", q, 4)
    d.folder("sketches", "Kept")
    d.section("Cut", "XZ", offset=0)
    arm = d.component("Arm", transform=(0, 80, 0))
    k = d.sketch("arm_sk", "XY")
    k.rect_center((0, 0), 30, 10)
    d.extrude("ArmBody", k, 5)
    d.activate()
    d.timeline_group("Finish", ["Round", "Datum"])
    cc.app.wait(500)
    assert not d.errors, d.errors
    return d


def state(d):
    try:
        return {"features": [(t[0], t[2]) for t in d.timeline()], "bodies": sorted((b["name"], round(b["volume"], 2)) for b in d.bodies),
                "components": sorted(c["name"] for c in d.components), "folders": len(d.folders), "groups": [(g["name"], g["collapsed"], tuple(g["features"])) for g in d.timeline_groups],
                "occurrences": sorted((o["name"], bool(o.get("grounded"))) for o in d.occurrences), "opacity": sorted((b["name"], b.get("opacity", 1)) for b in d.bodies),
                "rolled": [t[0] for t in d.timeline() if t[2] == "rolled back"],
                "sections": len(d.sections), "params": sorted(d.params)}
    except Exception as e:
        return {"error": repr(e)}


def settle():
    cc.app.modals()
    for _ in range(4):
        ui = cc.app.ui_state()
        if not (ui["feature"] or ui["tool"] or ui["sketch"]):
            break
        if ui["sketch"]:
            cc.app.finish_sketch()
        else:
            cc.app.key("Escape")
        cc.app.wait(40)
    cc.app.wait(60)


def try_entry(d, where, open_menu, entry):
    before = state(d)
    undo_before = d._doc.undo_depth
    cc.app.status("")   # (what the entry says, below)
    t0 = time.perf_counter()
    try:
        cc.app.next_menu(entry)
        open_menu()
        cc.app.wait(150)
        seen = cc.app.menus()
        if not seen:
            finding(where, "no menu came up", entry)
            return
        if not seen[-1]["found"]:
            finding(where, "entry not found the second time", entry)
            return
    except Exception as e:
        finding(where + " > " + entry, "raised", traceback.format_exc()[-300:])
        settle()
        return
    cc.app.wait(200)
    modal = cc.app.modals()
    # An entry that's offered must do something (Create Components from Bodies said this, and did nothing).
    try:
        said = cc.app.widget_text("prompt:text")
    except Exception:
        said = ""
    if "does that yet" in said:
        finding(where + " > " + entry, "offered but does nothing", said)
    settle()
    ms = (time.perf_counter() - t0) * 1000
    if ms > 4000:
        finding(where + " > " + entry, "slow", "%.0f ms" % ms)
    now_doc = cc.app.design()
    if now_doc.name != d.name:
        ran.append({"entry": where + " > " + entry, "left_for": now_doc.name})
        cc.app.close(now_doc, answer="discard")
        cc.app.show(d)
        cc.app.wait(150)
    after = state(d)
    if after != before:
        # It changed something: one undo must take it all back.
        if d._doc.undo_depth <= undo_before:
            finding(where + " > " + entry, "changed the design without an undo step", {k: (before[k], after[k]) for k in before if before.get(k) != after.get(k)})
            return "rebuild"
        d.undo()
        cc.app.wait(300)
        back = state(d)
        if back != before:
            finding(where + " > " + entry, "undo doesn't take it back", {k: (before[k], back[k]) for k in before if before.get(k) != back.get(k)})
            return "rebuild"
        ran.append({"entry": where + " > " + entry, "changed": [k for k in before if before.get(k) != after.get(k)], "modal": modal})
    else:
        ran.append({"entry": where + " > " + entry, "changed": [], "modal": modal})


def sweep_menu(d, where, open_menu):
    """The menu's entries, then each run."""
    cc.app.next_menu("")
    open_menu()
    cc.app.wait(120)
    seen = cc.app.menus()
    if not seen:
        return d, []
    entries = [i["text"] for i in seen[-1]["items"] if i["enabled"]]
    for entry in entries:
        if entry in LOOK_ONLY or entry.startswith("Delete "):
            continue
        print("menu", where, ">", entry, flush=True)
        if try_entry(d, where, open_menu, entry) == "rebuild":
            for x in cc.app.designs():
                cc.app.close(x, answer="discard")
            d = model()
    return d, entries


def browser(d):
    rows = cc.app.rows("browser:tree")
    kinds = {}
    for r in rows:
        k = r["key"].split(":")[0] if r["key"] else r["text"]
        kinds.setdefault(k, r)
    print("browser kinds", sorted(kinds), flush=True)
    offered = {}
    for k, row in sorted(kinds.items()):
        key = row["key"] or row["text"]
        def open_menu(key=key):
            cc.app.mouse("move", 1, 1)
            # (Rows move as things change: found by key each time.)
            if key not in [r["key"] or r["text"] for r in cc.app.rows("browser:tree")]:
                raise RuntimeError("the row %s has gone" % key)
            _native_context("browser:tree", key)
        d, entries = sweep_menu(d, "browser:" + k, open_menu)
        offered["browser:" + k] = entries
    return d, offered


def _native_context(widget, row):
    from cleancad import _native
    _native.app_widget_input(widget, "context", 0.0, 0.0, row, "")


def timeline(d):
    offered = {}
    names = [t[0] for t in d.timeline()]
    # One cell of each type, and a group's, and several selected.
    seen = set()
    for i, (name, kind) in enumerate((t[0], t[1]) for t in d.timeline()):
        if kind in seen:
            continue
        seen.add(kind)

        def open_menu(name=name):
            index = [t[0] for t in cc.app.design().timeline()].index(name)
            _native_context("timeline", None) if False else None
            from cleancad import _native
            cc.app.mouse("click", 20 + 30 * index, 18, widget="timeline")
            _native.app_widget_input("timeline", "context", float(20 + 30 * index), 18.0, "", "")
        d, entries = sweep_menu(d, "timeline:" + kind, open_menu)
        offered["timeline:" + kind] = entries

    def several():
        from cleancad import _native
        cc.app.mouse("click", 20 + 30 * 1, 18, widget="timeline")
        cc.app.mouse("click", 20 + 30 * 2, 18, modifiers="shift", widget="timeline")
        _native.app_widget_input("timeline", "context", float(20 + 30 * 2), 18.0, "", "")
    d, entries = sweep_menu(d, "timeline:several", several)
    offered["timeline:several"] = entries
    return d, offered


def tabs(d):
    offered = {}
    other = cc.Design("Other")
    s = other.sketch("sk", "XY")
    s.circle((0, 0), d="10 mm")
    other.extrude("E", s, 4)
    cc.app.wait(200)
    cc.app.show(d)
    cc.app.wait(150)

    def open_menu():
        from cleancad import _native
        _native.app_widget_input("docTabs", "context", 0.0, 0.0, "Menus", "")
    d, entries = sweep_menu(d, "tab", open_menu)
    offered["tab"] = entries
    if "Close" not in entries or "Close Others" not in entries:
        finding("tab", "missing entries", entries)
    cc.app.close(other, answer="discard")
    return d, offered


def data_panel(d):
    offered = {}
    folder = tempfile.mkdtemp()
    p = cc.Project(folder)
    p.save(d, "Menus")
    os.mkdir(os.path.join(folder, "Sub"))
    cc.app.next_folder(folder)
    cc.app.command("show_data_panel")
    cc.app.wait(150)
    cc.app.mouse("click", 4, 4, widget="project:choose")
    cc.app.wait(150)
    for row in ("Sub", "Menus"):
        def open_menu(row=row):
            from cleancad import _native
            # (Back at the top each time: Open Folder goes in.)
            if not cc.app.widget_text("project:folder").replace("\\", "/").rstrip("/").endswith(os.path.basename(folder)):
                cc.app.mouse("click", 4, 4, widget="project:up")
                cc.app.wait(100)
            _native.app_widget_input("project:list", "context", 0.0, 0.0, row, "")
        d, entries = sweep_menu(d, "data:" + row, open_menu)
        offered["data:" + row] = entries
    # Empty space in the list.
    def empty():
        from cleancad import _native
        _native.app_widget_input("project:list", "context", 5.0, 400.0, "", "")
    d, entries = sweep_menu(d, "data:empty", empty)
    offered["data:empty"] = entries
    cc.app.mouse("click", 4, 4, widget="project:close")
    return d, offered


def main():
    d = model()
    offered = {}
    for part in (browser, timeline, tabs, data_panel):
        try:
            d, got = part(d)
            offered.update(got)
        except Exception:
            finding(part.__name__, "raised", traceback.format_exc()[-500:])
            settle()
        with open(os.path.join(SHOTS, "menus_ui.json"), "w", encoding="utf-8") as f:
            json.dump({"findings": findings, "offered": offered, "ran": ran}, f, indent=1)
    print("menus", len(offered), "entries run", len(ran), flush=True)
    for where, entries in offered.items():
        if not entries:
            finding(where, "an empty menu")


ok = True
try:
    main()
except Exception:
    traceback.print_exc()
    ok = False
print("RESULT", json.dumps({"findings": len(findings), "ran": len(ran), "ok": ok and not findings}), flush=True)
cc.app.quit()

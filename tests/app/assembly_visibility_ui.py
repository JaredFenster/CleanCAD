"""V hides components as components, and bulk body visibility is one bounded display update."""
import json
from pathlib import Path
import tempfile
import time
import traceback

import cleancad as cc

checks, failed, timings = [], [], {}


def check(name, ok, detail=None):
    checks.append(name)
    print("CHECK", name, bool(ok), "" if ok else detail, flush=True)
    if not ok:
        failed.append({"check": name, "detail": detail})


def hide(name):
    start = time.perf_counter()
    cc.app.key("V")
    timings[name] = time.perf_counter() - start


try:
    folder = Path(tempfile.mkdtemp(prefix="assembly_visibility_"))
    part = cc.Design("Many bodies", show=False)
    with part.batch("Fixture", strict=True):
        for i in range(512):
            part.box("Block" + str(i), 3, 3, 2, center=(i % 32 * 6, i // 32 * 6))
    part.save(str(folder / "part.ccd"))
    assembly = cc.Design("Visibility", kind="assembly", show=False)
    first = assembly.insert_design(str(folder / "part.ccd"), grounded=True)
    second = assembly.insert_design(str(folder / "part.ccd"), transform=(220, 0, 0))
    assembly.bodies
    cc.app.show(assembly)
    # Keep each top face wide enough to pick its interior rather than a nearby edge.
    cc.app.view("top", zoom=3)
    cc.app.wait(400)
    point = cc.app.project((180, 60, 2))
    cc.app.mouse("click", *point)
    selection = cc.app.selection()
    objects = [s["body"] + "@" + s["occurrence"] for s in selection]
    check("one click selects the 512-body component", len(objects) == 512
          and (cc.app.ui_state()["part_pick"] or {}).get("key") == "occurrence:" + first,
          {"count": len(objects), "first": selection[:1]})
    depth = assembly._doc.undo_depth
    builds = assembly.build_stats()["features_built"]
    cc.app.mouse("move", 2, 2)
    hide("selected_component")
    check("selection V hides the occurrence", not cc.app.visible("occurrence:" + first))
    check("the other occurrence stays visible", cc.app.visible("occurrence:" + second))
    check("hidden selection is cleared", not cc.app.selection() and not cc.app.ui_state()["part_picks"])
    cc.app.show("occurrence:" + first)
    check("showing the occurrence restores its bodies", cc.app.visible("body:" + objects[0])
          and cc.app.visible("body:" + objects[-1]))

    # Materialized child rows must behave exactly as collapsed/lazy ones do.
    cc.app.expand_row("browser:tree", "occurrence:" + first)
    cc.app.hide("body:" + objects[0])
    cc.app.mouse("move", *point)
    hide("hovered_component")
    check("hover V hides the occurrence", not cc.app.visible("occurrence:" + first))
    cc.app.show("occurrence:" + first)
    check("showing a component preserves per-body visibility", not cc.app.visible("body:" + objects[0])
          and cc.app.visible("body:" + objects[-1]))
    cc.app.key("Shift+V")

    cc.app.mouse("double", *point)
    explicit = cc.app.selection()
    check("double-click explicitly selects one body", len(explicit) == 1 and cc.app.ui_state()["part_pick"] is None, explicit)
    hide("explicit_body")
    check("explicit body V keeps its component visible", cc.app.visible("occurrence:" + first)
          and not cc.app.visible("body:" + explicit[0]["body"] + "@" + first))
    cc.app.key("Shift+V")

    # Deliberately select bodies, with no semantic component pick.
    cc.app.select(selection)
    cc.app.mouse("move", 2, 2)
    hide("512_individual_bodies")
    check("bulk V changes body visibility only", cc.app.visible("occurrence:" + first)
          and not cc.app.visible("body:" + objects[0]) and not cc.app.visible("body:" + objects[-1]))
    cc.app.key("Shift+V")
    check("Show All restores body and component visibility", cc.app.visible("body:" + objects[0])
          and cc.app.visible("body:" + objects[-1]) and cc.app.visible("occurrence:" + first))
    check("visibility never rebuilds geometry or creates undo steps", assembly._doc.undo_depth == depth
          and assembly.build_stats()["features_built"] == builds)
    check("component and bulk visibility finish within 500 ms", max(timings.values()) < .5, timings)
    print("TIMES", json.dumps(timings), flush=True)
except Exception:
    failed.append({"check": "exception", "detail": traceback.format_exc()})
    traceback.print_exc()

print("RESULT", json.dumps({"ok": not failed, "checks": len(checks), "failed": failed}), flush=True)
cc.app.quit()

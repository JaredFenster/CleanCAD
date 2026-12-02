"""Every keyboard shortcut: no two commands share one where both could run (Qt runs neither then), and each key, pressed in the
view, runs its own command, in the model and in a sketch. CLEANCAD_TEST_MODALS=1 cleancad --no-recover --size 1400x900 --python <this>"""
import json
import os
import tempfile
import traceback
from collections import defaultdict

import cleancad as cc

SHOTS = os.environ.get("CLEANCAD_SHOTS") or tempfile.gettempdir()
findings = []
# Keys that leave the app or the design, or wait on a file dialog: looked at, not pressed.
SKIP = {"quit", "exit", "close_design", "new_design", "new_assembly", "open", "save", "save_as", "export", "import", "print", "next_design", "previous_design"}


def finding(where, kind, detail=""):
    findings.append({"where": where, "kind": kind, "detail": str(detail)[:300]})
    print("FINDING", where, "|", kind, "|", str(detail)[:200], flush=True)


def settle():
    cc.app.modals()
    for _ in range(5):
        ui = cc.app.ui_state()
        if not (ui["feature"] or ui["tool"] or ui["panels"]):
            break
        cc.app.key("Escape")
        cc.app.wait(40)
    cc.app.wait(40)


def conflicts(specs):
    model, sketch = defaultdict(list), defaultdict(list)
    for s in specs:
        for k in s.get("shortcuts", []):
            (sketch if s["sketch"] else model)[k.lower()].append(s["id"])
        if s.get("shortcut_holders", 1) > 1:
            finding(s["id"], "its key is on %d actions of that name" % s["shortcut_holders"], s["shortcuts"])
    for where, table in (("model", model), ("sketch", sketch)):
        for k, ids in table.items():
            if len(set(ids)) > 1:
                finding(where + " " + k, "one key, several commands", ids)
    return model, sketch


def press_all(d, specs, sketch_mode):
    pressed = 0
    for s in specs:
        keys = s.get("shortcuts", [])
        if not keys or s["id"] in SKIP or s["pending"] or s["sketch"] != sketch_mode:
            continue
        for k in keys:
            if k.lower() in ("esc", "escape", "del", "delete", "backspace"):
                continue
            cc.app.triggered()
            try:
                cc.app.key(k)
            except Exception as e:
                finding(s["id"], "pressing %s raised" % k, e)
                continue
            cc.app.wait(60)
            ran = cc.app.triggered()
            pressed += 1
            if s["id"] not in ran:
                finding(("sketch " if sketch_mode else "") + s["id"], "%s didn't run it" % k, ran)
            now = cc.app.design()
            if now.name != d.name:
                cc.app.close(now, answer="discard")
                cc.app.show(d)
            if sketch_mode:
                # Back to an idle sketch, still in it.
                for _ in range(3):
                    if not cc.app.ui_state()["tool"] and not cc.app.ui_state()["feature"]:
                        break
                    cc.app.key("Escape")
                if not cc.app.ui_state()["sketch"]:
                    cc.app.edit_sketch("base")
            else:
                settle()
                if cc.app.ui_state()["sketch"]:
                    cc.app.finish_sketch()
            if d._doc.can_undo and d._doc.undo_depth > depth0[0]:
                while d._doc.undo_depth > depth0[0]:
                    d.undo()
    return pressed


depth0 = [0]


def main():
    d = cc.Design("Keys")
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), 60, 40)
    d.extrude("Plate", s, 8)
    cc.app.wait(300)
    depth0[0] = d._doc.undo_depth
    specs = cc.app.command_specs()
    conflicts(specs)
    n = press_all(d, specs, False)
    cc.app.edit_sketch(s)
    cc.app.wait(200)
    n += press_all(d, specs, True)
    cc.app.finish_sketch()
    with open(os.path.join(SHOTS, "shortcuts_ui.json"), "w", encoding="utf-8") as f:
        json.dump({"findings": findings, "keys": {x["id"]: x["shortcuts"] for x in specs if x.get("shortcuts")}}, f, indent=1)
    print("pressed", n, flush=True)
    return n


ok = True
try:
    n = main()
except Exception:
    traceback.print_exc()
    ok = False
    n = 0
print("RESULT", json.dumps({"findings": len(findings), "pressed": n, "ok": ok and not findings}), flush=True)
cc.app.quit()

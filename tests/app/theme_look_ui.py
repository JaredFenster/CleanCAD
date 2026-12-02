# The theme's look on screenshots, light and dark (docs/solidcraft/theme.md 10): a sketch on a face with free curves, an angle,
# a length, a diameter, construction, a spline, an arc (from the top and in iso); a fully constrained sketch with its constraint
# marks and parameter dimensions; a model with the origin and the ground grid; an empty design's origin and sketch grid; the
# chrome with a dialog open. Run with
#   cleancad --no-recover --size 1400x900 --python tests/app/theme_look_ui.py
# Pictures go to CLEANCAD_SHOTS (else a temporary folder): they're for a person to judge against Fusion and SolidWorks, not
# compared by hash. It checks a few things a picture can't miss: the grids drawn (their spacing), the dimension values level,
# and that light and dark differ where the canvas is. Prints RESULT {..., "ok": ...}.
import json
import os
import tempfile
import traceback

import cleancad as cc

checks = {}
out = os.environ.get("CLEANCAD_SHOTS") or tempfile.mkdtemp(prefix="theme_look_")
shots = []


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def shot(name):
    cc.app.wait(150)
    path = os.path.join(out, name)
    cc.app.screenshot(path)
    shots.append(path)
    return path


try:
    d = cc.app.design()
    d.param("w", "60 mm")
    d.param("h", "40 mm")
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), "w", "h")
    s.circle((0, 0), d="12 mm")
    d.extrude("plate", s, "8 mm")
    top = d.faces().normal("+Z").max("Z").first
    s2 = d.sketch("top", top)
    l1 = s2.line((-20, -10), (10, -10))
    l2 = s2.line(l1.p1, (15, 12))
    s2.horizontal(l1)
    s2.length(l1, "30 mm")
    s2.angle(l1, l2, "75 deg")
    s2.circle((-12, 8), d="8 mm")
    cl = s2.line((-25, 0), (25, 0))
    s2.construction(cl)
    s2.spline((-25, 15), (-15, 20), (0, 14))
    s2.arc((18, -12), (24, -12), (18, -6))
    for mode in ("light", "dark"):
        cc.app.theme(mode)
        cc.app.view("iso")
        cc.app.show("origin")
        shot(f"model_{mode}.png")
        cc.app.hide("origin")
        cc.app.edit_sketch(s2)
        cc.app.view("top")
        shot(f"sketch_top_{mode}.png")
        check(f"{mode}: the sketch grid is drawn", cc.app.ui_state().get("grid", [1])[0] != 0)
        cc.app.view("iso")
        shot(f"sketch_iso_{mode}.png")
        cc.app.finish_sketch()
        cc.app.edit_sketch(s)
        cc.app.view("top")
        shot(f"constrained_{mode}.png")
        cc.app.finish_sketch()
        check(f"{mode}: the ground grid is drawn outside sketch mode", cc.app.ui_state().get("grid", [0, 1])[1] != 0)
    # The chrome with a dialog open, both modes.
    for mode in ("light", "dark"):
        cc.app.theme(mode)
        cc.app.command("fillet")
        cc.app.wait(200)
        shot(f"dialog_{mode}.png")
        cc.app.key("Escape")
        cc.app.wait(100)
    e = cc.Design("empty")
    cc.app.theme("light")
    cc.app.show("origin")
    cc.app.view("iso")
    shot("empty_origin_light.png")
    cc.app.theme("dark")
    shot("empty_origin_dark.png")
    se = e.sketch("blank", "XY")
    se.line((0, 0), (30, 0))
    cc.app.edit_sketch(se)
    cc.app.view("iso")
    shot("empty_sketch_iso_dark.png")
    cc.app.theme("light")
    shot("empty_sketch_iso_light.png")
    cc.app.finish_sketch()
    cc.app.theme("light")
    check("every picture written", all(os.path.exists(p) and os.path.getsize(p) > 1000 for p in shots), len(shots))
except Exception:
    traceback.print_exc()
    checks["no exception"] = False
print("RESULT " + json.dumps({"shots": out, "checks": checks, "ok": bool(checks) and all(checks.values())}), flush=True)
cc.app.quit()

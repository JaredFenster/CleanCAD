"""A section's cut faces in each body's own colour (SolidWorks'): a red body's cut red, a blue one's blue; a body with no
colour of its own, the cut picked out in orange.

    cleancad --no-recover --size 1400x900 --python tests/app/section_colors_ui.py

Prints RESULT {..., "ok": true|false}."""
import json, os, tempfile, traceback

import cleancad as cc

out = {}
checks = {}
SHOTS = os.environ.get("CLEANCAD_SHOTS", tempfile.gettempdir())

try:
    d = cc.Design("cut colours")
    for name, x0 in (("Red", -32), ("Blue", -8), ("Plain", 16)):
        s = d.sketch("s" + name, "XY")
        s.rect((x0, -10), (x0 + 16, 10))
        d.extrude(name, s, 12, op="new")
    ids = [b["id"] for b in d.bodies]
    d.appearance(ids[0], "#c42a22")
    d.appearance(ids[1], "#2a52c4")
    d.section("S1", "XZ")
    best = None
    for view in ("front", "back"):
        cc.app.view(view)
        cc.app.fit()
        cc.app.wait(400)
        path = os.path.join(SHOTS, "section_colors_%s.png" % view)
        cc.app.screenshot(path)
        w, h = cc.app.view_size()
        px = []
        for x in (-24, 0, 24):
            u, v = cc.app.project((x, 0, 6))
            px.append(cc.app.image_pixel(path, u / w, v / h))
        out[view] = px
        red, blue, plain = px
        # The view that sees the cut: the plain body's cut orange there (from the other side its own grey faces show).
        if plain[0] > plain[1] > plain[2] and plain[0] > 150 and plain[1] > 1.3 * plain[2]:
            best = (view, red, blue, plain)
    out["best"] = best
except Exception:
    out["error"] = traceback.format_exc()

print("OUT", json.dumps(out, default=str))
checks["no error"] = "error" not in out
checks["a body with no colour of its own: its cut orange"] = out.get("best") is not None
_, red, blue, _ = out["best"] if out.get("best") else (0, (0, 0, 0), (0, 0, 0), 0)
checks["the red body's cut red, the blue one's blue"] = red[0] > 1.5 * max(red[1], red[2]) and blue[2] > 1.3 * max(blue[0], blue[1])
for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT", json.dumps({"checks": checks, "ok": all(checks.values())}))
cc.app.quit()

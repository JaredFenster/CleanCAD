"""Sketch Text, as clicked: placed, typed, OK; and the sketch finished with its dialog open: a text placed and typed is
added (it was lost, and the dialog stayed open over the view with no sketch behind it), an empty one just closes. The
font starts as Arial (else the app's own), not the first in the list.

    cleancad --no-recover --size 1400x900 --python tests/app/sketch_text_ui.py

Prints RESULT {..., "ok": true|false}."""
import json

import cleancad as cc

checks = {}


def place(u, v):
    x, y = cc.app.project((u, v, 0))
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(200)


try:
    d = cc.Design("text")
    s = d.sketch("s", "XY")
    s.point((60, 40))
    s.point((-60, -40))
    cc.app.edit_sketch(s)
    cc.app.command("snap_to_grid")
    cc.app.sketch_tool("text")
    cc.app.wait(200)
    font = cc.app.widget_text("command:font")
    checks["the font starts as Arial or the app's own, not the list's first (%s)" % font] = font not in ("Agency FB", "cmex10")
    checks["the status says what to do"] = "text goes" in cc.app.widget_text("prompt:text")
    place(-30, 10)
    cc.app.set_widget("command:text", "SERVO")
    cc.app.set_widget("command:height", "12")
    cc.app.mouse("click", 5, 5, widget="command:ok")
    cc.app.wait(300)
    checks["OK adds it"] = [t["text"] for t in s.texts] == ["SERVO"]
    box = s.texts[0].get("box_points") or []
    construction = [c for c in s.curves if c["type"] == "line" and c.get("construction")]
    checks["with its construction box: four corners, four lines"] = len(box) == 4 and len(construction) == 4
    ys = [s.points[p][1] for p in box] if box else [0]
    checks["the box as tall as the letters (12 mm text)"] = 6 < max(ys) - min(ys) < 14
    # Placed and typed, then Finish Sketch: added, and the dialog gone with the sketch.
    cc.app.sketch_tool("text")
    cc.app.wait(200)
    place(-30, -20)
    cc.app.set_widget("command:text", "LEFT")
    cc.app.finish_sketch()
    cc.app.wait(300)
    checks["finished with a text placed and typed: added"] = sorted(t["text"] for t in s.texts) == ["LEFT", "SERVO"]
    # Its letters still drawn with the sketch finished (they showed only while it was edited).
    import os, tempfile
    shot = os.path.join(os.environ.get("CLEANCAD_SHOTS", tempfile.gettempdir()), "sketch_text_after.png")
    cc.app.screenshot(shot)
    w, h = cc.app.view_size()
    tx = [t for t in s.texts if t["text"] == "SERVO"][0]
    u0, v0, u1, v1 = tx["box"]
    ax, ay = 0.0, 0.0   # (the listing's box is in the sketch's own coordinates)
    dark = 0
    for i in range(40):
        for j in range(12):
            x, y = cc.app.project((ax + u0 + (u1 - u0) * i / 39, ay + v0 + (v1 - v0) * j / 11, 0))
            r, g, b = cc.app.image_pixel(shot, x / w, y / h)[:3]
            dark += (r + g + b) < 360
    checks["its letters drawn after the sketch is finished (%d dark pixels)" % dark] = dark > 15
    checks["the dialog closes with the sketch"] = not cc.app.visible_widget("command:text") and cc.app.ui_state()["panels"] in ([], [""]) and not cc.app.visible_widget("command:ok")
    # Opened and left empty: nothing added, closed.
    cc.app.edit_sketch(s)
    cc.app.sketch_tool("text")
    cc.app.wait(200)
    cc.app.finish_sketch()
    cc.app.wait(300)
    checks["an empty one: nothing added, closed"] = len(s.texts) == 2 and not cc.app.visible_widget("command:text")
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT", json.dumps({"checks": checks, "ok": all(checks.values())}))
cc.app.quit()

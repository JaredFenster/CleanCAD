"""Create Sketch on an exposed body's face, then draw in that face's coordinate system.
Visible datum planes take priority during plane picking; click outside their positive-quadrant squares here.
"""
import json
import traceback

import cleancad as cc

failed = []
try:
    d = cc.Design("FaceSketch")
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), 60, 40)   # (the origin inside the box: its planes stand out of the top)
    d.extrude("E", s, 10)
    cc.app.view("iso"); cc.app.fit(); cc.app.wait(300)
    cc.app.command("create_sketch"); cc.app.wait(200)
    x, y = cc.app.project((-20, -12, 10))
    cc.app.mouse("move", x, y); cc.app.mouse("click", x, y); cc.app.wait(600)
    cc.app.key("R")
    for p in ((-20, -12, 10), (10, 12, 10)):
        x, y = cc.app.project(p)
        cc.app.mouse("move", x, y); cc.app.mouse("click", x, y); cc.app.wait(100)
    cc.app.key("Escape")
    cc.app.finish_sketch(); cc.app.wait(300)
    made = [f for f in json.loads(d._doc.definition_json())["features"] if f["type"] == "sketch"][-1]
    plane = made["data"].get("plane")
    if not isinstance(plane, dict):
        failed.append({"check": "on the face", "plane": plane})
    if len(made["data"].get("curves", [])) != 4:
        failed.append({"check": "the rectangle on it", "curves": len(made["data"].get("curves", []))})
    prof = [b for b in d.sketches if b["name"] == made["name"]] if hasattr(d, "sketches") else []
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
print("RESULT", json.dumps({"checks": 2, "failed": failed, "ok": not failed}))
cc.app.quit()

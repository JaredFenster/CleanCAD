"""Extrude with a sketch's line selected first (in the model, not sketch mode): that sketch's profile is extruded. Before, the
line went into the folded Advanced "Direction of Extrusion" (the only field that takes a line): the extrusion pointed along
the sketch, no profile was taken, no arrow came up, and it couldn't be built.
"""
import json
import traceback

import cleancad as cc

failed = []
try:
    d = cc.Design("Preselect")
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), 40, 20)
    cc.app.view("iso"); cc.app.fit(); cc.app.wait(300)
    x, y = cc.app.project((0, 10, 0))
    cc.app.mouse("move", x, y); cc.app.mouse("click", x, y); cc.app.wait(200)
    if not any(i.get("curve") for i in cc.app.selection()):
        failed.append({"check": "the line selected", "sel": cc.app.selection()})
    cc.app.command("extrude"); cc.app.wait(800)
    if not cc.app.visible_widget("command:value_box"):
        failed.append({"check": "the arrow's value box"})
    cc.app.key("Return"); cc.app.wait(800)
    ex = [f for f in json.loads(d._doc.definition_json())["features"] if f["type"] == "extrude"]
    if not ex or "along" in ex[0]["data"]:
        failed.append({"check": "extruded, not along the line", "data": ex[0]["data"] if ex else None})
    if not d.bodies or abs(d.bodies[0]["volume"] - 40 * 20 * 10) > 1:
        failed.append({"check": "the profile's body", "bodies": d.bodies})
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
print("RESULT", json.dumps({"checks": 4, "failed": failed, "ok": not failed}, default=str))
cc.app.quit()

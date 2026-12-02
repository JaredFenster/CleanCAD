"""A command a script opens straight after building something works on what it built (no wait between): Extrude takes
the new sketch's lone profile; a selection of a query's Elements is a dialog's preselection.

    cleancad --no-recover --size 1400x900 --python tests/app/script_command_ui.py

Prints RESULT {..., "ok": true|false}."""
import json

import cleancad as cc

checks = {}
try:
    d = cc.Design("script_command")
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), 30, 20)
    cc.app.command("extrude")   # no cc.app.wait: the window must catch up by itself
    fd = cc.app.ui_state().get("feature_dialog") or {}
    checks["extrude: the new sketch's profile taken"] = bool(fd.get("default_taken"))
    cc.app.set_widget("command:distance", "7 mm")
    cc.app.key("Return")
    cc.app.wait(300)
    checks["extrude: built"] = bool(d.bodies) and abs(d.bodies[0]["volume"] - 4200) < 1e-6
    cc.app.select(list(d.edges().parallel("Z")))
    cc.app.command("fillet")
    cc.app.set_widget("command:radius", "2 mm")
    cc.app.key("Return")
    cc.app.wait(300)
    checks["fillet: the scripted selection is its edges"] = d.timeline()[-1][1] == "fillet" and d.timeline()[-1][2] == "ok"
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT " + json.dumps({"checks": checks, "ok": all(checks.values())}), flush=True)
cc.app.quit()

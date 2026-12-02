"""While an agent's entry runs (this file is one: --python runs on the script thread), the ribbon is veiled once it's been
0.4 s: a padlock and why the modelling tools don't answer the user, what does meanwhile. Shots light and dark.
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
    print("CHECK", name, "ok" if ok else "FAILED", "" if ok or detail is None else ascii(detail)[:600], flush=True)


try:
    for theme in ("light", "dark"):
        cc.app.theme(theme)
        d = cc.Design("Veil " + theme)
        s = d.sketch("s", "XY")
        s.rect((0, 0), (40, 20))
        d.extrude("E", s, 10)
        cc.app.view("home")
        cc.app.wait(700)
        st = cc.app.ui_state()["script_busy"]
        check(theme + ": an entry runs: busy, veiled", st["entry"] and st["veil"], st)
        check(theme + ": the veil is shown over the ribbon", cc.app.visible_widget("busy:veil"))
        cc.app.grab_widget("busy:veil", os.path.join(SHOTS, "busy_veil_%s.png" % theme))
        # The script's own clicks on the ribbon still go through it.
        cc.app.command("extrude")
        cc.app.wait(300)
        check(theme + ": a script's command still runs", (cc.app.ui_state().get("feature_dialog") or {}).get("title") is not None,
              cc.app.ui_state().get("feature_dialog"))
        cc.app.key("Escape")
        cc.app.wait(200)
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

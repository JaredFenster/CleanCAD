"""Actual updater controls with a private worker; never installs over the test executable."""
import json
import os
from pathlib import Path
import sys
import time
import traceback

import cleancad as cc

checks = {}
folder = Path(os.environ["CLEANCAD_SHOTS"])
control = folder / "update-scenario.json"
fake = folder / "update-worker.py"
fake.write_text(r'''
import json, os, sys, time
from pathlib import Path
r = json.loads(Path(sys.argv[2]).read_text())
scenario = json.loads(Path(sys.argv[1]).read_text())['scenario']
status = Path(r['status'])
def send(state, message):
    obj = dict(state=state, message=message, updated=time.time(), job=r['job'], operation=r['operation'], revision='a'*40,
               staged=str(status.parent / 'versions/prepared'), installed_hash='b'*64, log=str(status.parent / 'test.log'))
    temp = status.with_suffix('.writing')
    temp.write_text(json.dumps(obj))
    os.replace(temp, status)
if r['operation'] == 'check':
    time.sleep(.2)
    send('error' if scenario == 'offline' else 'pending' if scenario == 'pending' else 'available',
         'Could not reach GitHub. Check your connection and retry.' if scenario == 'offline' else 'A new CleanCAD update is available.')
elif r['operation'] == 'prepare':
    send('downloading', 'Downloading update…')
    time.sleep(.7)
    send('building', 'Building in the background…')
    time.sleep(1.1)
    send('error' if scenario == 'build-failure' else 'ready',
         'The build failed; your installed version is unchanged.' if scenario == 'build-failure' else 'Update ready. Restart CleanCAD when you are ready.')
else:
    send('error', 'Test must not install or restart the real executable')
''', encoding="utf-8")
python = Path(sys.base_prefix) / ("python.exe" if os.name == "nt" else "bin/python3.12")
os.environ["CLEANCAD_TEST_UPDATE_WORKER"] = json.dumps([str(python), str(fake), str(control)])


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def wait_state(wanted, timeout=12):
    start = time.monotonic()
    while time.monotonic() - start < timeout:
        state = cc.app.ui_state()["app_update"]
        if state["state"] in wanted:
            return state
        cc.app.wait(50)
    raise AssertionError((wanted, state))


def native_click(widget):
    cc.app.post_input([dict(at=25, kind="move", widget=widget, window=True),
                       dict(at=50, kind="press", widget=widget, window=True),
                       dict(at=75, kind="release", widget=widget, window=True)])
    cc.app.wait(150)


try:
    d = cc.Design("Work during update")
    d.param("width", 10)
    check("updates do not contact the network on isolated test startup", cc.app.ui_state()["app_update"]["state"] == "idle")
    control.write_text(json.dumps({"scenario": "offline"}))
    cc.app.command("check_for_updates")
    failed = wait_state({"error"})
    check("offline check has a clear retry message", "connection" in failed["message"].lower(), failed)
    check("offline failure keeps model editable", d.params["width"] == 10)
    control.write_text(json.dumps({"scenario": "pending"}))
    cc.app.mouse("click", 10, 10, widget="updater:check")
    pending = wait_state({"pending"})
    check("unpublished build shows a notice without starting a compiler", pending["visible"] and not pending.get("staged", "").endswith("source"))
    check("pending release offers check again and explicit developer fallback", cc.app.visible_widget("updater:source") and cc.app.visible_widget("updater:check"))
    check("pending release cannot download or restart", not cc.app.visible_widget("updater:download") and not cc.app.visible_widget("updater:restart"))
    control.write_text(json.dumps({"scenario": "build-failure"}))
    cc.app.mouse("click", 10, 10, widget="updater:check")
    available = wait_state({"available"})
    check("new GitHub version shows a top-right notice", available["visible"] and cc.app.visible_widget("app:update"), available)
    cc.app.key("Escape", widget="updater:dialog")
    cc.app.wait(100)
    native_click("app:update")
    check("native badge click opens updates on an agent-protected tab", cc.app.visible_widget("updater:download"), cc.app.ui_state()['script_busy'])
    native_click("updater:download")
    preparing = wait_state({"building"})
    check("build progress is visible", cc.app.visible_widget("updater:progress") and preparing["visible"])
    d.set(width=12)
    check("agent can continue editing during preparation", d.params["width"] == 12)
    failed = wait_state({"error"})
    check("failed build never offers restart", not cc.app.visible_widget("updater:restart") and "unchanged" in failed["message"])
    control.write_text(json.dumps({"scenario": "success"}))
    native_click("updater:download")
    ready = wait_state({"ready"})
    check("successful preparation offers restart", cc.app.visible_widget("updater:restart") and ready["visible"])
    check("download button is replaced after preparation", not cc.app.visible_widget("updater:download"))
    cc.app.grab_panel('updater:dialog', folder / 'update-ready.png')
    native_click("updater:restart")
    cc.app.wait(700)
    check("restart is refused while an agent entry runs", cc.app.ui_state()["app_update"]["state"] == "ready" and
          "agent" in cc.app.widget_text("updater:message").lower(), cc.app.widget_text("updater:message"))
    check("refused restart preserves the document", d.params["width"] == 12 and cc.app.ui_state()["document"]["name"] == d.name)
    cc.app.mouse("click", 8, 8, widget="updater:automatic")
    check("automatic checks can be disabled", not cc.app.ui_state()['app_update']['automatic'])
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False
finally:
    print("RESULT " + json.dumps(dict(checks=len(checks), failed=[name for name, ok in checks.items() if not ok], ok=all(checks.values()))), flush=True)
    cc.app.quit()

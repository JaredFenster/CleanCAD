# What comes back after a restart (findings 17, 28: the same eight old tabs came back every start, designs closed with
# "discard" among them). Three apps in turn on one state folder of their own, each running this file (CC_RESTART_PHASE):
#   1. a design saved to a file (and the same file opened a second time, then closed with discard), a design closed with
#      discard, a design left unsaved; then the app ends without closing anything (os._exit), as a killed REPL's app does;
#   2. back: the saved tab once and the unsaved entry in Recovery Manager, not the discarded one;
#      the unsaved recovery is deleted and the app quits as a user closes it;
#   3. back: the saved one only (the session's), once.
#   QT_QPA_PLATFORM=offscreen cleancad --no-recover --size 1400x900 --python tests/app/restart_tabs_ui.py
# Prints RESULT {..., "ok": ...}.
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import traceback

import cleancad as cc

checks = {}
PHASE = os.environ.get("CC_RESTART_PHASE", "")


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def names():
    return [x.name for x in cc.app.designs()]


def journals():
    folder = os.path.join(os.environ["CLEANCAD_STATE_DIR"], "recovery")
    return sorted(f for f in os.listdir(folder) if f.endswith(".journal")) if os.path.isdir(folder) else []


def settle(wanted, seconds=60):
    """Wait for restored tabs and the recovery scan, without opening recovery entries."""
    t0 = time.time()
    while time.time() - t0 < seconds:
        state = cc.app.ui_state().get('recovery', {})
        if all(n in names() for n in wanted) and state.get('scanned') and not state['busy']:
            break
        cc.app.wait(200)
    cc.app.wait(1500)   # (anything else it was going to bring)


def phase1():
    folder = os.environ["CC_RESTART_FILES"]
    saved = cc.Design("Saved")
    s = saved.sketch("s", "XY")
    s.rect((0, 0), (20, 10))
    saved.extrude("E", s, 5)
    saved.bodies
    path = os.path.join(folder, "Saved.ccd")
    saved.save(path)
    again = cc.open(path)   # (the same file, a second tab: the same uuid)
    cc.app.wait(300)
    check("two tabs of the saved file", names().count("Saved") == 2, names())
    check("each with a journal of its own", len(journals()) >= 2 and saved._doc is not again._doc, journals())
    check("the second closed with discard", cc.app.close(again, answer="discard"), names())
    gone = cc.Design("Discarded")
    s = gone.sketch("s", "XY")
    s.circle((0, 0), d="10 mm")
    gone.extrude("E", s, 3)
    gone.bodies
    check("the discarded one closed", cc.app.close(gone, answer="discard"), names())
    kept = cc.Design("Kept")
    s = kept.sketch("s", "XY")
    s.rect((0, 0), (5, 5))
    kept.extrude("E", s, 2)
    kept.bodies
    cc.app.wait(300)
    check("open at the end: Saved, Kept", sorted(n for n in names() if n != "Untitled") == ["Kept", "Saved"], names())


def phase2():
    settle(["Saved"])
    n = names()
    recovery = cc.app.ui_state()['recovery']
    check("the unsaved one is offered separately", "Kept" not in n and [e['name'] for e in recovery['entries']] == ['Kept'], recovery)
    check("the discarded one didn't", "Discarded" not in n, n)
    check("the saved one came back once", n.count("Saved") == 1, n)
    for x in cc.app.designs():
        if x.name == "Saved":
            check("the saved one unmodified (nothing unsaved in its journal)", not x._doc.modified)
    cc.app.click_row('recovery:list', 'Kept')
    cc.app.next_answer('yes')
    cc.app.mouse('click', 10, 10, widget='recovery:delete')
    settle(['Saved'])
    check('explicitly deleted the unsaved recovery', not cc.app.ui_state()['recovery']['entries'])


def phase3():
    settle(["Saved"], seconds=20)
    n = names()
    check("the saved one back (the session's), once", n.count("Saved") == 1, n)
    check("the one closed with discard didn't come back", "Kept" not in n, n)
    check("nor the one discarded before", "Discarded" not in n, n)
    check("no stale or resolved recovery is offered", not cc.app.ui_state()['recovery']['entries'], (journals(), n))


def parent():
    exe = os.environ.get("CLEANCAD_TEST_BINARY")
    if not exe:
        if os.name == "nt":
            import ctypes
            path = ctypes.create_unicode_buffer(32768)
            assert ctypes.windll.kernel32.GetModuleFileNameW(None, path, len(path))
            exe = path.value
        else:
            exe = os.readlink("/proc/self/exe")
    state = tempfile.mkdtemp(prefix="cc_restart_")
    files = tempfile.mkdtemp(prefix="cc_restart_files_")
    for phase in ("1", "2", "3"):
        env = dict(os.environ, CC_RESTART_PHASE=phase, CLEANCAD_STATE_DIR=state, CC_RESTART_FILES=files)
        run = subprocess.run([exe, "--no-bridge-server", "--api", "d3d11" if os.name == "nt" else "opengl",
                              "--size", "1400x900", "--python", os.path.abspath(__file__)], env=env,
                             capture_output=True, text=True, timeout=240,
                             creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
        for line in run.stdout.splitlines():
            if line.startswith("CHECK"):
                print("  phase", phase, line, flush=True)
        result = [line for line in run.stdout.splitlines() if line.startswith("RESULT ")]
        if not result:
            print(run.stdout[-3000:], run.stderr[-3000:], flush=True)
        child = json.loads(result[-1][7:]) if result else {"ok": False, "failed": ["no result"]}
        check("phase %s" % phase, child.get("ok"), child)
    shutil.rmtree(state, ignore_errors=True)
    shutil.rmtree(files, ignore_errors=True)


try:
    {"1": phase1, "2": phase2, "3": phase3}.get(PHASE, parent)()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
sys.stdout.flush()
if PHASE == "1":
    os._exit(0)   # (as a killed app: nothing closed, the journals stay)
cc.app.quit()

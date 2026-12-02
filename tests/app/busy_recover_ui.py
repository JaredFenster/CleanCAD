# The Recovery Manager saves a journal in the background while the window remains responsive.
# This run makes a design (its journal written as it goes), then starts a second app on the same state folder, as after a
# crash, with every feature slow to build (CLEANCAD_TEST_BUILD_DELAY_MS), runs this file there too (CC_RECOVER_CHILD=1),
# and reads its result; then it ends without closing anything (os._exit), as a crash would.
#   QT_QPA_PLATFORM=offscreen cleancad --no-recover --size 1400x900 --python tests/app/busy_recover_ui.py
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
NAME = "busy recover"
FEATURES = ["s1", "E1", "s2", "E2", "s3", "E3"]


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def parent():
    d = cc.Design(NAME)
    for k in range(3):
        s = d.sketch("s%d" % (k + 1), "XY")
        s.rect((k * 30, 0), (k * 30 + 20, 20))
        d.extrude("E%d" % (k + 1), s, "%d mm" % (5 + k))
    check("the design built", [r[0] for r in d.timeline()] == FEATURES and not d.errors, d.timeline())
    exe = os.environ.get("CLEANCAD_TEST_BINARY")
    if not exe:
        if os.name == "nt":
            import ctypes
            path = ctypes.create_unicode_buffer(32768)
            assert ctypes.windll.kernel32.GetModuleFileNameW(None, path, len(path))
            exe = path.value
        else:
            exe = os.readlink("/proc/self/exe")
    # The second app gets a state folder of its own holding only this design's journal: the one this app shares may hold
    # any number of journals other runs left (tests run with --no-recover, so nothing ever takes them), and it would recover
    # them all first.
    here = os.environ.get("CLEANCAD_STATE_DIR") or os.path.expanduser("~/.local/state/cleancad")
    journal = os.path.join(here, "recovery", d._definition()["uuid"] + ".journal")
    state = tempfile.mkdtemp(prefix="cc_recover_")
    os.makedirs(os.path.join(state, "recovery"))
    # Simulate a dead app in the copied fixture without misrepresenting this still-running parent's ownership.
    with open(journal, encoding='utf-8') as stream:
        lines = stream.readlines()
    header = json.loads(lines[0])
    header['process'] = 0
    lines[0] = json.dumps(header) + '\n'
    with open(os.path.join(state, 'recovery', os.path.basename(journal)), 'w', encoding='utf-8') as stream:
        stream.writelines(lines)
    env = dict(os.environ, CC_RECOVER_CHILD="1", CLEANCAD_TEST_BUILD_DELAY_MS="700", CLEANCAD_STATE_DIR=state)
    t0 = time.time()
    run = subprocess.run([exe, "--no-bridge-server", "--api", "d3d11" if os.name == "nt" else "opengl",
                          "--size", "1400x900", "--python", os.path.abspath(__file__)], env=env,
                         capture_output=True, text=True, timeout=240,
                         creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
    print("child took", round(time.time() - t0, 1), "s", flush=True)
    out = run.stdout
    for line in out.splitlines():
        if line.startswith("CHECK"):
            print("  child", line, flush=True)
    result = [line for line in out.splitlines() if line.startswith("RESULT ")]
    if not result:
        print(out[-3000:], run.stderr[-3000:], flush=True)
    child = json.loads(result[-1][7:]) if result else {"ok": False, "failed": ["no result"]}
    if not child.get("ok") and result:
        print(out[-4000:], run.stderr[-4000:], flush=True)
    check("the second app recovered it with the window up", child.get("ok"), child)
    shutil.rmtree(state, ignore_errors=True)


def child():
    deadline = time.time() + 30
    while time.time() < deadline:
        st = cc.app.ui_state()
        if st.get('recovery', {}).get('scanned') and not st['recovery']['busy']: break
        cc.app.wait(100)
    check("the window is up", "script_busy" in st, st.get("script_busy"))
    check('recovery is offered without opening a tab', st['recovery']['visible'] and
          [e['name'] for e in st['recovery']['entries']] == [NAME] and not any(d.name == NAME for d in cc.app.designs()), st['recovery'])
    target = os.path.join(os.environ['CLEANCAD_STATE_DIR'], 'Recovered.ccd')
    cc.app.next_file(target)
    cc.app.click_row('recovery:list', NAME)
    t0 = time.time()
    cc.app.mouse('click', 10, 10, widget='recovery:save')
    rows = ""
    for _ in range(40):   # (the board shows what's taken a moment)
        cc.app.wait(100)
        rows = cc.app.widget_text("progress:rows")
        if NAME in rows:
            break
    # Its ops replayed ("Recovering <design>: <op>"), or the rebuild they asked for ("Rebuilding <design>"): whichever
    # takes the moment the board waits for (each op is quick now; the slow builds are the rebuild's).
    check("the progress board says it's recovering", NAME in rows and ("Recovering" in rows or "Rebuilding" in rows), rows)
    # The window answers all along: a 100 ms wait takes about that.
    longest = 0.0
    recovered = None
    while time.time() - t0 < 200:
        w0 = time.time()
        cc.app.wait(100)
        longest = max(longest, time.time() - w0)
        if not cc.app.ui_state()['recovery']['busy']:
            if os.path.isfile(target): recovered = cc.open(target, show=False)
            break
    took = time.time() - t0
    print("recovered after", round(took, 1), "s; the longest 100 ms wait took", round(longest, 3), "s", flush=True)
    check("it was recovered", recovered is not None, took)
    check("the window answered while it recovered", longest < 0.5, longest)
    if recovered is not None:
        check("saving it leaves the user's tab alone", cc.app.design().name != NAME, cc.app.design().name)
        check("all its features came back, built", [r[0] for r in recovered.timeline()] == FEATURES and not recovered.errors,
              recovered.timeline())
        check("its bodies are there", len(recovered.bodies) == 3, len(recovered.bodies))
        took = time.time() - t0
        check("recovering took a while (the slow builds)", took > 2.0, took)
        os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = "0"
    cc.app.wait(200)
    check("the board is clear after", "Recovering" not in cc.app.widget_text("progress:rows"))


is_child = os.environ.get("CC_RECOVER_CHILD") == "1"
try:
    child() if is_child else parent()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
if is_child:
    cc.app.quit()
else:
    sys.stdout.flush()
    os._exit(0)   # (as a crash: its journal stays)

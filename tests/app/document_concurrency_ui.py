# A bridge entry builds one document while real user events edit another. Also checks session pinning,
# background view guards, a new background document, and cleanup after an exception/interrupt.
import base64
import json
import marshal
import os
import socket
import threading
import time
import traceback

from cleancad import _bridge

checks = {}
SHOTS = os.environ.get("CLEANCAD_SHOTS", "/tmp")
PID = os.getpid()


def say(*parts):
    # (Not print: while an entry runs, sys.stdout is that entry's stream to its client, this very thread.)
    os.write(1, (" ".join(str(p) for p in parts) + "\n").encode("utf-8", "replace"))


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    say("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail)[:1500])


class Client:
    def __init__(self):
        path = _bridge.info_path()
        for _ in range(400):
            try:
                with open(path) as f:
                    info = json.load(f)
                if info.get("pid") == PID:
                    break
            except (OSError, ValueError):
                pass
            time.sleep(0.05)
        self.sock = socket.create_connection(("127.0.0.1", int(info["port"])), timeout=120)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.r, self.w = self.sock.makefile("rb"), self.sock.makefile("wb")
        _bridge.write_frame(self.w, {"op": "hello", "token": info["token"]})
        self.hello = _bridge.read_frame(self.r)
        self.n = 0

    def run(self, source, interrupt_after=None):
        """Runs an entry; returns (its stdout, its stderr, the last frame, seconds)."""
        self.n += 1
        code = compile(source, "<entry %d>" % self.n, "exec")
        t0 = time.time()
        _bridge.write_frame(self.w, {"op": "run", "id": self.n, "code": base64.b64encode(marshal.dumps(code)).decode()})
        if interrupt_after is not None:
            n = self.n

            def later():
                time.sleep(interrupt_after)
                _bridge.write_frame(self.w, {"op": "interrupt", "id": n})
            threading.Thread(target=later, daemon=True).start()
        out, err = [], []
        while True:
            m = _bridge.read_frame(self.r)
            if m is None:
                return "".join(out), "".join(err), None, time.time() - t0
            if "out" in m:
                out.append(m["out"])
            elif "err" in m:
                err.append(m["err"])
            elif "ok" in m or "error" in m:
                return "".join(out), "".join(err), m, time.time() - t0

    def value(self, source):
        """An entry whose last printed line is JSON: that, parsed."""
        out, err, last, _ = self.run(source)
        if not last or "error" in last:
            raise RuntimeError("entry failed: %s %s" % (err[-2000:], (last or {}).get("error")))
        return json.loads(out.strip().splitlines()[-1])


SETUP = r'''
import json, os, time
import cleancad as cc
a = cc.Design("Agent file")
a.param("width", "30 mm")
s = a.sketch("Base", "XY")
s.rect_center((0, 0), "width", "20 mm")
a.extrude("Plate", s, "4 mm")
b = cc.Design("User file")
t = b.sketch("User base", "XY")
t.rect_center((0, 0), 12, 12)
b.extrude("User plate", t, "6 mm")
b.bodies
# A closed, saved file for exercising File > Open with real window input during an agent entry.
opened_path = os.path.join(os.environ['CLEANCAD_SHOTS'], 'opened-by-user.ccd')
opened = cc.Design("Opened from File")
u = opened.sketch("Open base", "XY")
u.rect_center((0, 0), 10, 10)
opened.extrude("Open plate", u, 3)
opened.save(opened_path)
cc.app.close(opened)
# Record and warm the first dialog's font/widget/profile setup before measuring concurrency latency.
# The same initialization happens with no agent running; the timed section measures an already-used modeling tool.
cold_start = time.perf_counter()
cc.app.command('extrude')
cc.app.key('Escape')
cold_dialog_ms = (time.perf_counter() - cold_start) * 1000
# Give Document Settings a real key, then use only simulated user events in the concurrent step.
cc.app.preferences("Keybindings")
cc.app.set_widget("keybindings:search", "document_settings")
cc.app.click_row("keybindings:tree", "document_settings")
cc.app.set_widget("keybindings:primary", "Ctrl+Alt+D")
cc.app.mouse("click", 6, 6, widget="keybindings:apply")
cc.app.key("Escape", widget="preferences")
cc.app.show(a)
cc.app.wait(120)
tabs = json.loads(cc.app.widget_text("docTabs"))
at_b = next(t for t in tabs if t['text'].startswith('User file'))
at_a = next(t for t in tabs if t['text'].startswith('Agent file'))
def click(at, widget, x=None, y=None):
    pos = {} if x is None else {"x": x, "y": y}
    return [{"at": at, "kind": "press", "widget": widget, **pos},
            {"at": at+25, "kind": "release", "widget": widget, **pos}]
def native_click(at, widget, x=None, y=None):
    events = click(at, widget, x, y)
    for event in events:
        event['window'] = True
    return [{**events[0], 'at': at-25, 'kind': 'move'}] + events
print(json.dumps({"tabs": len(tabs), "errors": bool(a.errors or b.errors), "cold_dialog_ms": cold_dialog_ms}))
cc.app.release()
'''

CONCURRENT = r'''
events = click(200, "docTabs", at_b['x'], at_b['y']) + [
    {"at": 350, "kind": "state"},
    {"at": 450, "kind": "key", "key": "Ctrl+Alt+D"},
    {"at": 600, "kind": "key", "key": "End", "widget": "document_settings:units"},
] + click(750, "document_settings:ok") + [
    {"at": 900, "kind": "state"},
    {"at": 1000, "kind": "key", "key": "Ctrl+Z"},   # settings
    {"at": 1150, "kind": "key", "key": "Ctrl+Z"},   # remove the user's extrusion
    {"at": 1280, "kind": "read", "widget": "browser:tree"},
    {"at": 1400, "kind": "key", "key": "Ctrl+Y"},   # rebuild it, independently of the agent's batch
    {"at": 1530, "kind": "read", "widget": "browser:tree"},
    {"at": 1650, "kind": "key", "key": "Ctrl+Y"},   # restore the settings
    {"at": 1800, "kind": "key", "key": "E"},
    {"at": 2000, "kind": "state"},
]
with a.batch("Agent resize", strict=True):
    scheduled = time.time()
    cc.app.post_input(events)
    os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = "1700"
    start = time.time()
    a.set(width="42 mm")
    a.bodies
    os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = "0"
    elapsed = time.time() - start
seen = cc.app.post_input([])
before = cc.app.ui_state()
pin = cc.app.design().name
try:
    b.param('intrusion', '1 mm')
    user_tool_protected = False
except RuntimeError as e:
    user_tool_protected = 'active user tool' in str(e)
refused = []
for call in [lambda: cc.app.select([]), lambda: cc.app.command('extrude'), lambda: cc.app.key('Delete'),
             lambda: cc.app.view('top'), lambda: cc.app.mouse('click', 20, 20),
             lambda: cc.app.screenshot(os.path.join(os.environ['CLEANCAD_SHOTS'], 'wrong-document.png'))]:
    try:
        call()
        refused.append(False)
    except RuntimeError as e:
        refused.append('background' in str(e))
# Opening a further agent file must neither close the user's dialog nor activate another tab.
c = cc.Design("Background new")
c.param("height", "12 mm")
after = cc.app.ui_state()
print(json.dumps({"elapsed": elapsed, "scheduled": scheduled, "seen": seen, "before": before, "after": after,
                  "pin": pin, "refused": refused, "user_tool_protected": user_tool_protected, "user_units": b.display_units,
                  "agent_volume": a.volume()}))
'''

CONTINUE = r'''
# Same connection, next entry, with the user's file still active. The context follows the REPL, not that tab.
pin = cc.app.design().name
a.set(width="44 mm")
cc.app.post_input([{"at": 100, "kind": "key", "key": "Escape"},
                   {"at": 250, "kind": "key", "key": "Ctrl+Z"},
                   {"at": 400, "kind": "state"}])
time.sleep(0.6)
seen = cc.app.post_input([])
print(json.dumps({"pin": pin, "units": b.display_units, "seen": seen, "volume": a.volume(), "user_volume": b.volume()}))
cc.app.release(b)
'''


def client():
    c = None
    try:
        c = Client()
        setup = c.value(SETUP)
        check("two independent documents built", setup['tabs'] == 2 and not setup['errors'], setup)
        result = c.value(CONCURRENT)
        states = [json.loads(r['text']) for r in result['seen'] if r['kind'] == 'state']
        check("user switched tabs during the agent rebuild", len(states) == 3 and
              all(s['document']['name'] == 'User file' for s in states), [s['document'] for s in states])
        check("other document stays editable during an agent entry", states and
              all(s['script_busy']['entry'] and not s['script_busy']['busy'] and not s['script_busy']['veil'] for s in states),
              [s['script_busy'] for s in states])
        late = [r['t'] - result['scheduled'] - r['at']/1000 for r in result['seen']]
        check("user events serviced within 250 ms during rebuild", late and max(late) < 0.25, [round(x*1000, 1) for x in late])
        check("user changed document settings while the agent built", result['user_units'] == 'ft', result['user_units'])
        bodies = [[r['key'] for r in json.loads(x['text'])['rows'] if r['key'].startswith('body:')]
                  for x in result['seen'] if x['kind'] == 'read']
        check("user can remove and rebuild their solid during the agent's batch", len(bodies) == 2 and
              not bodies[0] and len(bodies[1]) == 1, bodies)
        check("user opened a modeling dialog while the agent built", states and states[-1]['feature'])
        check("agent cannot enter the user's unfinished tool", result['user_tool_protected'])
        check("agent rebuild completed in its own file", result['elapsed'] > 1.5 and abs(result['agent_volume'] - 3360) < 1e-4,
              (result['elapsed'], result['agent_volume']))
        check("app.design stays pinned after a user tab switch", result['pin'] == 'Agent file', result['pin'])
        check("view commands cannot target the user's file", all(result['refused']), result['refused'])
        check("new agent document opens in background without cancelling user's dialog",
              result['after']['feature'] and result['after']['document']['name'] == 'User file', result['after']['document'])
        check("background creation keeps the user's camera", result['before']['camera']['target'] == result['after']['camera']['target'] and
              result['before']['camera']['distance'] == result['after']['camera']['distance'])
        # Only the two agent documents were reserved before our final geometry read of b.
        check("only accessed agent documents are reserved", sorted(d['name'] for d in result['after']['script_busy']['documents']) ==
              ['Agent file', 'Background new'], result['after']['script_busy']['documents'])
        other = Client()
        other.run("import json\nimport cleancad as cc")
        _, _, refusal, _ = other.run("cc.app.design()")
        check("a new connection cannot reserve the user's unfinished tool", 'active user tool' in refusal.get('error', {}).get('message', ''))
        _, _, refusal, _ = other.run("cc.app.design('Agent file')")
        check("a second connection cannot take another agent's reservation", 'reserved by' in refusal.get('error', {}).get('message', ''))
        check("refused targeting changes no visible tab", other.value("print(json.dumps(cc.app.ui_state()['document']['name']))") == 'User file')
        other.w.close()
        other.r.close()
        other.sock.close()
        continued = c.value(CONTINUE)
        check("user geometry was untouched", abs(continued['user_volume'] - 864) < 1e-4, continued['user_volume'])
        check("REPL context survives between entries", continued['pin'] == 'Background new', continued['pin'])
        check("user can cancel a dialog and undo independently", continued['units'] == 'mm', continued)
        check("agent can continue changing its original file", abs(continued['volume'] - 3520) < 1e-4, continued['volume'])
        check("next entry leaves user document unlocked", all(not json.loads(s['text'])['script_busy']['busy'] for s in continued['seen']))
        # Switch back using real input: the protected file is still navigable, but edits/close are held off.
        protected = c.value(r'''
a._doc.undo_depth
cc.app.post_input(click(100, "docTabs", at_a['x'], at_a['y']) + [
    {"at": 250, "kind": "key", "key": "Ctrl+Z"}, {"at": 300, "kind": "key", "key": "E"},
    {"at": 450, "kind": "state"}] + click(500, "doc:tab_close:0"))
time.sleep(0.7)
print(json.dumps({"seen": cc.app.post_input([]), "volume": a.volume(), "tabs": len(cc.app.designs())}))
''')
        state = json.loads(next(x['text'] for x in protected['seen'] if x['kind'] == 'state'))
        check("returning to the agent file restores its lock", state['script_busy']['busy'] and not state['feature'], state['script_busy'])
        check("undo and close cannot disturb the agent file", abs(protected['volume'] - 3520) < 1e-4 and protected['tabs'] == 3, protected['tabs'])
        new_tab = c.value(r'''
cc.app.design('Agent file')
cc.app.post_input(click(100, 'doc:new') + [{"at": 250, "kind": "state"}] + click(350, 'doc:tab_close:3') +
                  click(500, 'docTabs', at_a['x'], at_a['y']))
time.sleep(0.7)
print(json.dumps({"seen": cc.app.post_input([]), "tabs": len(cc.app.designs()), "pin": cc.app.design().name}))
''')
        new_state = json.loads(next(x['text'] for x in new_tab['seen'] if x['kind'] == 'state'))
        check("user can create another document while agent runs", new_state['document']['name'].startswith('Untitled') and
              not new_state['script_busy']['busy'], new_state['document'])
        check("user can close their other tab without closing the agent's", new_tab['tabs'] == 3 and new_tab['pin'] == 'Agent file', new_tab['tabs'])
        file_open = c.value(r'''
cc.app.post_input(native_click(100, 'app:file'))
time.sleep(.3)
file_menu = json.loads(cc.app.widget_text('file:navigation_menu'))
open_row = next(row for row in file_menu['entries'] if row['text'] == 'Open...')
cc.app.next_file(opened_path)
cc.app.next_answer('discard')
events = native_click(100, 'file:navigation_menu', open_row['x'], open_row['y']) + [
    {'at': 350, 'kind': 'state'},
    {'at': 450, 'kind': 'key', 'key': 'Ctrl+Alt+D'},
    {'at': 600, 'kind': 'key', 'widget': 'document_settings:name', 'key': 'Ctrl+A'},
    {'at': 650, 'kind': 'key', 'widget': 'document_settings:name', 'key': 'X'},
] + click(750, 'document_settings:ok') + [
    {'at': 900, 'kind': 'state'},
    {'at': 1050, 'kind': 'key', 'key': 'Ctrl+Z'},
    {'at': 1200, 'kind': 'state'},
    {'at': 1350, 'kind': 'key', 'key': 'Ctrl+Y'},
    {'at': 1500, 'kind': 'state'}]
with a.batch('File menu concurrency', strict=True):
    scheduled = time.time()
    cc.app.post_input(events)
    os.environ['CLEANCAD_TEST_BUILD_DELAY_MS'] = '1700'
    try:
        a.set(width='46 mm')
        a.bodies
    finally:
        os.environ['CLEANCAD_TEST_BUILD_DELAY_MS'] = '0'
seen = cc.app.post_input([])
pin = cc.app.design().name
# Return to the reserved tab, leaving the original tests' model and tab count intact.
cc.app.post_input(native_click(100, 'doc:tab_close:3') + native_click(300, 'docTabs', at_a['x'], at_a['y']))
time.sleep(.5)
a.set(width='44 mm')
print(json.dumps({'menu': file_menu, 'seen': seen, 'scheduled': scheduled, 'pin': pin, 'volume': a.volume()}))
''')
        check("native folder button opens File while the agent runs", file_open['menu']['visible'], file_open['menu'])
        enabled = [row['text'] for row in file_open['menu']['entries'] if row['enabled']]
        check("reserved File menu offers navigation without document writes",
              enabled == ['New Part', 'New Assembly', 'Open...', 'Open Recent', 'Next Design', 'Previous Design', 'Assembly Agents...'], enabled)
        opened_state = json.loads(next(row['text'] for row in file_open['seen'] if row['kind'] == 'state'))
        check("File Open activates an editable document during agent rebuild",
              opened_state['document']['name'] == 'Opened from File' and opened_state['script_busy']['entry'] and
              not opened_state['script_busy']['busy'], opened_state['document'])
        names = [json.loads(item['text'])['document']['name'] for item in file_open['seen'] if item['kind'] == 'state']
        check("opened file supports independent edits, undo and redo", names == ['Opened from File', 'x', 'Opened from File', 'x'], names)
        late = [row['t'] - file_open['scheduled'] - row['at']/1000 for row in file_open['seen']]
        check("File Open user events serviced within 250 ms", late and max(late) < .25, [round(x*1000, 1) for x in late])
        check("File Open keeps the agent pinned to its original document",
              file_open['pin'] == 'Agent file' and abs(file_open['volume'] - 3520) < 1e-4, file_open['pin'])
        recent_open = c.value(r'''
cc.app.post_input(native_click(30, 'app:file'))
time.sleep(.15)
menu = json.loads(cc.app.widget_text('file:navigation_menu'))
row = next(r for r in menu['entries'] if r['text'] == 'Open Recent')
cc.app.post_input(native_click(30, 'file:navigation_menu', row['x'], row['y']))
time.sleep(.2)
recent = json.loads(cc.app.widget_text('file:recent_menu'))
row = next(r for r in recent['entries'] if r['text'].startswith('opened-by-user.ccd'))
cc.app.post_input(native_click(30, 'file:recent_menu', row['x'], row['y']) + [{'at': 250, 'kind': 'state'}])
time.sleep(.4)
state = json.loads(next(r['text'] for r in cc.app.post_input([]) if r['kind'] == 'state'))
pin = cc.app.design().name
cc.app.post_input(native_click(30, 'doc:tab_close:3') + native_click(150, 'docTabs', at_a['x'], at_a['y']))
time.sleep(.3)
print(json.dumps({'menu': recent, 'state': state, 'pin': pin}))
''')
        check('native Open Recent works while an agent owns the current tab', recent_open['menu']['visible'] and
              recent_open['state']['document']['name'] == 'Opened from File' and not recent_open['state']['script_busy']['busy'], recent_open)
        check('Open Recent preserves the agents target', recent_open['pin'] == 'Agent file')
        # End the entry before clicking: reservations also permit File between prompts.
        c.run("cc.app.post_input(native_click(150, 'app:file'))")
        time.sleep(.4)
        idle_new = c.value(r'''
file_menu = json.loads(cc.app.widget_text('file:navigation_menu'))
new_row = next(row for row in file_menu['entries'] if row['text'] == 'New Assembly')
cc.app.post_input(native_click(100, 'file:navigation_menu', new_row['x'], new_row['y']) + [{'at': 300, 'kind': 'state'}])
time.sleep(.5)
seen = cc.app.post_input([])
cc.app.post_input(native_click(100, 'doc:tab_close:3') + native_click(300, 'docTabs', at_a['x'], at_a['y']))
time.sleep(.5)
print(json.dumps({'menu': file_menu, 'seen': seen, 'tabs': len(cc.app.designs())}))
''')
        check("native folder button opens File between agent entries", idle_new['menu']['visible'])
        new_state = json.loads(next(row['text'] for row in idle_new['seen'] if row['kind'] == 'state'))
        check("File New Assembly creates an editable tab", new_state['document']['name'] == 'Assembly' and
              new_state['kind'] == 'assembly' and not new_state['script_busy']['busy'] and idle_new['tabs'] == 3, new_state['document'])
        # A rollback and interrupt end the entry but keep this connected agent's reservation until explicit release.
        _, _, failure, _ = c.run("with a.batch('failed step', strict=True):\n    a.set(width='80 mm')\n    raise ValueError('expected')")
        check("exception reported", failure and failure.get('error', {}).get('type') == 'ValueError', failure)
        released = c.value("print(json.dumps(cc.app.ui_state()['script_busy']))")
        check("exception retains session ownership", released['busy'] and not released['documents'], released)
        _, _, failure, took = c.run("a._doc.undo_depth\nwhile True:\n    pass", interrupt_after=0.5)
        check("interrupt stops the entry", failure and failure.get('error', {}).get('type') == 'KeyboardInterrupt' and took < 3, took)
        released = c.value("print(json.dumps(cc.app.ui_state()['script_busy']))")
        check("interrupt retains session ownership", released['busy'] and not released['documents'], released)
        check("failed batch left original geometry", abs(c.value("print(json.dumps(a.volume()))") - 3520) < 1e-4)
        c.run("cc.app.release()")
        time.sleep(.2)
        check("explicit release restores modelling", not c.value("print(json.dumps(cc.app.ui_state()['script_busy']['busy']))"))
        full_file = c.value(r'''
cc.app.post_input(native_click(100, 'app:file'))
time.sleep(.3)
menu = json.loads(cc.app.widget_text('file:menu'))
cc.app.post_input([{'at': 50, 'kind': 'key', 'widget': 'file:menu', 'key': 'Escape'}])
time.sleep(.1)
print(json.dumps(menu))
''')
        check("full File menu returns after release", full_file['visible'] and
              any(row['text'] == 'Save' and row['enabled'] for row in full_file['entries']), full_file)
    except Exception:
        say(traceback.format_exc())
        checks['ran to the end'] = False
    ok = bool(checks) and all(checks.values())
    say('RESULT ' + json.dumps({'checks': len(checks), 'failed': [k for k,v in checks.items() if not v], 'ok': ok}))
    try:
        c.run('cc.app.quit()')
    except Exception:
        os._exit(0 if ok else 1)


threading.Thread(target=client, name='concurrent-document-test', daemon=True).start()



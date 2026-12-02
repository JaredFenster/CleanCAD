"""Two independent bridge REPLs, persistent ownership, handoff, tab badge and real-user release."""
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


def say(text):
    os.write(1, (text + "\n").encode("utf-8", "replace"))


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    say("CHECK %s %s %s" % (name, "ok" if ok else "FAILED", str(detail or "")[:1800]))


class Client:
    def __init__(self, name):
        for _ in range(400):
            try:
                with open(_bridge.info_path()) as f:
                    info = json.load(f)
                if info["pid"] == os.getpid():
                    break
            except (OSError, ValueError):
                pass
            time.sleep(.05)
        self.sock = socket.create_connection(("127.0.0.1", info["port"]), timeout=60)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.r, self.w = self.sock.makefile("rb"), self.sock.makefile("wb")
        _bridge.write_frame(self.w, {"op": "hello", "token": info["token"], "name": name})
        self.hello = _bridge.read_frame(self.r)
        self.n = 0

    def send(self, source):
        self.n += 1
        code = compile("import cleancad as cc\nimport json, time, os\n" + source, "<entry %d>" % self.n, "exec")
        _bridge.write_frame(self.w, {"op": "run", "id": self.n, "code": base64.b64encode(marshal.dumps(code)).decode()})

    def receive(self):
        out = []
        while True:
            msg = _bridge.read_frame(self.r)
            if msg is None:
                raise RuntimeError("bridge disconnected unexpectedly")
            if "out" in msg:
                out.append(msg["out"])
            if "ok" in msg or "error" in msg:
                return "".join(out), msg

    def run(self, source):
        self.send(source)
        return self.receive()

    def value(self, source):
        out, msg = self.run(source)
        if "error" in msg:
            raise RuntimeError(msg["error"])
        return json.loads(out.strip().splitlines()[-1])

    def refused(self, source, text):
        _, msg = self.run(source)
        return text in msg.get("error", {}).get("message", "")

    def close(self):
        self.sock.shutdown(socket.SHUT_RDWR)
        self.w.close()
        self.r.close()
        self.sock.close()


def test():
    clients = []
    try:
        a, b, observer = (Client(n) for n in ("Mechanism", "Harness", "Observer"))
        clients += [a, b, observer]
        check("distinct sessions in one app", len({c.hello['session'] for c in clients}) == 3 and
              {c.hello['pid'] for c in clients} == {os.getpid()})
        a.value("d = cc.Design('Mechanism part')\nd.param('width', 20)\nvalue = 'A'\n"
                "free = cc.Design('User part')\nfree.param('user_width', 12)\ncc.app.release(free)\ncc.app.show(d)\n"
                "cc.app.command('extrude')\ncc.app.key('Escape')\n"  # Warm first-use dialog resources before scheduling user input.
                "print(json.dumps(cc.app.agent()))")
        b.value("d = cc.Design('Harness part')\nd.param('diameter', 2)\nvalue = 'B'\nprint(json.dumps(cc.app.agent()))")
        check("namespaces persist independently", a.value("print(json.dumps([d.name,value]))") == ['Mechanism part', 'A'] and
              b.value("print(json.dumps([d.name,value]))") == ['Harness part', 'B'])
        check("host and other REPL variables are absent", observer.value("print(json.dumps('value' not in globals() and 'checks' not in globals()))"))
        time.sleep(.2)
        state = observer.value("print(json.dumps(cc.app.ui_state()))")
        leases = state['agent_reservations']
        check("reservations persist while both agents are idle", sorted((x['name'], x['agent'], x['running']) for x in leases) ==
              [('Harness part','Harness',False), ('Mechanism part','Mechanism',False)], leases)
        tabs = observer.value("print(cc.app.widget_text('docTabs'))")
        check("top tabs carry agent icons and owner tooltips", all(t['icon'] and t['agent'] in t['tooltip'] and
              'between entries' in t['tooltip'] for t in tabs if t['agent']) and len([t for t in tabs if t['agent']]) == 2, tabs)
        check("only agent tabs have purple animated labels", all(t['agent_glow'] == bool(t['agent']) for t in tabs) and
              all(t['glow_animating'] and t['agent_color'] for t in tabs if t['agent']), tabs)
        # Capture actual tab pixels: status flags alone would miss stylesheets overriding the purple text.
        shots = os.environ.get('CLEANCAD_SHOTS', os.getcwd())
        baseline = b.value("print(json.dumps([d._doc.undo_depth, d.build_stats()['features_built']]))")
        for preset in ('carbon', 'studio'):
            a.value("cc.app.theme(preset=%r)\nprint(json.dumps(True))" % preset)
            paths = [os.path.join(shots, 'agent-tabs-%s-%d' % (preset, i)) for i in range(2)]
            pixels = []
            for path in paths:
                a.value("cc.app.grab_panel('docTabs', %r)\ncc.app.grab_panel('docTabs', %r)\nprint(json.dumps(True))" %
                        (path + '.png', path + '.ppm'))
                # Qt's raw PPM avoids an optional Pillow dependency in embedded Python.
                with open(path + '.ppm', 'rb') as image:
                    assert image.readline().strip() == b'P6'
                    width, height = map(int, image.readline().split())
                    assert image.readline().strip() == b'255'
                    rgb = image.read()
                    assert len(rgb) == width * height * 3
                    pixels.append(rgb)
                time.sleep(.75)
            rgb = pixels[0]
            purples = sum(r > g + 18 and blue > r + 15 for r, g, blue in zip(rgb[::3], rgb[1::3], rgb[2::3]))
            check(preset + " paints purple tab text", purples > 40, purples)
            check(preset + " highlight moves across the text", pixels[0] != pixels[1])
        check("shimmer adds no undo or geometry work", b.value(
            "print(json.dumps([d._doc.undo_depth, d.build_stats()['features_built']]))") == baseline)
        later_tabs = observer.value("print(cc.app.widget_text('docTabs'))")
        check("animation advances while agents are between entries", later_tabs[0]['glow_frames'] > tabs[0]['glow_frames'])
        a.run("cc.app.theme(preset='carbon')")
        check("second agent cannot target first agent's file", b.refused("cc.app.design('Mechanism part')", 'reserved by Mechanism'))
        check("failed targeting preserves the second agent's target", b.value("print(json.dumps(cc.app.design().name))") == 'Harness part')
        check("independent edits succeed", a.value("d.set(width=25)\nprint(json.dumps(d.name))") == 'Mechanism part' and
              b.value("d.set(diameter=3)\nprint(json.dumps(d.name))") == 'Harness part')
        a.value("cc.app.agent('Gearing')\nprint(json.dumps(cc.app.agent()['name']))")
        check("renaming preserves ownership identity", b.refused("cc.app.design('Mechanism part')", 'reserved by Gearing'))
        a.run("cc.app.screenshot(os.path.join(os.environ['CLEANCAD_SHOTS'], 'agent-tabs.png'), width=-1)")
        a.run("cc.app.release(d)")
        b.value("taken = cc.app.design('Mechanism part')\ntaken.set(width=30)\nprint(json.dumps(taken.name))")
        check("explicit release allows handoff", a.refused("d.set(width=50)", 'reserved by Harness'))
        b.run("cc.app.release(taken)")
        a.run("cc.app.reserve(d)")
        check("exception rolls back but retains session ownership", a.refused(
            "with d.batch('failure', strict=True):\n    d.set(width=90)\n    raise ValueError('expected failure')", 'expected failure') and
            b.refused("cc.app.design('Mechanism part')", 'reserved by Gearing'))
        # Queue another agent behind a long entry. Interrupt only the entry belonging to a.
        a.send("while True: pass")
        time.sleep(.15)
        b.send("print(json.dumps([value, cc.app.agent()['name']]))")
        _bridge.write_frame(a.w, {"op":"interrupt", "id":a.n})
        _, stopped = a.receive()
        out, queued = b.receive()
        check("interrupt affects only its own client", stopped.get('error',{}).get('type') == 'KeyboardInterrupt' and
              queued.get('ok') and json.loads(out.strip()) == ['B','Harness'])
        # The idle badge guards modelling, but switching to a user's own tab allows normal tools and undo.
        observer.run(r'''
tabs = json.loads(cc.app.widget_text('docTabs'))
user = next(t for t in tabs if t['text'].startswith('User part'))
held = next(t for t in tabs if t['text'].startswith('Mechanism part'))
def click(at, t):
    return [dict(at=at, kind='press', widget='docTabs', x=t['x'], y=t['y']),
            dict(at=at+20, kind='release', widget='docTabs', x=t['x'], y=t['y'])]
cc.app.post_input(click(50, held) + [dict(at=150,kind='key',key='Ctrl+Z'), dict(at=200,kind='state')] +
                  click(300,user) + [dict(at=450,kind='key',key='E'),dict(at=650,kind='state'),dict(at=750,kind='key',key='Escape')])
''')
        time.sleep(1)
        seen = observer.value("print(json.dumps(cc.app.post_input([])))")
        states = [json.loads(x['text']) for x in seen if x['kind']=='state']
        check("idle reserved tab stays protected", len(states)==2 and states[0]['script_busy']['busy'] and not states[0]['feature'], states)
        check("user can edit an unreserved tab", len(states)==2 and not states[1]['script_busy']['busy'] and states[1]['feature'])
        # Real context-menu input must work through the busy filter when the owner is idle.
        observer.run("cc.app.post_input(click(50,held) + [dict(at=200,kind='context',widget='docTabs',x=held['x'],y=held['y']),"
                     "dict(at=400,kind='key',widget='doc:tab_menu',key='Down'),dict(at=450,kind='key',widget='doc:tab_menu',key='Return')])")
        time.sleep(.8)
        state = observer.value("print(json.dumps(cc.app.ui_state()))")
        check("user can release idle reservation from tab menu", not any(x['name']=='Mechanism part' for x in state['agent_reservations']) and
              not state['script_busy']['busy'], state['agent_reservations'])
        a.run("cc.app.reserve(d)")
        # A real right-click first reaches the top-level QWindow. The widget-only case above missed its busy-filter path.
        observer.run("cc.app.post_input([dict(at=50,kind='move',widget='docTabs',window=True,x=held['x'],y=held['y']),"
                     "dict(at=100,kind='context',widget='docTabs',window=True,x=held['x'],y=held['y']),"
                     "dict(at=300,kind='press',widget='doc:tab_menu',window=True,x=12,y=12),"
                     "dict(at=350,kind='release',widget='doc:tab_menu',window=True,x=12,y=12)])")
        time.sleep(.6)
        state = observer.value("print(json.dumps(cc.app.ui_state()))")
        check("native window right-click and menu click release the reservation", not any(x['name']=='Mechanism part' for x in state['agent_reservations']) and
              not state['script_busy']['busy'], state['agent_reservations'])
        a.run("cc.app.reserve(d)")
        check("finishing a task releases all files without disconnecting", a.value(
            "cc.app.release()\nprint(json.dumps(cc.app.agent()['documents']))") == [])
        time.sleep(.15)
        state = observer.value("print(json.dumps(cc.app.ui_state()))")
        check("file stays editable while its connected agent waits for a prompt", not state['script_busy']['busy'] and
              not any(x['name']=='Mechanism part' for x in state['agent_reservations']))
        a.run("d.set(width=30)")
        check("next prompt's edit automatically reserves the file again", b.refused("cc.app.design('Mechanism part')", 'reserved by Gearing'))
        check("release inside a transaction is refused", a.refused(
            "with d.transaction('held'):\n    cc.app.release(d)", 'transaction/batch'))
        # A dropped connection rolls back a manually left-open transaction before releasing the file.
        a.run("d._doc.begin('unfinished')\nd.set(width=99)")
        a.close()
        clients.remove(a)
        time.sleep(.3)
        val = b.value("taken = cc.app.design('Mechanism part')\nprint(json.dumps(taken.params['width']))")
        check("disconnect releases ownership and rolls back unfinished work", val == 30, val)
        gone = Client('Disconnected while running')
        gone.value("d = cc.Design('Dropped connection')\nd.param('length', 10)\nprint(json.dumps(d.params))")
        gone.send("d._doc.begin('interrupted transaction')\nd.set(length=99)\nwhile True: pass")
        time.sleep(.2)
        gone.close()
        time.sleep(.4)
        val = b.value("dropped = cc.app.design('Dropped connection')\nprint(json.dumps(dropped.params['length']))")
        check("disconnect interrupts its own running entry and rolls it back", val == 10, val)
        check("an agent can close its own reserved tab", b.value("print(json.dumps(cc.app.close(dropped, answer='discard')))"))
        b.close()
        clients.remove(b)
        time.sleep(.3)
        state = observer.value("print(json.dumps(cc.app.ui_state()))")
        check("disconnect clears badges and protection", not state['agent_reservations'] and not state['script_busy']['busy'])
        tabs = observer.value("print(cc.app.widget_text('docTabs'))")
        check("release clears purple text and stops animation", all(not t['agent_glow'] and not t['agent_color'] and
              not t['glow_animating'] for t in tabs), tabs)
    except Exception:
        say(traceback.format_exc())
        checks['ran to the end'] = False
    ok = bool(checks) and all(checks.values())
    say('RESULT ' + json.dumps({'checks':len(checks),'failed':[k for k,v in checks.items() if not v],'ok':ok}))
    try:
        clients[-1].run("cc.app.quit()")
    except Exception:
        os._exit(0 if ok else 1)


threading.Thread(target=test, name='agent-reservation-test', daemon=True).start()

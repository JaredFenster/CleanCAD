"""An agent owns one editor pane while real user input edits another, then moves the reserved tab."""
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
        agent, observer = Client('Split modelling agent'), Client('Workspace observer')
        clients = [agent, observer]
        agent.value("u = cc.Design('User pane')\nu.param('width', 20)\ncc.app.command('extrude')\ncc.app.key('Escape')\n"
                    "d = cc.Design('Agent pane')\nd.param('length', 10)\n"
                    "cc.app.command('split_below')\ncc.app.release()\nprint(json.dumps(cc.app.ui_state()['workspace']))")
        state = observer.value("print(json.dumps(cc.app.ui_state()['workspace']))")
        left = next(p['id'] for p in state['panes'] if any(d['name'] == 'User pane' for d in p['documents']))
        right = next(p['id'] for p in state['panes'] if any(d['name'] == 'Agent pane' for d in p['documents']))
        check('two independent editors in one app', len(state['panes']) == 2 and left != right, state)
        agent.value("d = cc.app.design('Agent pane')\nprint(json.dumps(cc.app.agent()))")
        events = [dict(at=40, kind='key', key='E', pane=left),
                  dict(at=160, kind='state', pane=left), dict(at=180, kind='state', pane=right)]
        observer.run('cc.app.post_input(' + repr(events) + ')')
        agent.send("time.sleep(.45)\nd.set(length=25)\nprint(json.dumps(cc.app.design().name))")
        out, result = agent.receive()
        check('agent target stays pinned while the other pane receives input', 'error' not in result and json.loads(out.strip()) == 'Agent pane', result)
        states = observer.value("print(json.dumps(cc.app.post_input([])))")
        left_state, right_state = (json.loads(x['text']) for x in states if x['kind'] == 'state')
        check('user opens a tool while the other pane is owned', left_state['feature'] and not left_state['script_busy']['busy'], left_state.get('script_busy'))
        check('agent pane keeps its own input protection', right_state['script_busy']['busy'] and not right_state['feature'])
        check('global focus changes to the pane the user clicked', left_state['workspace']['active'] == left)
        check('agent geometry edits do not close the user tool', observer.value(
            'cc.app.post_input([dict(at=0,kind="state",pane=' + str(left) + ')])\ncc.app.wait(30)\nprint(json.dumps(cc.app.post_input([])))')[0]['text'].find('"feature":true') >= 0)

        # Native window input opens and edits a markup while another REPL is running on that very document.
        events = [dict(at=20, kind='press', pane=right, widget='app:markup', window=True),
                  dict(at=40, kind='release', pane=right, widget='app:markup', window=True),
                  dict(at=220, kind='press', pane=right, widget='markup:canvas', window=True),
                  dict(at=240, kind='move', pane=right, widget='markup:canvas', window=True, x=360, y=280, buttons='left'),
                  dict(at=260, kind='release', pane=right, widget='markup:canvas', window=True, x=360, y=280),
                  dict(at=300, kind='press', pane=right, widget='markup:message', window=True),
                  dict(at=320, kind='release', pane=right, widget='markup:message', window=True),
                  dict(at=350, kind='key', pane=right, widget='markup:message', key='B'),
                  dict(at=450, kind='press', pane=right, widget='markup:submit', window=True),
                  dict(at=470, kind='release', pane=right, widget='markup:submit', window=True),
                  dict(at=700, kind='state', pane=right)]
        observer.run('cc.app.post_input(' + repr(events) + ')')
        agent.run('time.sleep(1.0)')
        observed = observer.value('print(json.dumps(cc.app.post_input([])))')
        during = json.loads(next(x['text'] for x in observed if x['kind'] == 'state'))
        check('markup editor accepts native drawing while its agent runs', during.get('markup_editor', {}).get('strokes') == 1, during.get('markup_editor'))
        requests = observer.value("print(json.dumps(cc.app.markups(document='Agent pane')))")
        check('another agent reads the submitted user drawing without taking ownership', len(requests) == 1 and requests[0]['message'] == 'b', requests)
        check('reading markups keeps the observer unreserved', observer.value("print(json.dumps(cc.app.agent()['documents']))") == [])
        check('modelling agent sees the inbox notification', agent.value("print(json.dumps(cc.app.agent()['markup_inbox']['pending']))") == 1)
        observer.run('cc.app.post_input(' + repr([dict(at=i*20,kind=kind,pane=right,widget='markup:close',window=True) for i,kind in enumerate(('press','release'))]) + ')\ncc.app.wait(100)')

        # A real native context-menu event can move an idle reserved tab without taking its reservation.
        tab = observer.value("print(cc.app.widget_text('docTabs'))")[0]
        output, completion = observer.run("cc.app.post_input(" + repr([
            dict(at=0, kind='move', pane=right, widget='docTabs', window=True, x=tab['x'], y=tab['y']),
            dict(at=40, kind='context', pane=right, widget='docTabs', window=True, x=tab['x'], y=tab['y']),
            *[dict(at=100 + i * 20, kind='key', pane=right, widget='doc:tab_menu', key='Down') for i in range(4)],
            dict(at=200, kind='key', pane=right, widget='doc:tab_menu', key='Return')]) + ")\ncc.app.wait(600)")
        check('native menu input entry completes', 'error' not in completion, completion)
        state = observer.value("print(json.dumps(cc.app.ui_state()))")
        pane = next(p for p in state['workspace']['panes'] if any(d['name'] == 'Agent pane' for d in p['documents']))
        check('idle reserved tab moves to a detached window', pane['detached'], state['workspace'])
        lease = next(x for x in state['agent_reservations'] if x['name'] == 'Agent pane')
        check('moving preserves the same reservation owner', lease['agent'] == 'Split modelling agent' and not lease['running'], lease)
        result = agent.value("d.set(length=30)\ncc.app.view('iso')\nprint(json.dumps([cc.app.design().name,d.params['length']]))")
        check('existing REPL follows its document into the new window', result == ['Agent pane', 30], result)
        check('observer cannot edit the moved reserved document', observer.refused("cc.app.design('Agent pane')", 'reserved by Split modelling agent'))
        observer.run('cc.app.post_input([dict(at=0,kind="key",key="Escape",pane=' + str(left) + ')])\ncc.app.wait(40)')
        check('explicit handoff releases the moved document', agent.value("cc.app.release()\nprint(json.dumps(cc.app.agent()['documents']))") == [])
        observer.run('cc.app.post_input([dict(at=0,kind="close_window",pane=' + str(pane['id']) + ')])\ncc.app.wait(250)')
        state = observer.value("print(json.dumps(cc.app.ui_state()))")
        check('detached close returns document without reacquiring it', len(state['workspace']['panes']) == 1 and not state['agent_reservations'], state['workspace'])
    except Exception:
        say(traceback.format_exc())
        checks['ran to the end'] = False
    finally:
        for client in clients:
            try:
                client.run('cc.app.release()')
            except Exception:
                pass
    ok = bool(checks) and all(checks.values())
    say('RESULT ' + json.dumps({'checks': len(checks), 'failed': [k for k, v in checks.items() if not v], 'ok': ok}))
    try:
        clients[-1].run('cc.app.quit()')
    except Exception:
        os._exit(0 if ok else 1)


threading.Thread(target=test, name='workspace-agents-test', daemon=True).start()



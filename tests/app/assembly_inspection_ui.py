"""Two part owners inspect one shared parent through real, independent bridge sessions."""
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
    timings = {}
    try:
        coordinator, a, b = (Client(n) for n in ('Coordinator', 'Part A agent', 'Part B agent'))
        clients += [coordinator, a, b]
        coordinator.value('''
folder = os.environ['CLEANCAD_SHOTS']
root = cc.Design('Shared assembly', kind='assembly')
parts = []
for name in ('Part A', 'Part B'):
    p = cc.Design(name, show=False)
    with p.batch('plate', strict=True):
        p.param('width', '40 mm')
        sk = p.sketch('Outline', 'XY')
        sk.rect_center((0, 0), 'width', 20)
        p.extrude('Plate', sk, 5)
    p.save(os.path.join(folder, name + '.ccd'))
    cc.app.show(p)
    parts.append(p)
base = root.insert_design(os.path.join(folder, 'Part A.ccd'), grounded=True)
moving = root.insert_design(os.path.join(folder, 'Part B.ccd'), transform=(0, 0, 30))
root.joint('Slide', 'slider', a=base, b=moving, axis='z')
root.save(os.path.join(folder, 'Shared assembly.cca'))
cc.app.show(root)
cc.app.view('iso')
for p in parts:
    cc.app.release(p)
print(json.dumps(root.errors))
''')
        a.value("d = cc.app.design('Part A')\nprint(json.dumps(d.name))")
        b.value("d = cc.app.design('Part B')\nprint(json.dumps(d.name))")
        before = coordinator.value("print(json.dumps(cc.app.ui_state()))")
        check('parent remains the visible document', before['document']['name'] == 'Shared assembly', before['document'])
        check('three agents own only their own files', sorted(x['name'] for x in before['agent_reservations']) ==
              ['Part A', 'Part B', 'Shared assembly'])
        overview = a.value("report = cc.app.assembly_agents('Shared assembly')\nprint(json.dumps(dict(report=report, owned=[x['name'] for x in cc.app.agent()['documents']])))")
        check('assembly overview reads all owners without claiming parent', overview['owned'] == ['Part A'] and
              sorted(r['agent']['agent'] for r in overview['report']['files']) == ['Coordinator', 'Part A agent', 'Part B agent'], overview)
        shown = coordinator.value('''
cc.app.command('assembly_agents')
deadline = time.monotonic() + 20
while time.monotonic() < deadline:
    cc.app.wait(100)
    if 'Scanning' not in cc.app.widget_text('assembly_agents:status'): break
cc.app.post_input([dict(at=30,kind='press',widget='assembly_agents:refresh',window=True,x=5,y=5,button='left'),
                   dict(at=40,kind='release',widget='assembly_agents:refresh',window=True,x=5,y=5,button='left')])
cc.app.wait(700)
print(json.dumps(dict(text=cc.app.widget_text('assembly_agents:list'), blocked=cc.app.ui_state()['script_busy']['blocked'])))
''')
        check('overview panel shows agents on a reserved assembly', all(name in shown['text'] for name in ('Part A agent','Part B agent','Coordinator')), shown)
        check('native overview refresh works on reserved tab', shown['blocked'] == before['script_busy']['blocked'], shown)
        coordinator.value("cc.app.key('Escape', widget='assemblyOverview')\nprint(json.dumps(True))")
        for client, own in ((a, 'Part A'), (b, 'Part B')):
            values = client.value('''
snapshot = cc.app.inspect('Shared assembly')
old_volume = round(sum(body['volume'] for body in snapshot.bodies), 6)
print(json.dumps(dict(read_only=snapshot.read_only, occurrences=len(snapshot.occurrences), joints=len(snapshot.joints),
    references=len(snapshot.references), volume=old_volume, target=cc.app.design().name,
    owned=[x['name'] for x in cc.app.agent()['documents']])))
''')
            check(own + ' inspects an owned assembly without claiming it', values == dict(
                read_only=True, occurrences=2, joints=1, references=2, volume=8000, target=own, owned=[own]), values)
            check(own + ' default inspection uses its pinned part', client.value(
                "print(json.dumps(cc.app.inspect().name))") == own)
            check(own + ' cannot edit the owned parent', client.refused("cc.app.design('Shared assembly')", 'reserved by Coordinator'))
            check(own + ' cannot drive its snapshot', client.refused("snapshot.drive('Slide', 20)", 'read-only'))
        for source in ("cc.app.show(snapshot)", "cc.app.close(snapshot, answer='discard')",
                       "cc.app.reserve(snapshot)", "snapshot.update_references()"):
            check('snapshot refuses ' + source, a.refused(source, 'read-only'))
        check('missing name gives a useful error', a.refused("cc.app.inspect('Absent')", 'Absent'))
        after = coordinator.value("print(json.dumps(cc.app.ui_state()))")
        check('inspection and refused commands preserve the visible document', after['document'] == before['document'])
        check('inspection preserves the camera', all(after['camera'][key] == before['camera'][key] for key in ('target', 'distance', 'yaw', 'pitch')))
        # The parent can also remain unowned and editable while both readers keep snapshots.
        coordinator.value("cc.app.release(root)\nprint(json.dumps(cc.app.agent()['documents']))")
        a.value("snapshot = cc.app.inspect('Shared assembly')\nprint(json.dumps(True))")
        b.value("snapshot = cc.app.inspect('Shared assembly')\nprint(json.dumps(True))")
        state = coordinator.value("print(json.dumps(cc.app.ui_state()))")
        check('shared inspection does not protect the users assembly', not state['script_busy']['busy'] and
              sorted(x['name'] for x in state['agent_reservations']) == ['Part A', 'Part B'], state['agent_reservations'])
        tabs = coordinator.value("print(cc.app.widget_text('docTabs'))")
        check('only the edited parts show agent badges and glow', all(bool(t['agent']) == t['agent_glow'] for t in tabs) and
              len([t for t in tabs if t['agent']]) == 2 and
              not next(t for t in tabs if t['text'].startswith('Shared assembly'))['agent'], tabs)
        # A real user can undo and redo while snapshots are held.
        coordinator.value("cc.app.post_input([dict(at=30,kind='key',key='Ctrl+Z')])\ncc.app.wait(100)\nprint(json.dumps(True))")
        # Undo has removed the last joint: keep this as evidence of an unprotected parent, then restore it.
        check('user undo still edits the unreserved parent', a.value(
            "print(json.dumps(len(cc.app.inspect('Shared assembly').joints)))") == 0)
        coordinator.value("cc.app.post_input([dict(at=30,kind='key',key='Ctrl+Y')])\ncc.app.wait(100)\nprint(json.dumps(True))")
        # Both agents edit/save only their own parts. A single coordinator updates the parent afterwards.
        for client, width in ((a, 50), (b, 60)):
            client.value("d.set(width=%d)\nprint(json.dumps(d.errors))" % width)
            dirty = client.value("print(json.dumps(cc.app.assembly_agents('Shared assembly')))")
            mine = next(r for r in dirty['files'] if r['name'] == ('Part A' if width == 50 else 'Part B'))
            check('overview distinguishes unsaved part from saved reference ' + str(width), mine['edit_state'] == 'unsaved' and mine['reference_state'] == 'current', mine)
            if width == 50:
                text = coordinator.value("cc.app.command('assembly_agents')\ncc.app.wait(900)\nprint(json.dumps(cc.app.widget_text('assembly_agents:list')))")
                check('overview panel shows unsaved part', 'Unsaved' in text and 'Part A agent' in text, text)
            client.value("d.save(d._doc.path)\nprint(json.dumps(d.errors))")
            saved = client.value("print(json.dumps(cc.app.assembly_agents('Shared assembly')))")
            mine = next(r for r in saved['files'] if r['name'] == ('Part A' if width == 50 else 'Part B'))
            check('overview marks saved changed part for update ' + str(width), mine['edit_state'] == 'saved' and mine['reference_state'] == 'out_of_date', mine)
            if width == 50:
                text = coordinator.value("cc.app.mouse('click', 5, 5, widget='assembly_agents:refresh')\ncc.app.wait(900)\nprint(json.dumps(cc.app.widget_text('assembly_agents:list')))")
                check('overview refresh shows saved reference changes', 'Needs update' in text, text)
            check('part edit leaves its parent snapshot frozen ' + str(width), client.value(
                "print(json.dumps(round(sum(body['volume'] for body in snapshot.bodies), 6)))") == 8000)
            check('part agent releases its own file ' + str(width), client.value(
                "cc.app.release()\nprint(json.dumps(cc.app.agent()['documents']))") == [])
            if width == 50:
                text = coordinator.value("cc.app.wait(600)\nprint(json.dumps(cc.app.widget_text('assembly_agents:list')))")
                check('overview release updates ownership without rescanning', 'Part A agent' not in text and 'Part B agent' in text, text)
                coordinator.value("cc.app.key('Escape', widget='assemblyOverview')\nprint(json.dumps(True))")
        check('coordinator refreshes both changed references once', coordinator.value(
            "root = cc.app.design('Shared assembly')\nroot.update_references()\nroot.save(root._doc.path)\n"
            "print(json.dumps(round(sum(body['volume'] for body in root.bodies), 6)))") == 11000)
        check('new inspection sees both edits', a.value(
            "fresh = cc.app.inspect('Shared assembly')\nprint(json.dumps(round(sum(body['volume'] for body in fresh.bodies), 6)))") == 11000)
        check('old inspection remains frozen after the parent updates', a.value(
            "print(json.dumps(round(sum(body['volume'] for body in snapshot.bodies), 6)))") == 8000)
        timings = a.value('''
from time import perf_counter
samples = []
built = cc._native.features_built_ever()
for _ in range(100):
    start = perf_counter()
    s = cc.app.inspect('Shared assembly')
    assert len(s.occurrences) == 2 and len(s.bodies) == 2
    samples.append((perf_counter() - start) * 1000)
overview_samples = []
for _ in range(20):
    start = perf_counter()
    assert len(cc.app.assembly_agents('Shared assembly')['files']) == 3
    overview_samples.append((perf_counter() - start) * 1000)
print(json.dumps(dict(samples=len(samples), mean_ms=sum(samples)/len(samples), max_ms=max(samples),
    overview_samples=len(overview_samples), overview_mean_ms=sum(overview_samples)/len(overview_samples), overview_max_ms=max(overview_samples),
    features_built=cc._native.features_built_ever()-built, owned=cc.app.agent()['documents'])))
''')
        check('100 inspections and 20 overviews rebuild nothing and reserve nothing', timings['features_built'] == 0 and timings['owned'] == [], timings)
        check('no inspection exceeds 250 ms', timings['max_ms'] < 250, timings)
        check('no overview exceeds 250 ms on the three-file fixture', timings['overview_max_ms'] < 250, timings)
        check('snapshot survives closing its source tab', coordinator.value(
            "cc.app.close(root)\nprint(json.dumps(True))") and a.value(
            "print(json.dumps(round(sum(body['volume'] for body in fresh.bodies), 6)))") == 11000)
    except Exception:
        say(traceback.format_exc())
        checks['ran to the end'] = False
    for client in clients:
        try:
            check('released ' + str(client.hello['session']), client.value(
                "cc.app.release()\nprint(json.dumps(cc.app.agent()['documents']))") == [])
        except Exception:
            checks['release failed'] = False
    ok = bool(checks) and all(checks.values())
    say('RESULT ' + json.dumps(dict(checks=len(checks), failed=[k for k,v in checks.items() if not v], timings=timings, ok=ok)))
    try:
        clients[-1].run('cc.app.quit()')
    except Exception:
        os._exit(0 if ok else 1)


threading.Thread(target=test, name='assembly-inspection-test', daemon=True).start()



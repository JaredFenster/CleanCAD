"""Install into a private runtime, restart through the actual button, and recover both documents."""
import base64
import json
import marshal
import os
from pathlib import Path
import socket
import subprocess
import sys
import time
import traceback

import cleancad as cc
from cleancad import _bridge, _updater

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def phase_one():
    folder = Path(os.environ['CC_UPDATE_TEST_FOLDER'])
    saved = cc.Design('Saved before update')
    s = saved.sketch('Base', 'XY')
    s.rect_center((0, 0), 10, 10)
    saved.extrude('Block', s, 2)
    saved.save(folder / 'Saved before update.ccd')
    unsaved = cc.Design('Unsaved before update')
    unsaved.param('retained', '37 mm')
    cc.app.command('check_for_updates')
    deadline = time.monotonic() + 15
    while cc.app.ui_state()['app_update']['state'] != 'available':
        assert time.monotonic() < deadline, cc.app.ui_state()['app_update']
        cc.app.wait(100)
    cc.app.mouse('click', 10, 10, widget='updater:download')
    deadline = time.monotonic() + 60
    while cc.app.ui_state()['app_update']['state'] != 'ready':
        assert time.monotonic() < deadline, cc.app.ui_state()['app_update']
        cc.app.wait(100)
    cc.app.post_input([dict(at=250, kind='move', widget='updater:restart', window=True),
                       dict(at=300, kind='press', widget='updater:restart', window=True),
                       dict(at=350, kind='release', widget='updater:restart', window=True)])
    # Return from the entry so the real user's restart may proceed.


class Client:
    def __init__(self, info):
        self.sock = socket.create_connection(('127.0.0.1', info['port']), timeout=30)
        self.reader, self.writer = self.sock.makefile('rb'), self.sock.makefile('wb')
        _bridge.write_frame(self.writer, {'op': 'hello', 'token': info['token']})
        _bridge.read_frame(self.reader)
        self.serial = 0

    def run(self, source):
        self.serial += 1
        _bridge.write_frame(self.writer, {'op': 'run', 'id': self.serial, 'code': base64.b64encode(marshal.dumps(compile(source, '<update-probe>', 'exec'))).decode()})
        out = ''
        while True:
            item = _bridge.read_frame(self.reader)
            if item is None: return out
            out += item.get('out', '')
            if 'error' in item: raise RuntimeError(item['error'])
            if 'ok' in item: return out


def parent():
    folder = Path(os.environ['CLEANCAD_SHOTS']) / 'restart-fixture'
    folder.mkdir()
    build = Path(os.environ['CLEANCAD_TEST_BUILD_DIR'])
    source = Path(__file__).resolve().parents[2]
    target = folder / 'installation'
    exe = target / ('cleancad.exe' if os.name == 'nt' else 'cleancad')
    config = dict(source=str(source), build=str(build), cmake='cmake', executable=str(exe))
    _updater.package_runtime(build, source, target, config)
    # Use the real native worker entry point and the package's Python code before any restart.
    env = dict(os.environ, CLEANCAD_STATE_DIR=str(folder / 'state'), CC_UPDATE_TEST_FOLDER=str(folder), CC_UPDATE_TEST_PHASE='one')
    env.pop('PYTHONPATH', None)
    smoke = subprocess.run([str(exe), '--update-worker', '--self-test'], env=env, capture_output=True, timeout=90,
                           creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0)
    check('staged runtime models successfully without a window', smoke.returncode == 0, smoke.stderr.decode(errors='replace')[-1000:])
    assert smoke.returncode == 0
    fake = folder / 'download-fixture.py'
    fake.write_text(r'''
import importlib.util, json, os, shutil, sys, time
from pathlib import Path
spec = importlib.util.spec_from_file_location('updater', sys.argv[1])
u = importlib.util.module_from_spec(spec)
spec.loader.exec_module(u)
r = json.loads(Path(sys.argv[2]).read_text())
if r['operation'] == 'apply':
    raise SystemExit(u.main(sys.argv[2]))
target = Path(r['config']['executable']).parent
staged = Path(r['root']) / 'versions/prepared'
if r['operation'] == 'prepare':
    shutil.copytree(target, staged)
    marker = staged / 'updated-marker.txt'
    marker.write_text('installed by the restart worker')
    manifest = json.loads((staged / 'update-manifest.json').read_text())
    manifest['files']['updated-marker.txt'] = u.digest(marker)
    u.atomic_json(staged / 'update-manifest.json', manifest)
u.atomic_json(r['status'], dict(state='available' if r['operation'] == 'check' else 'ready', message='Test update',
    job=r['job'], updated=time.time(), revision='a'*40, staged=str(staged), installed_hash=u.digest(r['config']['executable'])))
''', encoding='utf-8')
    python = Path(sys.base_prefix) / ('python.exe' if os.name == 'nt' else 'bin/python3.12')
    env['CLEANCAD_TEST_UPDATE_WORKER'] = json.dumps([str(python), str(fake), _updater.__file__])
    log = folder / 'phase-one.log'
    with log.open('wb') as output:
        child = subprocess.Popen([str(exe), '--no-bridge-server', '--api', 'd3d11' if os.name == 'nt' else 'opengl',
                                  '--size', '1400x900', '--python', str(Path(__file__).resolve())], env=env,
                                 stdout=output, stderr=output, creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0)
        try:
            code = child.wait(timeout=120)
        except subprocess.TimeoutExpired:
            child.terminate()
            child.wait(timeout=10)
            raise AssertionError(log.read_text(errors='replace')[-4000:])
    ended = code == 0 and 'Traceback' not in log.read_text(errors='replace')
    check('restart closes the old app normally', ended, log.read_text(errors='replace')[-1500:])
    assert ended
    bridge = folder / 'state/bridge.json'
    deadline = time.monotonic() + 60
    info = None
    while time.monotonic() < deadline:
        try:
            info = json.loads(bridge.read_text())
            break
        except (FileNotFoundError, ValueError):
            time.sleep(.2)
    check('updated app launches a fresh process', info and info['pid'] != child.pid, info and info['pid'])
    assert info
    client = Client(info)
    try:
        out = client.run('''
import cleancad as cc, json, time, os
from pathlib import Path
deadline = time.monotonic() + 30
while time.monotonic() < deadline:
    designs = {d.name: d for d in cc.app.designs()}
    recovery = cc.app.ui_state().get('recovery', {})
    if 'Saved before update' in designs and recovery.get('scanned') and not recovery['busy']: break
    cc.app.wait(100)
saved = designs['Saved before update']
assert recovery['visible'] and [e['name'] for e in recovery['entries']] == ['Unsaved before update'], recovery
assert 'Unsaved before update' not in designs, designs
cc.app.click_row('recovery:list', 'Unsaved before update')
recovered_path = Path(os.environ['CC_UPDATE_TEST_FOLDER']) / 'Recovered after update.ccd'
cc.app.next_file(recovered_path)
cc.app.mouse('click', 10, 10, widget='recovery:save')
deadline = time.monotonic() + 30
while cc.app.ui_state()['recovery']['busy']:
    assert time.monotonic() < deadline
    cc.app.wait(100)
unsaved = cc.open(recovered_path, show=False)
print(json.dumps({'names': sorted(designs), 'volume': saved.volume(), 'saved_modified': saved._doc.modified,
                  'value': unsaved.params['retained'], 'unsaved_modified': unsaved._doc.modified,
                  'update_state': cc.app.ui_state()['app_update']['state'],
                  'update_root': cc.app.ui_state()['app_update']['root']}))
cc.app.release()
''')
        result = json.loads(out.strip().splitlines()[-1])
        check('saved document reopens once with its geometry', result['names'].count('Saved before update') == 1 and
              abs(result['volume'] - 200) < 1e-4 and not result['saved_modified'], result)
        check('unsaved work appears in manager and saves its edits', result['value'] == 37 and not result['unsaved_modified'], result)
        check('verified package was actually installed', (target / 'updated-marker.txt').read_text() == 'installed by the restart worker')
        check('update status survives a restart', result['update_state'] == 'installed', result['update_state'])
        location = json.loads((target / '.cleancad-update-location.json').read_text())
        check('restart preserves installation update storage', Path(location['root']).resolve() == Path(result['update_root']).resolve()
              and Path(location['executable']).resolve() == exe.resolve(), location)
    finally:
        client.run('cc.app.quit()')
        client.writer.close()
        client.reader.close()
        client.sock.close()


if os.environ.get('CC_UPDATE_TEST_PHASE') == 'one':
    try:
        phase_one()
    except Exception:
        traceback.print_exc()
        cc.app.quit()
else:
    try:
        parent()
    except Exception:
        traceback.print_exc()
        checks['ran to the end'] = False
    print('RESULT ' + json.dumps(dict(checks=len(checks), failed=[n for n,v in checks.items() if not v], ok=all(checks.values()))), flush=True)
    cc.app.quit()

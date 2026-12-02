"""Saved tab groups survive a real exit/restart; unsaved tabs remain recovery documents."""
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import pytest


def test_workspace_restart(tmp_path):
    binary = os.environ.get('CLEANCAD_TEST_BINARY')
    if not binary:
        pytest.skip('scripts/test.py supplies the isolated app build')
    env = dict(os.environ, CLEANCAD_STATE_DIR=str(tmp_path / 'state'), QT_QPA_PLATFORM='offscreen')

    def run(name, source):
        script = tmp_path / (name + '.py')
        result = tmp_path / (name + '.json')
        script.write_text(
            'import cleancad as cc\nimport json\nfrom pathlib import Path\n'
            + source + '\ncc.app.wait(150)\n'
            + f'Path({str(result)!r}).write_text(json.dumps(cc.app.ui_state()))\n'
            + 'cc.app.quit()\n', encoding='utf-8')
        cmd = [binary, '--no-bridge-server', '--api', 'd3d11' if sys.platform == 'win32' else 'opengl',
               '--size', '1400x900', '--python', str(script)]
        if sys.platform != 'win32':
            if not shutil.which('xvfb-run'):
                pytest.skip('xvfb-run is required')
            cmd = ['xvfb-run', '-a', *cmd]
        proc = subprocess.Popen(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                start_new_session=os.name != 'nt',
                                creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0)
        try:
            output, _ = proc.communicate(timeout=100)
        except subprocess.TimeoutExpired:
            if os.name == 'nt': proc.kill()
            else: os.killpg(proc.pid, signal.SIGKILL)  # only this test's app and private Xvfb
            output, _ = proc.communicate()
            (tmp_path / (name + '.log')).write_text(output.decode(errors='replace'))
            raise
        log = output.decode(errors='replace')
        (tmp_path / (name + '.log')).write_text(log)
        assert proc.returncode == 0 and result.exists(), log[-6000:]
        return json.loads(result.read_text())

    initial = run('seed', f'''
a = cc.Design('Left plate')
a.param('width', 30)
a.save({str(tmp_path / 'left.ccd')!r})
b = cc.Design('Lower bracket')
b.param('width', 20)
b.save({str(tmp_path / 'lower.ccd')!r})
cc.app.command('split_below')
c = cc.Design('Detached shaft')
c.param('diameter', 10)
c.save({str(tmp_path / 'detached.ccd')!r})
cc.app.command('move_to_new_window')
dirty = cc.Design('Recover this tab')
dirty.param('unsaved', 7)
''')
    panes = initial['workspace']['panes']
    assert len(panes) == 3, initial
    assert len({p['window'] for p in panes}) == 2
    settings = next((tmp_path / 'state/settings').rglob('*.ini'))
    shutil.copyfile(settings, tmp_path / 'seed-settings.ini')

    restored = run('restored', '')
    panes = restored['workspace']['panes']
    names = {d['name'] for p in panes for d in p['documents']}
    assert names == {'Left plate', 'Lower bracket', 'Detached shaft'}, restored
    assert len(panes) == 3 and len({p['window'] for p in panes}) == 2, restored
    left = next(p for p in panes if p['documents'][0]['name'] == 'Left plate')
    lower = next(p for p in panes if p['documents'][0]['name'] == 'Lower bracket')
    detached = next(p for p in panes if p['documents'][0]['name'] == 'Detached shaft')
    assert left['window'] == lower['window'] and lower['rect'][1] > left['rect'][1], panes
    assert detached['detached']
    assert restored['recovery']['visible']
    assert 'Recover this tab' in str(restored['recovery']['entries'])
    again = run('restored_again', '')
    assert len(again['workspace']['panes']) == 3 and again['recovery']['visible'], again

"""Theme migration and custom preferences survive real application restarts in private state."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

import pytest


def test_workspace_theme_restart(tmp_path):
    binary = os.environ.get('CLEANCAD_TEST_BINARY')
    if not binary:
        pytest.skip('run through scripts/test.py to select the isolated app build')
    state = tmp_path / 'state'
    settings = state / 'settings' / 'CleanCAD' / 'CleanCAD.ini'
    settings.parent.mkdir(parents=True)
    settings.write_text('[ui]\ntheme=dark\nthemeBody=copper\nthemeAccent=violet\nthemeUsage=kind\n', encoding='utf-8')
    env = dict(os.environ, CLEANCAD_STATE_DIR=str(state), QT_QPA_PLATFORM='offscreen')

    def run(name, change=''):
        result = tmp_path / (name + '.json')
        script = tmp_path / (name + '.py')
        script.write_text(
            'import json\nimport cleancad as cc\n'
            'from pathlib import Path\n'
            'value = dict(profile=cc.app.ui_state()["theme_profile"], theme=json.loads(cc.app._native.app_theme("")))\n'
            f'Path({str(result)!r}).write_text(json.dumps(value))\n' + change + '\ncc.app.quit()\n', encoding='utf-8')
        command = [binary, '--no-recover', '--no-bridge-server', '--api', 'd3d11' if sys.platform == 'win32' else 'opengl', '--python', str(script)]
        if sys.platform != 'win32':
            if not shutil.which('xvfb-run'):
                pytest.skip('xvfb-run is needed for the headless Linux app')
            command = ['xvfb-run', '-a', *command]
        completed = subprocess.run(command, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
        assert completed.returncode == 0, completed.stdout.decode(errors='replace')[-4000:]
        return json.loads(result.read_text())

    initial = run('migration', 'cc.app.theme(preset="carbon", body="copper", accent="teal", usage="one")')
    assert initial == dict(profile='graphite', theme=dict(mode='dark', body='steel', accent='blue', usage='cad'))
    restored = run('restored', 'cc.app.theme("light")')
    assert restored == dict(profile='carbon', theme=dict(mode='dark', body='copper', accent='teal', usage='one'))
    paired = run('paired', 'cc.app.preferences("theme")\n'
                           'cc.app.set_widget("theme:part_hex", "#7FA6D2")\n'
                           'cc.app.key("Return", widget="theme:part_hex")')
    assert paired == dict(profile='drafting', theme=dict(mode='light', body='copper', accent='teal', usage='one'))
    restored_colour = tmp_path / "part.txt"
    run('part', 'cc.app.theme(preset="studio")\ncc.app.preferences("theme")\n'
                f'Path({str(restored_colour)!r}).write_text(cc.app.widget_text("theme:part_hex"))')
    assert restored_colour.read_text() == "#7FA6D2"

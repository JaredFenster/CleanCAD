"""Durable user markups, damage isolation and failed-write preservation across real app restarts."""
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import textwrap
import pytest

def test_agent_markup_restart(tmp_path):
    binary = os.environ.get('CLEANCAD_TEST_BINARY')
    if not binary: pytest.skip('requires the isolated application runner')
    state = tmp_path/'state'
    env = dict(os.environ, CLEANCAD_STATE_DIR=str(state), QT_QPA_PLATFORM='offscreen')
    def run(name, code):
        script = tmp_path/(name+'.py')
        result = tmp_path/(name+'.json')
        body = code + '\nif cc.app.agent() is not None: cc.app.release()\n' + f'Path({str(result)!r}).write_text(json.dumps(cc.app.markups(status=None)))\n'
        script.write_text('import cleancad as cc\nimport json\nfrom pathlib import Path\ntry:\n' + textwrap.indent(body, '    ') +
            '\nfinally:\n    cc.app.quit()\n', encoding='utf-8')
        cmd = [binary, '--no-bridge-server', '--no-recover', '--api', 'd3d11' if os.name=='nt' else 'opengl',
               '--size', '1400x900', '--python', str(script)]
        if os.name != 'nt': cmd = ['xvfb-run', '-a', *cmd]
        proc = subprocess.Popen(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            start_new_session=os.name!='nt', creationflags=subprocess.CREATE_NO_WINDOW if os.name=='nt' else 0)
        try: output,_ = proc.communicate(timeout=90)
        except subprocess.TimeoutExpired:
            if os.name=='nt': proc.kill()
            else: os.killpg(proc.pid, signal.SIGKILL)
            output,_=proc.communicate()
            (tmp_path/(name+'.log')).write_text(output.decode(errors='replace'))
            raise
        (tmp_path/(name+'.log')).write_text(output.decode(errors='replace'))
        assert proc.returncode == 0 and result.exists(), output.decode(errors='replace')[-6000:]
        return json.loads(result.read_text())
    seed = run('seed', '''
d = cc.Design('Persistent request')
d.param('width', 20)
cc.app.command('agent_markup')
cc.app.set_widget('markup:message', 'Please make the width 25 mm.')
cc.app.mouse('click', 10, 10, widget='markup:submit')
assert len(cc.app.markups()) == 1
cc.app.mouse('click', 10, 10, widget='markup:close')
''')
    assert len(seed)==1 and Path(seed[0]['image_path']).is_file()
    broken = state/'agent-markups'/'damaged.json'
    broken.write_text('{broken json')
    ident=seed[0]['id']
    second = run('resolved', f'''
entry = cc.app.markup({ident!r})
assert entry['message'] == 'Please make the width 25 mm.'
assert Path(entry['image_path']).is_file()
assert 'damaged' in cc.app.ui_state()['markups']['error'].lower()
# A failed save must retain the current request and its original files.
folder=Path({str(state/'agent-markups')!r})
backup=folder.with_name('inbox-preserved')
folder.rename(backup)
folder.write_text('simulate an unavailable inbox directory')
try:
    try:
        cc.app.resolve_markup({ident!r}, 'must not be committed')
    except RuntimeError:
        pass
    else:
        raise AssertionError('write failure was not reported')
    assert cc.app.markup({ident!r})['status'] == 'pending'
finally:
    folder.unlink()
    backup.rename(folder)
cc.app.resolve_markup({ident!r}, 'Width updated and verified.')
''')
    assert second[0]['status']=='resolved' and second[0]['reply']=='Width updated and verified.'
    third = run('restored', f"assert not cc.app.markups()\nassert cc.app.markup({ident!r})['status']=='resolved'")
    assert third[0]['id']==ident and broken.exists()

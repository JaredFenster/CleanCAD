"""Real startup/exit/crash cycles with private recovery data and actual manager controls."""
import json
import os
from pathlib import Path
import re
import subprocess
import time
import traceback
import zipfile

import cleancad as cc

checks = {}
folder = Path(os.environ.get('CC_RECOVERY_FOLDER', os.environ['CLEANCAD_SHOTS']))


def check(name, condition, detail=None):
    checks[name] = bool(condition)
    print('CHECK', name, 'ok' if condition else 'FAILED', '' if detail is None else ascii(detail), flush=True)


def ready():
    deadline = time.monotonic() + 40
    while time.monotonic() < deadline:
        state = cc.app.ui_state().get('recovery', {})
        if state.get('scanned') and not state['busy']:
            return state
        cc.app.wait(50)
    raise AssertionError(cc.app.ui_state())


def click(button):
    cc.app.mouse('click', 10, 10, widget='recovery:' + button)
    cc.app.wait(100)


def select(name):
    cc.app.click_row('recovery:list', name)


def names():
    return [d.name for d in cc.app.designs()]


def seed():
    ready()
    a = cc.Design('Open last time')
    a.param('value', 1)
    a.save(folder / 'Open last time.ccd')
    b = cc.Design('Closed last time')
    b.param('value', 2)
    b.save(folder / 'Closed last time.ccd')
    recovery = Path(os.environ['CLEANCAD_STATE_DIR']) / 'recovery'
    old = next(p for p in recovery.glob('*.journal') if json.loads(p.read_text().splitlines()[0]).get('path', '').endswith('Closed last time.ccd'))
    stale = old.read_bytes()
    cc.app.close(b, answer='discard')
    (recovery / 'stale-saved.journal').write_bytes(stale)
    dirty = cc.Design('Changed saved file')
    dirty.param('value', 12)
    dirty.save(folder / 'Changed saved file.ccd')
    dirty.set(value=37)
    save = cc.Design('Save me')
    save.param('value', 42)
    delete = cc.Design('Delete me')
    delete.param('value', 21)
    (recovery / 'broken.journal').write_text('broken header\n')
    header = json.loads(stale.splitlines()[0])
    header.update(modified=True, process=int(os.environ['CC_RECOVERY_PARENT_PID']))
    (recovery / 'active-other-app.journal').write_text(json.dumps(header) + '\n')
    with zipfile.ZipFile(folder / 'Closed last time.ccd') as file:
        header['definition'] = json.loads(file.read('design.json'))
    header['definition']['name'] = 'Unsupported edit'
    header['process'] = os.getpid()
    (recovery / 'unsupported.journal').write_text(json.dumps(header) + '\n' + json.dumps({'op': 'unsupported.operation', 'args': {}, 'seq': 1}) + '\n')
    header['definition']['name'] = 'Reused process id'
    header.update(process=int(os.environ['CC_RECOVERY_PARENT_PID']), time=1)
    (recovery / 'reused-pid.journal').write_text(json.dumps(header) + '\n')
    cc.app.wait(150)


def inspect():
    state = ready()
    listed = {e['name']: e for e in state['entries']}
    check('startup opens the recovery manager', state['visible'])
    check('only unsaved and damaged recoveries are listed', set(listed) == {'Save me', 'Delete me', 'Changed saved file', 'broken', 'Unsupported edit', 'Reused process id'}, listed)
    check('only the previously open saved tab reopens', names() == ['Open last time'], names())
    check('corrupt recovery is visible with an error', bool(listed['broken']['error']))
    select('Save me')
    journal = Path(listed['Save me']['journal'])
    cc.app.next_file('')
    click('save')
    check('cancelled save keeps recovery', journal.exists() and len(ready()['entries']) == 6)
    blocked = folder / 'blocked.ccd'
    blocked.mkdir()
    cc.app.next_file(blocked)
    click('save')
    ready()
    check('failed save keeps recovery and reports an error', journal.exists() and 'blocked' in cc.app.widget_text('recovery:message'))
    select('Delete me')
    to_delete = Path(listed['Delete me']['journal'])
    cc.app.next_answer('no')
    click('delete')
    check('cancelled deletion keeps recovery', to_delete.exists())
    cc.app.next_answer('yes')
    click('delete')
    ready()
    check('delete removes only the selected journal and cache', not to_delete.exists() and not Path(str(to_delete) + '.state').exists() and journal.exists())
    select('Save me')
    cc.app.next_file(folder / 'Recovered copy.ccd')
    click('save')
    ready()
    recovered = cc.open(folder / 'Recovered copy.ccd', show=False)
    check('save recovers the actual unsaved parameter', recovered.params['value'] == 42)
    check('successful save removes its recovery data', not journal.exists() and not Path(str(journal) + '.state').exists())
    check('saving recovery does not open unexpected tabs', names() == ['Open last time'], names())
    select('Unsupported edit')
    failed_copy = folder / 'Incomplete copy.ccd'
    cc.app.next_file(failed_copy)
    click('save')
    ready()
    check('failed replay keeps its journal and refuses an incomplete copy', Path(listed['Unsupported edit']['journal']).exists() and
          not failed_copy.exists() and 'unsupported.operation' in cc.app.widget_text('recovery:message'))
    cc.app.next_answer('yes')
    click('delete')
    ready()
    select('Reused process id')
    check('a reused process id does not hide old recovery', Path(listed['Reused process id']['journal']).exists())
    cc.app.next_answer('yes')
    click('delete')
    ready()
    cc.app.grab_widget('recovery:dialog', str(folder / 'recovery-manager.png'))
    cc.app.post_input([dict(at=50, kind='move', widget='recovery:later', window=True),
                       dict(at=70, kind='press', widget='recovery:later', window=True),
                       dict(at=90, kind='release', widget='recovery:later', window=True)])
    cc.app.wait(200)
    check('Later hides the window and keeps unresolved entries', not ready()['visible'] and len(ready()['entries']) == 2)
    a = cc.app.design('Open last time')
    a.param('still_editable', 7)
    a.undo()
    a.save(folder / 'Open last time.ccd')
    cc.app.command('recovery_manager')
    check('manager can be reopened from Help', ready()['visible'])
    click('later')


def resolve():
    state = ready()
    check('unresolved recoveries return on the next startup', {e['name'] for e in state['entries']} == {'Changed saved file', 'broken'})
    select('Changed saved file')
    cc.app.next_file(folder / 'Recovered changes.ccd')
    click('save')
    ready()
    changed = cc.open(folder / 'Recovered changes.ccd', show=False)
    original = cc.open(folder / 'Changed saved file.ccd', show=False)
    check('Save As preserves original and saves changed value', original.params['value'] == 12 and changed.params['value'] == 37)
    select('broken')
    cc.app.next_answer('yes')
    click('delete')
    check('damaged entries can be deleted without replaying them', ready()['entries'] == [])
    check('deleting recovery never deletes an original saved file', (folder / 'Closed last time.ccd').exists() and (folder / 'Changed saved file.ccd').exists())
    click('later')
    cc.app.close(cc.app.design('Open last time'), answer='discard')


def crash():
    state = ready()
    check('resolved recovery manager stays hidden next startup', not state['visible'] and not state['entries'])
    check('closing the last saved tab persists an empty session', names() == ['Untitled'], names())
    a = cc.open(folder / 'Open last time.ccd')
    b = cc.open(folder / 'Closed last time.ccd')
    cc.app.close(b, answer='discard')
    cc.app.wait(100)
    # Only this private child exits abruptly; journals/settings have already been flushed by production code.
    print('RESULT ' + json.dumps(dict(ok=all(checks.values()), checks=len(checks), failed=[n for n,v in checks.items() if not v])), flush=True)
    os._exit(0)


def after_crash():
    state = ready()
    check('crash restores exactly the tabs still open at the crash', names() == ['Open last time'], names())
    check('unchanged crash journals do not become recoveries', not state['visible'] and not state['entries'])
    cc.app.command('open_recent')
    recent = json.loads(cc.app.widget_text('file:recent_menu'))
    closed = next(row for row in recent['entries'] if row['text'].startswith('Closed last time.ccd'))
    check('recent history keeps closed files across restarts', recent['visible'] and closed['enabled'], recent)
    cc.app.mouse('click', closed['x'], closed['y'], widget='file:recent_menu')
    check('closed recent files reopen only when requested', 'Closed last time' in names() and
          cc.app.design().name == 'Closed last time', names())


def parent():
    private = folder / 'fixture'
    private.mkdir()
    env = dict(os.environ, CC_RECOVERY_FOLDER=str(private), CLEANCAD_STATE_DIR=str(private / 'state'), CC_RECOVERY_PARENT_PID=str(os.getpid()))
    exe = os.environ['CLEANCAD_TEST_BINARY']
    for phase in ('seed', 'inspect', 'resolve', 'crash', 'after_crash'):
        env['CC_RECOVERY_PHASE'] = phase
        log = private / (phase + '.log')
        with log.open('wb') as output:
            result = subprocess.run([exe, '--no-bridge-server', '--api', 'd3d11' if os.name == 'nt' else 'opengl',
                '--size', '1400x900', '--python', str(Path(__file__).resolve())], env=env, stdout=output, stderr=output,
                timeout=100, creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0)
        text = log.read_text(errors='replace')
        results = [json.loads(line[7:]) for line in text.splitlines() if line.startswith('RESULT ')]
        check(phase, result.returncode == 0 and results and all(r['ok'] for r in results), text[-8000:])
        if not checks[phase]: break
        if phase == 'seed':
            # A stale active-file preference must not reopen a document absent from session/files.
            settings = next((private / 'state/settings').rglob('*.ini'))
            content = settings.read_text()
            content = re.sub(r'(?m)^active=.*$', 'active=' + (private / 'Closed last time.ccd').as_posix(), content)
            settings.write_text(content)


try:
    phase = os.environ.get('CC_RECOVERY_PHASE')
    if phase:
        globals()[phase]()
    else:
        parent()
except Exception:
    traceback.print_exc()
    checks['ran to completion'] = False
print('RESULT ' + json.dumps(dict(ok=all(checks.values()), checks=len(checks), failed=[n for n,v in checks.items() if not v])), flush=True)
cc.app.quit()

import json
import time
import traceback
import cleancad as cc

checks = []
def check(name, ok, detail=''):
    checks.append((name, bool(ok)))
    if not ok: print('FAILED', name, detail, flush=True)

def click(name):
    cc.app.mouse('click', 5, 5, widget=name)
    cc.app.wait(150)

def wait(d):
    end = time.monotonic() + 20
    while time.monotonic() < end:
        cc.app.wait(100)
        r = d.check_results
        if r['state'] == 'complete' and not r['stale']: return r
    raise AssertionError(d.check_results)

try:
    d = cc.app.design()
    with d.batch('Plate', strict=True):
        d.param('width', '40 mm')
        s = d.sketch('Outline', 'XY')
        s.rect_center((0, 0), 'width', 20)
        d.extrude('Plate', s, 5)
    check('manager opens', cc.app.command('design_checks'))
    cc.app.wait(200)
    click('checks:new')
    cc.app.set_widget('check:name', 'Keep width')
    cc.app.set_widget('check:parameter', 'width')
    cc.app.set_widget('check:max', 50)
    click('check:save')
    check('GUI creates a saved requirement', len(d.checks) == 1 and d.checks[0]['max'] == 50, d.checks)
    click('checks:automatic')
    result = wait(d)
    check('automatic check passes', result['checks'][0]['status'] == 'pass', result)
    with d.batch('Oversize', strict=True):
        d.set(width='80 mm')
    result = wait(d)
    check('a failed requirement leaves the completed edit intact', result['checks'][0]['status'] == 'fail' and not d.errors, result)
    cc.app.wait(250)
    check('failure shown in manager', 'fail' in cc.app.widget_text('checks:list'), cc.app.widget_text('checks:list'))
    d.undo()
    check('undo reevaluates requirements', wait(d)['checks'][0]['status'] == 'pass')
    other = cc.Design('Second checks document')
    other.param('size', 5)
    other.add_check('Second requirement', 'parameter', parameter='size', max=10)
    other.info()
    cc.app.command('design_checks')
    cc.app.wait(300)
    check('manager follows explicitly selected document', 'Second requirement' in cc.app.widget_text('checks:list') and 'Keep width' not in cc.app.widget_text('checks:list'))
    click('checks:run')
    check('manual run works without automatic mode', wait(other)['checks'][0]['status'] == 'pass')
    cc.app.key('Escape', widget='designChecks')
except Exception:
    traceback.print_exc()
    check('ran through', False)
print('RESULT', json.dumps({'passed': sum(ok for _, ok in checks), 'total': len(checks), 'ok': all(ok for _, ok in checks)}), flush=True)
cc.app.quit()

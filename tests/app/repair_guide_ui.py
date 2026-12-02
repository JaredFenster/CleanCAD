import json
import time
import traceback
import cleancad as cc

checks = []
def check(name, ok):
    checks.append((name, bool(ok)))
    if not ok: print('FAILED', name, flush=True)

try:
    d = cc.app.design()
    with d.batch('Plate', strict=True):
        s = d.sketch('Outline', 'XY')
        s.rect_center((0, 0), 40, 20)
        d.extrude('Plate', s, 5)
    d.fillet('Round', d.edges().parallel('Z'), 1)
    d._op('param.set', name=d._feature('Plate')['data']['distance'], expression='0 mm')
    d.info()
    original = d._definition()
    check('guide opens', cc.app.command('repair_guide'))
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        cc.app.wait(100)
        if 'background' not in cc.app.widget_text('repair:status'): break
    check('guide identifies root', 'root failure' in cc.app.widget_text('repair:status'))
    check('shows failed extrude', 'Plate' in cc.app.widget_text('repair:features'))
    cc.app.mouse('click', 5, 5, widget='repair:edit')
    cc.app.wait(200)
    check('normal feature editor opens', cc.app.visible_widget('command:ok'))
    cc.app.set_widget('command:distance', '8 mm')
    cc.app.wait(300)
    check('preview has not committed the repair', d._definition() == original)
    cc.app.mouse('click', 5, 5, widget='command:ok')
    cc.app.wait(200)
    check('accepting the repair fixes downstream features', not d.errors)
    d.undo()
    check('the UI repair is undoable', bool(d.errors))
except Exception:
    traceback.print_exc()
    check('ran through', False)
print('RESULT', json.dumps({'passed': sum(ok for _, ok in checks), 'total': len(checks), 'ok': all(ok for _, ok in checks)}), flush=True)
cc.app.quit()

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
    with d.batch('Create plate', strict=True):
        d.param('w', '20 mm')
        s = d.sketch('Outline', 'XY')
        s.rect_center((0, 0), 'w', 10)
        d.extrude('Plate', s, 5)
    with d.batch('Resize', strict=True):
        d.set(w='40 mm')
    before = d.build_stats()
    check('command opens', cc.app.command('change_review'))
    deadline = time.monotonic() + 45
    while time.monotonic() < deadline:
        cc.app.wait(100)
        if 'Comparison ready' in cc.app.widget_text('review:status'): break
    check('background comparison completes', 'Comparison ready' in cc.app.widget_text('review:status'))
    check('changed parameter shown', '40 mm' in cc.app.widget_text('review:details'))
    check('review leaves current geometry alone', abs(d.bodies[0]['volume'] - 2000) < .01)
    cc.app.mouse('click', 5, 5, widget='review:restore')
    check('restore button restores the batch start', abs(d.bodies[0]['volume'] - 1000) < .01)
    d.undo()
    check('restoration is one undo step', abs(d.bodies[0]['volume'] - 2000) < .01)
    cc.app.key('Escape', widget='changeReview')
    d.set(w='30 mm')
    check('model remains editable', abs(d.bodies[0]['volume'] - 1500) < .01)
except Exception:
    traceback.print_exc()
    check('ran through', False)
print('RESULT', json.dumps({'passed': sum(ok for _, ok in checks), 'total': len(checks), 'ok': all(ok for _, ok in checks)}), flush=True)
cc.app.quit()

import json
import time
import traceback
import cleancad as cc

checks = []
def check(name, ok):
    checks.append((name, bool(ok)))
    if not ok: print('FAILED', name, flush=True)

def repair_ready():
    end = time.monotonic() + 20
    while time.monotonic() < end:
        cc.app.wait(100)
        if 'background' not in cc.app.widget_text('repair:status'): return
    raise AssertionError('repair report did not finish')

def failed_feature(d, name):
    s = d.sketch('Outline', 'XY')
    s.rect_center((0, 0), 10, 10)
    d.extrude(name, s, 5)
    d._op('param.set', name=d._feature(name)['data']['distance'], expression='0 mm')
    d.info()

try:
    a = cc.app.design()
    failed_feature(a, 'Only in A')
    a.checkpoint('A checkpoint')
    cc.app.command('change_review')
    cc.app.wait(250)
    check('review starts at A', cc.app.widget_text('review:checkpoint') == 'A checkpoint')
    b = cc.Design('Other document')
    failed_feature(b, 'Only in B')
    b.checkpoint('B checkpoint')
    cc.app.command('change_review')
    cc.app.wait(250)
    check('review follows command in B', cc.app.widget_text('review:checkpoint') == 'B checkpoint')
    cc.app.key('Escape', widget='changeReview')
    cc.app.show(a)
    cc.app.command('repair_guide')
    repair_ready()
    check('repair starts at A', 'Only in A' in cc.app.widget_text('repair:features'))
    cc.app.show(b)
    cc.app.command('repair_guide')
    repair_ready()
    text = cc.app.widget_text('repair:features')
    check('repair follows command in B', 'Only in B' in text and 'Only in A' not in text)
    cc.app.key('Escape', widget='repairGuide')
except Exception:
    traceback.print_exc()
    check('ran through', False)
print('RESULT', json.dumps({'passed': sum(ok for _, ok in checks), 'total': len(checks), 'ok': all(ok for _, ok in checks)}), flush=True)
cc.app.quit()

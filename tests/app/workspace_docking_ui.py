"""Forgiving split targets and returning tabs without interrupting the main editor."""
import json
import traceback
import cleancad as cc

checks = {}
def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print('CHECK', name, 'ok' if ok else 'FAILED', detail or '', flush=True)
def state(): return cc.app.ui_state()['workspace']
def tabs(): return json.loads(cc.app.widget_text('docTabs'))

try:
    a = cc.Design('Main work')
    a.param('width', 30)
    b = cc.Design('Detached work')
    b.param('length', 50)
    cc.app.command('move_to_new_window')
    detached = next(p for p in state()['panes'] if p['detached'])['id']
    cc.app.design(a.name)
    cc.app.command('extrude')
    check('main editor has an unfinished tool', cc.app.ui_state()['feature'])
    cc.app.post_input([dict(at=0, kind='close_window', pane=detached)])
    cc.app.wait(120)
    check('close returns tabs while main tool is open', len(state()['panes']) == 1, state())
    check('main editor keeps its tool and active document', cc.app.ui_state()['feature'] and cc.app.ui_state()['document']['name'] == a.name)
    check('unsaved returned document stays intact', b.params['length'] == 50)
    cc.app.key('Escape')
    selected = next(t for t in tabs() if b.name in t['text'])
    cc.app.post_input([dict(at=i*20, kind=kind, pane=0, widget='docTabs', x=selected['x'], y=selected['y']) for i,kind in enumerate(('press','release'))])
    cc.app.wait(40)
    cc.app.design(b.name)
    pane = state()['panes'][0]
    bar = pane['tabs_rect']; view = pane['view_rect']
    tab = next(t for t in tabs() if t['current'])
    cc.app.mouse('press', tab['x'], tab['y'], widget='docTabs')
    for label, nx, ny in [('left', .22, .5), ('right', .78, .5), ('top', .5, .20), ('bottom', .5, .80)]:
        x = view[0] + view[2]*nx - bar[0]; y = view[1] + view[3]*ny - bar[1]
        for _ in range(3):
            cc.app.mouse('drag', x, y, widget='docTabs')
            cc.app.wait(30)
        check('wide ' + label + ' target is stable under the preview', state()['drop'] == label, state())
    # The explicit centre target is far from the outer edge and easy to aim at.
    x = view[0] + view[2]/2 + min(116, max(72, view[2]//5)) + 6 - bar[0]
    y = view[1] + view[3]/2 - bar[1]
    cc.app.mouse('drag', x, y, widget='docTabs')
    check('centre Split right target works', state()['drop'] == 'right', state())
    cc.app.screenshot(__import__('os').path.join(__import__('os').environ['CLEANCAD_SHOTS'], 'docking-targets.png'), width=-1)
    cc.app.grab_panel('workspace:drop_target', __import__('os').path.join(__import__('os').environ['CLEANCAD_SHOTS'], 'docking-guide.png'))
    cc.app.mouse('release', x, y, widget='docTabs')
    cc.app.wait(100)
    check('centre target commits a split', len(state()['panes']) == 2, state())
    check('docking changes neither model', a.params['width'] == 30 and b.params['length'] == 50)
except Exception:
    traceback.print_exc()
    checks['ran to end'] = False
print('RESULT', json.dumps({'ok': all(checks.values()), 'checks': len(checks), 'failed': [k for k,v in checks.items() if not v]}), flush=True)
cc.app.quit()

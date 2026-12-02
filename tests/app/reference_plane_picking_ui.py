"""Real plane-field clicks through solids and source-sketch eyes while editing Extrude."""
import json
import os
from pathlib import Path
import time
import traceback
import cleancad as cc

checks, timings = {}, []
shots = Path(os.environ['CLEANCAD_SHOTS'])


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print('CHECK', name, bool(ok), '' if ok else detail, flush=True)


def values():
    return cc.app.ui_state()['feature_dialog']['values']


def field(name):
    cc.app.mouse('click', 5, 5, widget='command:'+name)
    cc.app.wait(40)


def candidate(p):
    return cc.app.pick_list(*cc.app.project(p), 'candidate')


def click(p):
    x, y = cc.app.project(p)
    cc.app.mouse('move', x, y)
    started = time.perf_counter()
    cc.app.mouse('click', x, y)
    timings.append((time.perf_counter()-started)*1000)
    cc.app.wait(80)


def eye(key):
    cc.app.expand_row('browser:tree', 'sketches')
    cc.app.post_input([dict(kind='press', widget='browser:tree', row=key, eye=True),
                       dict(kind='release', widget='browser:tree', row=key, eye=True, at=5)])
    cc.app.wait(100)


def edit(name):
    cell = next(c for c in json.loads(cc.app.widget_text('timeline'))['cells'] if c['name'] == name)
    cc.app.mouse('double', cell['x'], cell['y'], widget='timeline')
    cc.app.wait(150)


def has_sketch(p, sketch):
    return any(sketch.id in h.get('id', '') for h in cc.app.pick_list(*cc.app.project(p)))


try:
    d = cc.Design('Planes through solids')
    d.box('Block', 40, 40, 20)
    body = d.bodies[0]['id']
    cc.app.theme('dark')
    cc.app.view('top')
    cc.app.fit()
    cc.app.wait(100)
    cc.app.select([dict(kind='body', body=body)])
    cc.app.command('mirror')
    field('mirror_plane')
    p = (3, 4, 0)
    c = candidate(p)
    check('Mirror hover reaches origin plane through body', c and c[0].get('id') == 'origin:XY', c)
    click(p)
    check('Mirror click agrees with origin-plane hover', values().get('plane') == 'XY', values())
    cc.app.screenshot(str(shots/'mirror-origin-through-solid.png'))
    cc.app.key('Escape')
    cc.app.wait(100)
    check('closing plane field restores face picking', candidate(p)[0]['hit'] == 'face', candidate(p))

    d.plane('Far', base='XY', offset=5)
    d.plane('Near', base='XY', offset=10)
    near = d._feature('Near')['id']
    far = d._feature('Far')['id']
    cc.app.select([dict(kind='body', body=body)])
    cc.app.command('mirror')
    field('mirror_plane')
    p = (8, 7, 10)
    c = candidate(p)
    check('nearest overlapping plane wins through solid', c and c[0].get('id') == 'plane:'+near, c)
    click(p)
    check('nearest plane is actually assigned', values().get('plane') == near, values())
    for _ in range(3):
        field('mirror_plane')
        click(p)
        # A selected chip may toggle off; it must never silently take the plane behind it.
        check('repeat click never cycles to far plane '+str(_), values().get('plane') in (near, None), values())
    field('mirror_plane')
    others = cc.app.pick_list(*cc.app.project(p), 'other')
    check('Select Other retains both reference planes', all(any(h.get('id') == 'plane:'+fid for h in others) for fid in (near, far)), others)
    cc.app.hide('plane:'+near)
    check('hidden construction plane stops intercepting', candidate(p)[0].get('id') == 'plane:'+far, candidate(p))
    cc.app.key('Escape')
    cc.app.wait(100)
    check('ordinary face still wins over planes behind body', candidate(p)[0]['hit'] == 'face', candidate(p))
    cc.app.hide('plane:'+far)
    cc.app.select([])
    cc.app.command('create_sketch')
    c = candidate((3, 4, 0))
    check('new sketch can pick origin through body', c and c[0].get('id') == 'origin:XY', c)
    click((3, 4, 0))
    check('new sketch enters selected origin plane', bool(cc.app.ui_state()['sketch']))
    cc.app.key('Escape')
    cc.app.finish_sketch()
    cc.app.wait(100)

    f = cc.Design('Hidden extrude source')
    base = f.sketch('Base', 'XY')
    base.rect((0, 0), (40, 30))
    f.extrude('Block', base, 10)
    f.plane('High', base='XY', offset=30)
    source = f.sketch('Source', 'High')
    source.rect((10, 10), (20, 20))
    f.extrude('Boss', source, 5, op='new')
    cc.app.hide('plane:'+f._feature('High')['id'])
    cc.app.view('top')
    cc.app.fit()
    cc.app.wait(100)
    p = (15, 15, 30)
    check('consumed source initially hidden', not has_sketch(p, source))
    edit('Boss')
    check('editing temporarily shows source', has_sketch(p, source))
    cc.app.key('Escape')
    cc.app.wait(100)
    check('cancel restores previous source visibility', not has_sketch(p, source))
    edit('Boss')
    eye('sketch:'+source.id)
    check('one eye click overrides temporary source visibility', not has_sketch(p, source))
    cc.app.key('Escape')
    cc.app.wait(100)
    edit('Boss')
    cc.app.hide('sketches')
    check('hidden Sketches folder also hides tool source', not has_sketch(p, source))
    cc.app.show('sketch:'+source.id)
    check('explicit show restores tool source', has_sketch(p, source))
    eye('sketch:'+source.id)
    check('one native eye click hides source while editing', not has_sketch(p, source))
    cc.app.set_widget('command:extent_type', 'Up To Object')
    cc.app.key('F')  # Editing keeps the existing direction; explicitly extrude down to the block.
    cc.app.wait(100)
    field('object')
    c = candidate(p)
    check('Up To Object reaches body beneath hidden sketch', c and c[0]['hit'] == 'face' and abs(c[0]['point'][2]-10) < .01, c)
    click(p)
    check('hidden source cannot steal target click', values().get('extent') == 'to' and 'Face' in cc.app.widget_text('command:object'), values())
    check('edited extrusion retains chosen direction', values().get('flip') is True, values())
    cc.app.screenshot(str(shots/'extrude-hidden-source-target.png'))
    cc.app.key('Return')
    cc.app.wait(250)
    check('extrude commits to underlying face', not f.errors and abs(sum(b['volume'] for b in f.bodies)-14000) < .01, (f.errors, f.bodies))
    check('explicit source hide persists after tool', not has_sketch(p, source))
    check('all measured clicks finish under 250ms', max(timings) < 250, timings)
except Exception:
    traceback.print_exc()
    checks['completed'] = False
(shots/'picking-metrics.json').write_text(json.dumps(dict(click_ms=timings, max_click_ms=max(timings, default=0)), indent=2))
print('RESULT', json.dumps(dict(ok=all(checks.values()), checks=len(checks), failed=[k for k,v in checks.items() if not v])), flush=True)
cc.app.quit()

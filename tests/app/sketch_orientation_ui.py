"""Sketch entry keeps the viewed side and Z up, with nearby horizontal-plane quarter turns."""
import json
import math
import os
from pathlib import Path
import traceback
import cleancad as cc

checks = {}
shots = Path(os.environ['CLEANCAD_SHOTS'])


def check(name, value, detail=None):
    checks[name] = bool(value)
    print('CHECK', name, bool(value), '' if value else detail, flush=True)


def dot(a, b):
    return sum(x*y for x, y in zip(a, b))


def unit(a):
    length = math.sqrt(dot(a, a))
    return [x/length for x in a]


def basis():
    p = cc.app.project((0, 0, 0))
    axes = [cc.app.project(a) for a in ((20, 0, 0), (0, 20, 0), (0, 0, 20))]
    right = unit([a[0]-p[0] for a in axes])
    up = unit([p[1]-a[1] for a in axes])
    forward = [up[1]*right[2]-up[2]*right[1], up[2]*right[0]-up[0]*right[2], up[0]*right[1]-up[1]*right[0]]
    return right, up, forward


def turn_top():
    w, h = cc.app.view_size()
    cc.app.mouse('press', w*.5, h*.5, button='middle')
    cc.app.mouse('drag', w*.5+400, h*.5, button='middle')
    cc.app.mouse('release', w*.5+400, h*.5, button='middle')


try:
    d = cc.Design('Stable sketch orientation')
    vertical = d.plane('Vertical with sideways axes', type='three_points',
                       points=[(0, 0, 0), (0, 0, 20), (20, 0, 0)])
    tilted = d.plane('Tilted with sideways axes', type='three_points',
                     points=[(0, 0, 0), (10, 5, 20), (20, -10, 0)])
    inverted = d.plane('Inverted flat', base='XY', flip=True)
    shallow = d.plane('Almost flat', type='angle', base='XY', axis='Y', angle=.2)
    sketches = {}
    for name, plane in [('vertical', vertical), ('tilted', tilted), ('flat', 'XY'), ('inverted', inverted), ('shallow', shallow)]:
        s = d.sketch(name, plane)
        s.polyline((0, 0), (20, 0), (20, 10))
        sketches[name] = s
    cc.app.projection('orthographic')
    cc.app.theme('dark')
    for name, views in [('vertical', ('front', 'back')), ('tilted', ('front', 'back')),
                        ('flat', ('top', 'bottom')), ('inverted', ('top', 'bottom')), ('shallow', ('top', 'bottom'))]:
        for view in views:
            s = sketches[name]
            cc.app.view(view)
            if name in ('flat', 'inverted', 'shallow'):
                turn_top()
            before = basis()
            cc.app.edit_sketch(s)
            cc.app.wait(60)
            after = basis()
            frame = cc.app.ui_state()['sketch_editor']['frame']
            normal = s.frame['normal']
            tag = name+' from '+view
            check(tag+' stays on the nearer side', dot(before[2], after[2]) >= -1e-4, (before, after))
            check(tag+' is square-on', abs(dot(after[2], normal)) > .9999, (after, frame))
            if name in ('vertical', 'tilted'):
                check(tag+' has Z straight up', abs(after[0][2]) < .002 and after[1][2] > .1, after)
            else:
                check(tag+' avoids a half-turn', dot(before[1], after[1]) > .70, (before, after))
            cc.app.screenshot(str(shots/(name+'-'+view+'.png')))
            cc.app.finish_sketch()
            cc.app.edit_sketch(s)
            again = basis()
            check(tag+' is stable on reopening', dot(after[1], again[1]) > .9999 and dot(after[2], again[2]) > .9999)
            cc.app.finish_sketch()

    # Real sketch input still lands in the sketch's own coordinates after changing screen-up.
    s = sketches['vertical']
    count = len(s._data()['curves'])
    cc.app.view('front')
    cc.app.edit_sketch(s)
    for widget in ('keybind:navigation:look_at', 'keybind:sketch_palette:look_at'):
        cc.app.view('home')
        cc.app.mouse('click', 10, 10, widget=widget)
        cc.app.wait(1100)
        aligned = basis()
        check(widget+' restores square-on with Z up',
              abs(dot(aligned[2], s.frame['normal'])) > .9999 and abs(aligned[0][2]) < .002 and aligned[1][2] > .99,
              aligned)
    frame = s.frame
    cc.app.key('L')
    for u, v in ((-15, -12), (-5, -12)):
        world = [frame['origin'][i] + u*frame['x'][i] + v*frame['y'][i] for i in range(3)]
        x, y = cc.app.project(world)
        cc.app.mouse('move', x, y)
        cc.app.mouse('click', x, y)
    cc.app.key('Escape')
    cc.app.finish_sketch()
    check('drawing on the upright vertical sketch still creates a line', len(s._data()['curves']) == count+1)
except Exception:
    traceback.print_exc()
    checks['ran to the end'] = False
print('RESULT '+json.dumps(dict(ok=all(checks.values()), checks=len(checks), failed=[k for k,v in checks.items() if not v])))
cc.app.quit()

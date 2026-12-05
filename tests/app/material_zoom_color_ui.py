"""Orthographic finishes retain their color when zoom crosses the eye plane."""
import json
import math
import os
import traceback
from pathlib import Path

import cleancad as cc

folder = Path(os.environ['CLEANCAD_SHOTS'])
checks = {}
measurements = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print('CHECK', name, 'ok' if ok else 'FAILED', detail or '', flush=True)


def sample(name, zoom, point=None):
    cc.app.view('top', zoom=zoom)
    path = folder / (name + '.png')
    cc.app.screenshot(path)
    camera = cc.app.ui_state()['camera']
    # The middle of this planar face stays under the central orthographic ray.
    pixel = (.5, .5)
    if point:
        x, y = cc.app.project(point)
        w, h = cc.app.view_size()
        pixel = (x/w, y/h)
    color = cc.app.image_pixel(path, *pixel)
    eye_height = camera['target'][2] + camera['distance'] * math.sin(math.radians(camera['pitch']))
    row = {'zoom': zoom, 'eye_height': eye_height, 'color': color}
    print('SAMPLE', name, row, flush=True)
    return row


try:
    cc.app.markups()
    cc.app.theme(preset='carbon')
    d = cc.Design('Material eye-plane regression')
    s = d.sketch('Sloping face', 'XZ')
    s.polyline((-100, 0), (100, 0), (100, 200), (-100, 100), closed=True, hold=True)
    d.extrude('Wedge', s, 200)
    cc.app.hide('origin', 'construction', 'sketches')
    cc.app.command('action/display/visual_style/shaded')
    cc.app.mouse('move', 3, 3)
    cc.app.projection('orthographic')

    for finish, color, roughness, metallic in (
        ('polished_gold', '#c39857', .12, 1),
        ('polished_steel', '#b8bdc3', .18, 1),
        ('satin', '#405b86', .6, .2),
    ):
        d.appearance('Body1', color, roughness=roughness, metallic=metallic)
        rows = [sample(finish + '-' + str(zoom), zoom) for zoom in (1, 8, 12, 16, 24, 32)]
        measurements[finish] = rows
        check(finish + ': camera crosses the sampled surface', rows[0]['eye_height'] > 150 and rows[-1]['eye_height'] < 150, rows)
        spread = max(max(r['color'][channel] for r in rows) - min(r['color'][channel] for r in rows) for channel in range(3))
        check(finish + ': orthographic color is independent of zoom distance', spread <= 2, {'spread': spread})

    # Perspective keeps the actual view vector. Returning to orthographic must
    # restore the same color, including after recreating all graphics resources.
    d.appearance('Body1', '#b8bdc3', roughness=.18, metallic=1)
    cc.app.projection('perspective')
    perspective = sample('perspective', 1)
    check('perspective material remains visible', max(perspective['color'][:3]) > 30, perspective)
    far = sample('perspective-far', 1, (30, -100, 165))
    near = sample('perspective-near', 4, (30, -100, 165))
    check('perspective retains changing reflection angles', max(abs(a-b) for a,b in zip(far['color'], near['color'])) > 3, (far, near))
    cc.app.projection('orthographic')
    cc.app.reset_graphics()
    restored = sample('restored', 24)
    check('projection switch and graphics reset retain the finish', max(abs(a-b) for a,b in zip(restored['color'], measurements['polished_steel'][0]['color'])) <= 2, restored)
    d.save(folder / 'material-zoom-color.ccd')
    check('model remains valid', not d.errors)
except Exception:
    traceback.print_exc()
    checks['scenario completed'] = False

(folder / 'measurements.json').write_text(json.dumps(measurements, indent=2))
print('RESULT ' + json.dumps({'ok': all(checks.values()), 'checks': len(checks), 'failed': [k for k, v in checks.items() if not v]}), flush=True)
cc.app.quit()

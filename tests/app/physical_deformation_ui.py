"""Live fixed-length harness and spring force readout, with a bounded-motion benchmark."""
import json
import math
import os
from pathlib import Path
import statistics
import time
import traceback
import cleancad as cc
from cleancad import deformation as flex

checks, metrics = {}, {}
shots = Path(os.environ['CLEANCAD_SHOTS'])


def check(name, value):
    checks[name] = bool(value)
    print('CHECK', name, bool(value), flush=True)


def row(name):
    return next(r for r in cc.app.ui_state()['deformations'] if r['name'] == name)


try:
    d = cc.Design('Fixed material harness')
    base = d.component('Base')
    d.box('Base', 8, 8, 3)
    d.activate()
    moving = d.component('Slide')
    d.box('Slide', 8, 8, 3)
    d.activate()
    d.ground(base)
    d.as_built_joint('Actuator', 'slider', base, moving, origin=d.origin(point=(0, 0, 0), z=(1, 0, 0)))
    with d.batch('Harness', strict=True):
        for i in range(20):
            z = i*3
            flex.cable(d, 'Cable'+str(i), points=[(0, 0, z), flex.anchor((70, 0, z), occurrence=moving)],
                       diameter=.8, rest_length=100, samples=48)
        spring = flex.spring(d, 'Spring', start=(0, -12, 25), end=flex.anchor((50, -12, 25), occurrence=moving),
                             radius=3, wire_diameter=.8, turns=6, rest_length=80, stiffness=2, preload=5)
    cc.app.show(d)
    cc.app.theme('dark')
    cc.app.view('iso')
    cc.app.fit()
    cc.app.wait(100)
    for i in range(16):
        d.drive('Actuator', 10+i, commit=False)
        cc.app.wait(5)
    check('live cable has fixed analytic length', abs(row('Cable0')['analytic_length_mm']-100) < 1e-8)
    check('spring force follows solved joint position', abs(row('Spring')['physics']['force_N']-15) < 1e-8)
    before = cc.app.ui_state()
    definition, builds = d._definition(), d.build_stats()['features_built']
    times = []
    for i in range(180):
        started = time.perf_counter()
        d.drive('Actuator', 15 + 10*math.sin(i*.07), commit=False)
        times.append((time.perf_counter()-started)*1000)
    cc.app.wait(100)
    state = cc.app.ui_state()
    metrics = dict(envelopes=21, frames=180, median_drive_ms=statistics.median(times),
                   p95_drive_ms=sorted(times)[int(.95*(len(times)-1))], max_drive_ms=max(times),
                   native_sample_ms=sum(r.get('sample_ms', 0) for r in state['deformations']),
                   features_built=d.build_stats()['features_built']-builds,
                   view_frames=state['camera']['frames']-before['camera']['frames'],
                   stalls=[s for s in state['stalls']['recent'] if s['n'] > before['stalls']['count']])
    check('21 physical envelopes never rebuild during motion', metrics['features_built'] == 0 and definition == d._definition())
    check('motion has no 250ms window stall', not metrics['stalls'] and max(times) < 250)
    check('frames continue during motion', metrics['view_frames'] > 2)
    check('all live cable lengths remain fixed', all(abs(r['analytic_length_mm']-100) < 1e-7 and r['physics']['valid']
                                                   for r in state['deformations'] if r['name'].startswith('Cable')))
    cc.app.screenshot(str(shots/'fixed-length-harness.png'))
    d.drive('Actuator', 40, commit=False)
    cc.app.wait(50)
    check('impossible live pose reports overstretch visibly', row('Cable0')['visible'] and
          not row('Cable0')['physics']['valid'] and row('Cable0')['physics']['extension_mm'] > 9.99)
    d.revert_position()
    cc.app.wait(50)
    check('revert restores feasible cable and force', row('Cable0')['physics']['valid'] and
          abs(row('Spring')['physics']['force_N']-65) < 1e-7)
    d.lock_joint('Actuator')
    try:
        d.drive('Actuator', 5, commit=False)
        check('locked joint keeps physical envelopes fixed', False)
    except cc.OpError:
        check('locked joint keeps physical envelopes fixed', abs(row('Spring')['span_mm']-50) < 1e-7)
    cc.app.close(d, answer='discard')
except Exception:
    traceback.print_exc()
    checks['exception'] = False
(shots/'physical-deformation-metrics.json').write_text(json.dumps(metrics, indent=2), encoding='utf-8')
print('RESULT', json.dumps(dict(ok=all(checks.values()), checks=checks, metrics=metrics)), flush=True)
cc.app.quit()

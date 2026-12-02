"""Real display modes, shared navigation/timeline actions and sketch grid snapping."""
import json
import os
import sys
import traceback
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import cleancad as cc
from view_pixels import capture_model_pixels

checks = {}
shots = Path(os.environ['CLEANCAD_SHOTS'])


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print('CHECK', name, 'ok' if ok else 'FAILED', '' if ok else repr(detail), flush=True)


def style(mode):
    labels = {'shaded': 'shaded', 'hidden_edges': 'shaded_with_hidden_edges',
              'visible_edges': 'shaded_with_visible_edges_only', 'wireframe': 'wireframe'}
    action = 'action/display/visual_style/' + labels[mode]
    check(mode + ' action runs', cc.app.command(action))
    cc.app.wait(80)
    check(mode + ' applied', cc.app.ui_state()['visual_style'] == mode)
    return capture_model_pixels(shots / (mode + '.bmp'))[-1]


def menu_click(menu, label):
    cc.app.mouse('popup', 450, 200, widget=menu)
    cc.app.wait(30)
    entries = json.loads(cc.app.widget_text(menu))['entries']
    item = next(e for e in entries if e['text'] == label)
    check(label + ' is enabled in ' + menu, item['enabled'], item)
    cc.app.mouse('click', item['x'], item['y'], widget=menu)
    cc.app.wait(30)


try:
    d = cc.Design('Display controls')
    d.box('Block', length=28, width=22, height=20)
    arm = d.component('Arm')
    d.cylinder('Pin', diameter=12, height=30, center=(35, 0))
    d.activate()
    cc.app.hide('sketches')
    cc.app.command('layout_grid')
    cc.app.view('iso')
    cc.app.mouse('move', 3, 3)
    before = d.build_stats()['features_built']
    undo = d._doc.undo_depth
    pixels = {mode: style(mode) for mode in ('visible_edges', 'shaded', 'hidden_edges', 'wireframe')}
    check('all four modes draw different model pixels', len(set(pixels.values())) == 4)
    check('wireframe omits solid triangles', cc.app.ui_state()['frame_stats']['triangles'] == 0)
    check('wireframe still permits model picks', cc.app.pick(*cc.app.project((0, 0, 20))) is not None)
    style('visible_edges')
    menu_click('display:visual_style', 'Shaded')
    check('actual visual style menu changes rendering', cc.app.ui_state()['visual_style'] == 'shaded')
    style('visible_edges')
    menu_click('timeline:settings', 'Display Component Colors')
    check('component colors enabled', cc.app.ui_state()['component_colors'])
    colored = capture_model_pixels(shots / 'component-colors.bmp')[-1]
    check('component colors change rendered bodies', colored != pixels['visible_edges'])
    cc.app.command('display_component_colors')
    check('component colors disabled', not cc.app.ui_state()['component_colors'])
    check('display changes neither rebuild nor add undo', d.build_stats()['features_built'] == before and d._doc.undo_depth == undo)
    check('solid environment action runs', cc.app.command('action/display/environment/solid_background'))
    cc.app.theme('light')
    cc.app.wait(60)
    solid = capture_model_pixels(shots / 'solid-environment.bmp')[-1]
    check('photo booth action runs', cc.app.command('action/display/environment/photo_booth'))
    cc.app.wait(60)
    booth = capture_model_pixels(shots / 'photo-booth.bmp')[-1]
    check('environments render differently after theme change', solid != booth)
    specs = cc.app.command_specs()
    check('one functioning grid snap action', [s['id'] for s in specs if s['label'] == 'Snap to Grid'] == ['snap_to_grid'])
    check('no disabled component color duplicate', all(s['enabled'] for s in specs if s['label'] == 'Display Component Colors'))
    menu_click('nav:grid', 'Snap to Grid')
    check('navigation grid menu shares the working toggle', not cc.app.ui_state()['snap_to_grid'])
    cc.app.command('snap_to_grid')

    sketch = d.sketch('Grid test', 'XY')
    cc.app.edit_sketch(sketch)
    cc.app.command('point')
    cc.app.mouse('move', *cc.app.project((13.37, 17.29, 0)))
    cc.app.wait(40)
    snap = cc.app.ui_state()['sketch_editor']['snap']
    check('grid snapping works when enabled', snap and snap['grid'], snap)
    cc.app.command('snap_to_grid')
    cc.app.mouse('move', *cc.app.project((-17.23, 11.81, 0)))
    cc.app.wait(40)
    snap = cc.app.ui_state()['sketch_editor']['snap']
    check('grid toggle changes actual sketch placement', snap and not snap['grid'], snap)
    cc.app.finish_sketch()
    cc.app.edit_sketch(sketch)
    check('snap preference survives sketch reentry', not cc.app.ui_state()['snap_to_grid'])
    cc.app.finish_sketch()

    # Many distinct objects exercise the renderer's combined assembly buffers as well as individual meshes.
    d = cc.Design('Batched display controls')
    with d.batch():
        for i in range(80):
            d.box('Block%d' % i, length=7, width=7, height=5 + i % 3, center=((i % 10) * 11, (i // 10) * 11))
    cc.app.view('iso')
    cc.app.mouse('move', 3, 3)
    cc.app.wait(200)
    frames = {mode: style(mode) for mode in ('visible_edges', 'shaded', 'hidden_edges', 'wireframe')}
    check('batched objects exercise combined buffers', cc.app.ui_state()['frame_stats']['batched_objects'] > 0)
    check('all modes work on combined buffers', len(set(frames.values())) == 4)
    style('visible_edges')
except Exception:
    traceback.print_exc()
    checks['ran to completion'] = False

print('RESULT ' + json.dumps({'ok': all(checks.values()), 'checks': len(checks),
                             'failed': [k for k, v in checks.items() if not v]}), flush=True)
cc.app.quit()

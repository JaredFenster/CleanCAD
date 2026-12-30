"""Compact toolbar, live panel placement and context pointers; no model operations for UI preferences."""
import json
import os
import traceback
import cleancad as cc

checks = {}
def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print('CHECK', name, 'ok' if ok else 'FAILED', '' if detail is None else repr(detail), flush=True)

def shot(name):
    if os.environ.get('CLEANCAD_SHOTS'):
        cc.app.screenshot(os.path.join(os.environ['CLEANCAD_SHOTS'], name + '.png'), -1)

def options(**values):
    cc.app.preferences('Interface')
    for key, value in values.items():
        cc.app.set_widget('interface:' + key, value)
    cc.app.key('Escape', widget='preferences')
    cc.app.wait(60)

try:
    d = cc.Design('Precision bracket')
    d.box('Base plate', length=60, width=42, height=8)
    d.box('Upright', length=12, width=42, height=32, center=(-24, 0), op='join')
    for y in (-12, 12):
        d.cylinder('Mount ' + str(y), diameter=7, height=8, center=(12, y), op='cut')
    d.errors
    cc.app.hide('origin')
    cc.app.view('iso')
    cc.app.theme('light', body='steel', accent='blue', usage='cad')
    cc.app.wait(100)
    undo, builds = d._doc.undo_depth, d.build_stats()['features_built']
    check('compact default', cc.app.ui_state()['interface']['icon_size'] == 24)
    check('labeled tools by default', cc.app.ui_state()['interface']['labels'])
    shot('01-workbench-light')
    heights = []
    for size in (20, 24, 28, 32):
        options(icon_size=str(size) + ' px')
        check('size ' + str(size), cc.app.ui_state()['interface']['icon_size'] == size)
        heights.append(cc.app.widget_rect('ribbon:extrude')[3])
    check('buttons track icon size', heights == sorted(set(heights)), heights)
    options(icon_size='24 px', labels=False)
    compact = cc.app.widget_rect('ribbon:extrude')
    options(labels=True)
    labeled = cc.app.widget_rect('ribbon:extrude')
    check('label toggle changes button height', compact[3] < labeled[3], (compact, labeled))

    cc.app.command('fillet')
    cc.app.wait(60)
    check('feature command opens', cc.app.ui_state()['feature'])
    browser = cc.app.widget_rect('browser:panel')
    header = cc.app.widget_rect('command:header')
    check('Workbench properties below browser', abs(header[0] - browser[0]) < 5 and header[1] >= browser[1] + browser[3], (browser, header))
    cc.app.mouse('click', 9, 9, widget='browser:collapse')
    cc.app.wait(60)
    folded = cc.app.widget_rect('browser:panel')
    moved = cc.app.widget_rect('command:header')
    check('collapsed browser gives the command its space', 20 <= folded[3] < 60 and
          abs(moved[1] - folded[1] - folded[3]) < 3, (folded, moved))
    cc.app.mouse('click', 9, 9, widget='browser:collapse')
    cc.app.wait(60)
    check('expanding the browser restores the command position', cc.app.widget_rect('command:header') == header)
    shot('02-workbench-command')
    options(layout='Precision — properties on the right')
    browser, header = cc.app.widget_rect('browser:panel'), cc.app.widget_rect('command:header')
    check('Precision properties on right', header[0] > browser[0] + browser[2] and abs(header[1] - browser[1]) < 5, (browser, header))
    check('layout switch keeps command open', cc.app.ui_state()['feature'])
    cc.app.mouse('move', 650, 250)
    check('feature pointer cue', cc.app.ui_state()['interface']['cursor_hint'] == 'tool:fillet', cc.app.ui_state()['interface'])
    shot('03-precision-command')
    cc.app.key('Escape')
    check('Escape closes command', not cc.app.ui_state()['feature'])
    for tool in ('orbit', 'pan', 'zoom'):
        cc.app.command('navigation_' + tool)
        check(tool + ' cursor', cc.app.ui_state()['interface']['cursor_hint'] == tool)
        cc.app.key('Escape')
    cc.app.command('navigation_orbit')
    cc.app.mouse('press', 700, 300, button='middle', modifiers='ctrl')
    cc.app.mouse('drag', 715, 300, button='middle', modifiers='ctrl')
    check('middle-button pan overrides armed Orbit cursor', cc.app.ui_state()['interface']['cursor_hint'] == 'pan')
    cc.app.mouse('release', 715, 300, button='middle', modifiers='ctrl')
    check('releasing pan restores armed Orbit cursor', cc.app.ui_state()['interface']['cursor_hint'] == 'orbit')
    cc.app.key('Escape')
    cc.app.view('top')
    cc.app.mouse('move', *cc.app.project((10, 5, 8)))
    check('face pointer cue', cc.app.ui_state()['interface']['cursor_hint'] == 'face', cc.app.ui_state()['interface'])
    options(cursor_badges=False)
    check('cursor cues can be disabled', not cc.app.ui_state()['interface']['cursor_badges'])
    options(cursor_badges=True, layout='Workbench — properties below the browser')
    cc.app.theme('dark')
    cc.app.view('iso')
    cc.app.wait(80)
    shot('04-workbench-dark')
    check('interface changes do not add undo steps', d._doc.undo_depth == undo)
    check('interface changes do not rebuild geometry', d.build_stats()['features_built'] == builds, (builds, d.build_stats()))
except Exception:
    traceback.print_exc()
    check('no exception', False)
print('RESULT', json.dumps({'checks': checks, 'ok': all(checks.values())}), flush=True)
cc.app.quit()

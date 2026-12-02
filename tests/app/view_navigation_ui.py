"""Navigation buttons and four independent, editable views of one live document."""
import json
import math
import os
import traceback
from pathlib import Path

import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print('CHECK', name, 'ok' if ok else 'FAILED', '' if ok else repr(detail), flush=True)


def drag(x, y, dx, dy, button='left', widget=None):
    kw = {'button': button}
    if widget:
        kw['widget'] = widget
    cc.app.mouse('press', x, y, **kw)
    for i in range(1, 5):
        cc.app.mouse('drag', x + dx * i / 4, y + dy * i / 4, **kw)
    cc.app.mouse('release', x + dx, y + dy, **kw)
    cc.app.wait(50)


def menu(label):
    cc.app.mouse('popup', 450, 200, widget='nav:viewports')
    cc.app.wait(30)
    item = next(e for e in json.loads(cc.app.widget_text('nav:viewports'))['entries'] if e['text'] == label)
    check(label + ' menu enabled', item['enabled'])
    cc.app.mouse('click', item['x'], item['y'], widget='nav:viewports')
    cc.app.wait(120)


try:
    d = cc.Design('View navigation')
    d.box('Block', length=40, width=30, height=20)
    cc.app.hide('origin')
    cc.app.view('iso')
    cc.app.wait(80)
    undo = d._doc.undo_depth
    builds = d.build_stats()['features_built']
    for mode in ('orbit', 'pan', 'zoom'):
        cc.app.mouse('click', 6, 6, widget='keybind:navigation:' + mode)
        check(mode + ' saved button target still works', cc.app.ui_state()['navigation_tool'] == mode)
        cc.app.key('Escape')
        cc.app.view('iso')
        before = cc.app.ui_state()['camera']
        check(mode + ' command runs', cc.app.command('navigation_' + mode))
        check(mode + ' armed', cc.app.ui_state()['navigation_tool'] == mode)
        x, y = cc.app.project((12, 8, 20))
        drag(x, y, 75, -45)
        after = cc.app.ui_state()['camera']
        if mode == 'orbit':
            moved = abs(before['yaw'] - after['yaw']) > 10
        elif mode == 'pan':
            moved = math.dist(before['target'], after['target']) > 2 and abs(before['yaw'] - after['yaw']) < .01
        else:
            moved = abs(before['distance'] - after['distance']) > 2
        check(mode + ' left drag navigates', moved, (before, after))
        check(mode + ' does not select geometry', not cc.app.selection())
        cc.app.key('Escape')
        check(mode + ' Escape restores selection', cc.app.ui_state()['navigation_tool'] == 'select')

    cc.app.view('iso')
    menu('Multiple Views')
    state = cc.app.ui_state()
    check('four visible rendering panes', state['multiple_views'] and len(state['view_panes']) == 4 and
          all(p['rect'][2] > 100 and p['rect'][3] > 100 and p['frames'] > 0 for p in state['view_panes']), state['view_panes'])
    check('four different initial directions', len({(round(p['yaw']), round(p['pitch'])) for p in state['view_panes']}) == 4)
    check('all panes share the model', all(p['objects'] == 1 for p in state['view_panes']))
    for i in range(1, 4):
        cc.app.command('activate_view_' + str(i + 1))
        cc.app.view('iso')
        pos = cc.app.project((12, 8, 20))
        cc.app.command('activate_view_1')
        cc.app.select([])
        cc.app.mouse('click', *pos, widget='viewpane:' + str(i))
        cc.app.wait(60)
        check('click activates pane ' + str(i), cc.app.ui_state()['active_view'] == i)
        check('first click picks in pane ' + str(i), bool(cc.app.selection()), cc.app.selection())
    cc.app.select([])
    before = cc.app.ui_state()['view_panes']
    cc.app.command('navigation_orbit')
    x, y = cc.app.project((12, 8, 20))
    drag(x, y, 70, 15, widget='viewpane:3')
    after = cc.app.ui_state()['view_panes']
    check('active pane orbits independently', abs(after[3]['yaw'] - before[3]['yaw']) > 10 and
          all(abs(after[i]['yaw'] - before[i]['yaw']) < .01 for i in range(3)), (before, after, [x, y]))
    cc.app.key('Escape')
    check('view tools and layouts neither rebuild nor add undo', d._doc.undo_depth == undo and d.build_stats()['features_built'] == builds)

    # A feature dialog keeps its pick/input connection after activation of another pane.
    cc.app.command('box')
    cc.app.command('activate_view_2')
    check('feature dialog remains open in another pane', cc.app.widget_rect('command:length') is not None)
    if cc.app.visible_widget('command:value_box'):
        box = cc.app.widget_rect('command:value_box')
        pane = cc.app.ui_state()['view_panes'][1]['rect']
        check('on-model value box follows active pane', 0 <= box[0] < pane[2] and 0 <= box[1] < pane[3], (box, pane))
    cc.app.set_widget('command:length', '12 mm')
    cc.app.key('Escape')
    d.box('Second', length=8, width=8, height=8, center=(45, 0))
    cc.app.wait(120)
    check('model edits reach every pane', all(p['objects'] == 2 for p in cc.app.ui_state()['view_panes']))
    cc.app.screenshot(str(Path(os.environ['CLEANCAD_SHOTS']) / 'four-views.png'))
    active_camera = cc.app.ui_state()['camera']
    menu('Single View')
    state = cc.app.ui_state()
    check('single view restores full canvas', not state['multiple_views'] and len(state['view_panes']) == 1 and cc.app.view_size()[0] > 800)
    check('single view keeps active camera direction', abs(state['camera']['yaw'] - active_camera['yaw']) < .01)
    for _ in range(3):
        cc.app.command('multiple_views')
        cc.app.command('single_view')
    cc.app.key('F6')
    check('repeated layouts remain usable', len(cc.app.ui_state()['view_panes']) == 1)
    part_path = Path(os.environ['CLEANCAD_SHOTS']) / 'two-bodies.ccp'
    d.save(str(part_path))
    a = cc.Design('Pane assembly', kind='assembly')
    a.insert_design(str(part_path), grounded=True)
    cc.app.command('multiple_views')
    cc.app.view('iso')
    cc.app.wait(150)
    cc.app.mouse('click', *cc.app.project((12, 8, 20)))
    cc.app.wait(100)
    check('assembly click selects the part', len(cc.app.selection()) == 2, cc.app.selection())
    cc.app.command('activate_view_2')
    cc.app.wait(100)
    check('changing panes retains part selection without measuring its bodies', len(cc.app.selection()) == 2 and
          not cc.app.widget_text('measure:quick'), cc.app.widget_text('measure:quick'))
    cc.app.command('single_view')
except Exception:
    traceback.print_exc()
    checks['ran to completion'] = False

print('RESULT ' + json.dumps({'ok': all(checks.values()), 'checks': len(checks),
                             'failed': [k for k, v in checks.items() if not v]}), flush=True)
cc.app.quit()

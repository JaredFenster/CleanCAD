"""A gesture that activates another native view must stay in that pane, including its double-click and drag."""
import json
import os
import traceback
from pathlib import Path
import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print('CHECK', name, 'ok' if ok else 'FAILED', '' if ok else repr(detail), flush=True)


try:
    p = cc.Design('Two body part')
    p.box('One', length=30, width=30, height=10)
    p.box('Two', length=8, width=8, height=8, center=(40, 0))
    path = Path(os.environ['CLEANCAD_SHOTS']) / 'two-bodies.ccp'
    p.save(str(path))
    a = cc.Design('Pane gestures', kind='assembly')
    a.insert_design(str(path), grounded=True)
    cc.app.command('multiple_views')
    cc.app.command('activate_view_4')
    cc.app.view('top')
    pos = cc.app.project((4, 6, 10))
    cc.app.command('activate_view_1')
    cc.app.wait(120)
    cc.app.mouse('double', *pos, widget='viewpane:3')
    cc.app.wait(30)
    check('double-click stays in the newly activated pane', cc.app.ui_state()['active_view'] == 3)
    check('double-click selects one body', len(cc.app.selection()) == 1, cc.app.selection())

    cc.app.command('activate_view_1')
    cc.app.select([])
    cc.app.mouse('click', *pos, widget='viewpane:3')
    check('first click selects the whole part', len(cc.app.selection()) == 2, cc.app.selection())
    part = cc.app.selection()
    # Native platforms can deliver two presses instead of a double-click when the first press changes the window handle.
    cc.app.mouse('click', *pos, widget='viewpane:3')
    check('second press across activation completes the double-click', len(cc.app.selection()) == 1, cc.app.selection())
    body = cc.app.selection()[0]
    cc.app.command('activate_view_1')
    cc.app.select([body])
    cc.app.mouse('double', *pos, widget='viewpane:3', modifiers='ctrl')
    check('Ctrl double-click toggles at body level across panes', not cc.app.selection(), cc.app.selection())
    cc.app.command('activate_view_1')
    cc.app.select([row for row in part if row['body'] != body['body']])
    cc.app.mouse('double', *pos, widget='viewpane:3', modifiers='shift')
    check('Shift double-click adds at body level across panes', len(cc.app.selection()) == 2, cc.app.selection())

    d = cc.Design('Pane feature editor')
    s = d.sketch('Circle', 'XY')
    s.circle((0, 0), d=10)
    cc.app.edit_sketch(s)
    cc.app.command('extrude')
    cc.app.command('activate_view_4')
    cc.app.view('iso')
    cc.app.wait(80)
    check('extrude has an on-model value editor', cc.app.visible_widget('command:value_box'))
    box = cc.app.widget_rect('command:value_box')
    width, height = cc.app.view_size()
    check('value editor coordinates belong to the active pane', 0 <= box[0] < width and 0 <= box[1] < height, (box, width, height))
    cc.app.set_widget('command:distance', '7 mm')
    cc.app.mouse('click', 8, 8, widget='command:ok')
    cc.app.finish_sketch()
    check('feature builds after switching its pane', len(d.bodies) == 1 and abs(d.measure(d.bodies[0]['id'])['volume'] - 175 * 3.141592653589793) < 1e-4)
    cc.app.command('single_view')
except Exception:
    traceback.print_exc()
    checks['ran to completion'] = False
print('RESULT ' + json.dumps({'ok': all(checks.values()), 'checks': len(checks),
                             'failed': [k for k, v in checks.items() if not v]}), flush=True)
cc.app.quit()

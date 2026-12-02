"""Native Pierce command, both pick orders, preselection, conflict and history."""
import json
import os
import traceback
import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print('CHECK', name, 'ok' if ok else 'FAILED', '' if ok else repr(detail), flush=True)


def editor():
    return cc.app.ui_state().get('sketch_editor', {})


def click(point):
    x, y = cc.app.project(point)
    cc.app.mouse('move', x, y)
    cc.app.mouse('click', x, y)
    cc.app.wait(250)


def near(a, b):
    return all(abs(x-y) < 1e-6 for x, y in zip(a, b))


try:
    d = cc.Design('Pierce interaction')
    source = d.sketch('Guide', 'XZ')
    line = source.line((4, -10), (12, 10))
    target = d.sketch('Profile', 'XY')
    first = target.point((6, 3))
    second = target.point((16, 5))
    fixed = target.point((11, 6))
    target.fix(fixed)
    cc.app.show('sketch:'+source.id)
    cc.app.edit_sketch(target)
    cc.app.view('top'); cc.app.fit(); cc.app.wait(350)

    cc.app.command('pierce')
    check('Pierce command is available', 'pierce' in cc.app.widget_text('prompt:text').lower())
    click((6, 3, 0))
    check('point selected first', editor().get('pierce_point') == first, editor())
    click((6, 0, -5))
    relations = [k for k in target._data()['constraints'] if k['type'] == 'pierce']
    check('point then curve adds relation', len(relations) == 1, target._data())
    check('point moves to true crossing', near(target.points[first], (8, 0)), target.points)
    check('completed picks clear', editor().get('pierce_point') == '' and editor().get('pierce_source') is None)
    check('Pierce removes two degrees of freedom', target.status()['dof'] == 2, target.status())
    cc.app.screenshot(os.path.join(os.environ.get('CLEANCAD_SHOTS', '.'), 'pierce_relation.png'))

    click((6, 0, -5))
    check('curve selected first', (editor().get('pierce_source') or {}).get('sketch') == source.id, editor())
    click((16, 5, 0))
    check('curve then point adds relation', len([k for k in target._data()['constraints'] if k['type'] == 'pierce']) == 2)
    check('second point reaches crossing', near(target.points[second], (8, 0)), target.points)
    d.undo(); cc.app.wait(200)
    check('undo restores free point', near(target.points[second], (16, 5)), target.points)
    d.redo(); cc.app.wait(200)
    check('redo restores Pierce', near(target.points[second], (8, 0)), target.points)

    cc.app.key('Escape')
    cc.app.sketch_tool('select')
    click((11, 6, 0))
    cc.app.sketch_tool('pierce')
    check('preselected point is retained', editor().get('pierce_point') == fixed, editor())
    count = len(target._data()['constraints'])
    click((6, 0, -5))
    check('conflict refuses added relation', len(target._data()['constraints']) == count)
    check('conflict preserves fixed point', near(target.points[fixed], (11, 6)))
    check('conflict is explained', 'conflict' in cc.app.widget_text('prompt:text').lower(), cc.app.widget_text('prompt:text'))
    cc.app.key('Escape')
    check('Escape clears pending source', editor().get('pierce_source') is None)
    cc.app.finish_sketch()
    source.translate([line], (2, 0))
    check('upstream edit updates both relations', near(target.points[first], (10, 0)) and near(target.points[second], (10, 0)))
    check('finished model is valid', not d.errors, d.errors)
    d.save(os.path.join(os.environ.get('CLEANCAD_SHOTS', '.'), 'pierce_ui.ccd'))
except Exception:
    traceback.print_exc()
    checks['ran to end'] = False

print('RESULT '+json.dumps({'ok': all(checks.values()), 'checks': len(checks),
                           'failed': [k for k, v in checks.items() if not v]}), flush=True)
cc.app.quit()

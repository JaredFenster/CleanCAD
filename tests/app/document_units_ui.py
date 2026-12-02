"""Document length units change UI values and bare input, without rescaling existing geometry."""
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


def click_widget(name):
    cc.app.mouse('click', 8, 8, widget=name)
    cc.app.wait(40)


try:
    d = cc.Design('Document units')
    d.box('Original', length=25.4, width=25.4, height=25.4)
    d.param('width', '25.4 mm')
    cc.app.view('iso')
    before = d.measure(d.bodies[0]['id'])['volume']
    builds = d.build_stats()['features_built']
    undo = d._doc.undo_depth
    check('legacy default is millimetres', d.display_units == 'mm')
    check('settings opens without blocking the script', cc.app.command('document_settings'))
    cc.app.set_widget('document_settings:units', 'Inch (in)')
    cc.app.set_widget('document_settings:name', 'Inches')
    click_widget('document_settings:ok')
    check('settings changes name and units', d.display_units == 'in' and d.name == 'Inches', (d.display_units, d.name))
    check('one undo step and no feature rebuild', d._doc.undo_depth == undo + 1 and d.build_stats()['features_built'] == builds)
    check('existing geometry keeps its physical size', abs(d.measure(d.bodies[0]['id'])['volume'] - before) < 1e-6)
    d.undo()
    check('undo restores name and units together', d.display_units == 'mm' and d.name == 'Document units')
    d.redo()
    check('redo restores units', d.display_units == 'in')
    cc.app.command('document_settings')
    cc.app.set_widget('document_settings:units', 'Foot (ft)')
    click_widget('document_settings:cancel')
    check('cancel does not change units', d.display_units == 'in')

    # A bare number and a numeric fraction use inches; an explicit unit keeps its own meaning.
    cc.app.command('box')
    for key, value in [('length', '1'), ('width', '2'), ('height', '1/2')]:
        cc.app.set_widget('command:' + key, value)
    click_widget('command:ok')
    cc.app.wait(80)
    added = d.bodies[-1]
    size = [hi - lo for lo, hi in zip(*added['bbox'])]
    check('feature inputs use chosen units, including fractions', all(abs(a - b) < 1e-5 for a, b in zip(size, [25.4, 50.8, 12.7])), size)
    cc.app.select([{'body': added['id'], 'kind': 'body'}])
    cc.app.wait(150)
    quick = cc.app.widget_text('measure:quick')
    check('quick measure converts volume to cubic inches', '1.000 in' in quick, quick)

    cc.app.command('change_parameters')
    rows = cc.app.widget_text('params:tree')
    check('parameter table shows converted value and unit', '1.000000 in' in rows, rows)
    cc.app.key('Escape')
    cc.app.command('measure')
    cc.app.set_widget('measure:filter', 'Body')
    cc.app.view('top')
    cc.app.mouse('click', *cc.app.project((0, 18, 12.7)))
    cc.app.wait(80)
    measure = cc.app.widget_text('measure:selection1')
    check('measure tool converts length area and volume', 'in' in measure and '1.000' in measure, measure)
    click_widget('measure:close')

    sketch = d.sketch('Inch dimension', 'XY')
    line = sketch.line((60, 0), (85.4, 0))
    sketch.horizontal(line)
    dim_param = sketch.length(line, '25.4 mm')
    dim = next(x['id'] for x in sketch._data()['dimensions'] if x.get('value') == dim_param)
    cc.app.edit_sketch(sketch)
    x, y = cc.app.dimension_label(dim)
    cc.app.mouse('double', x, y)
    cc.app.wait(100)
    cc.app.type('2')
    cc.app.key('Return')
    cc.app.wait(100)
    points = sketch.points
    check('sketch dimension accepts bare inches', abs(math.dist(sketch._position(line.p0), sketch._position(line.p1)) - 50.8) < 1e-4, points)
    cc.app.finish_sketch()
    path = Path(os.environ['CLEANCAD_SHOTS']) / 'inch-part.ccp'
    d.save(str(path))
    reopened = cc.open(str(path))
    check('units survive save and reopen', reopened.display_units == 'in')
    for unit in ('mm', 'cm', 'm', 'ft', 'in'):
        reopened.display_units = unit
        check('Python selects ' + unit, reopened.display_units == unit)
    try:
        reopened.display_units = 'bogus'
        check('invalid units rejected', False)
    except ValueError:
        check('invalid units rejected', reopened.display_units == 'in')
    other = cc.Design('Metric default')
    check('new documents retain their own unit setting', other.display_units == 'mm' and reopened.display_units == 'in')
except Exception:
    traceback.print_exc()
    checks['ran to completion'] = False

print('RESULT ' + json.dumps({'ok': all(checks.values()), 'checks': len(checks),
                             'failed': [k for k, v in checks.items() if not v]}), flush=True)
cc.app.quit()

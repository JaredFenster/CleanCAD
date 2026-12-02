"""Native curve tables, reusable paths, guided-loft editing and sketch length commands."""
import json
import math
import os
import traceback
import cleancad as cc

checks = {}
shots = os.environ.get('CLEANCAD_SHOTS', '.')


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print('CHECK', name, 'ok' if ok else 'FAILED', '' if ok else repr(detail)[:1500], flush=True)


def state():
    return cc.app.ui_state().get('feature_dialog') or {}


def button(name):
    rect = cc.app.widget_rect('command:'+name)
    cc.app.mouse('click', rect[2]/2, rect[3]/2, widget='command:'+name)
    cc.app.wait(200)


def click(x, y, z=0):
    px, py = cc.app.project((x, y, z))
    cc.app.mouse('move', px, py)
    cc.app.mouse('click', px, py)
    cc.app.wait(200)


def data(d, name):
    return next(f['data'] for f in json.loads(d._doc.definition_json())['features'] if f['name'] == name)


def edit(d, name):
    index = [t[0] for t in d.timeline()].index(name)
    cc.app.mouse('double', 20+30*index, 18, widget='timeline')
    cc.app.wait(600)


def run():
    d = cc.Design('Curve controls dialogs')
    for command, title in [('composite_curve', 'Composite Curve'), ('curve_through_xyz', 'Curve Through XYZ Points'),
                           ('curve_through_points', 'Curve Through Reference Points')]:
        cc.app.command(command); cc.app.wait(300)
        check(command+' opens', state().get('title') == title, state())
        button('cancel')
    check('cancel leaves empty history', not d.timeline())
    cc.app.command('curve_through_xyz'); cc.app.wait(350)
    check('XYZ coordinate table visible', cc.app.visible_widget('command:points'))
    cc.app.set_widget('command:points', '1|0|15')
    cc.app.wait(500)
    check('XYZ preview is ready', state().get('previewing') is True, state())
    cc.app.grab_widget('command:panel', os.path.join(shots, 'xyz_curve_panel.png'))
    button('ok'); cc.app.wait(350)
    check('XYZ commits spatial curve', not d.errors and len(d.curve_features) == 1, d.errors)
    name = d.timeline()[-1][0]
    edit(d, name)
    check('XYZ editor restores coordinate table', state().get('values', {}).get('points', [[], []])[1][0] == '15 mm', state())
    button('cancel')

    d = cc.Design('Composite curve UI')
    s = d.sketch('Path', 'XY')
    a, b = s.polyline((0, 0), (10, 0), (10, 10))
    cc.app.select([{'kind': 'reference', 'id': 'sketch:%s/curve:%s' % (s.id, c)} for c in [a, b]])
    cc.app.command('composite_curve'); cc.app.wait(500)
    check('composite accepts preselected chain', state().get('previewing') is True, state())
    button('ok'); cc.app.wait(350)
    check('composite curve is one exact path', len(d.curve_features) == 1 and abs(d.curve_features[0]['length']-20) < 1e-6, d.curve_features)

    d = cc.Design('Guided loft dialog')
    a = d.sketch('Bottom', 'XY'); a.circle((0, 0), r=5)
    p = d.plane('Top plane', base='XY', offset=20)
    b = d.sketch('Top', p); b.circle((0, 0), r=5)
    g1 = d.curve_through_xyz('Right guide', [(5, 0, 0), (7, 0, 10), (5, 0, 20)])
    g2 = d.curve_through_xyz('Left guide', [(-5, 0, 0), (-8, 0, 10), (-5, 0, 20)])
    cc.app.view('home'); cc.app.fit(); cc.app.wait(200)
    cc.app.select([{'kind': 'reference', 'id': 'profile:%s:0' % s.id} for s in [a, b]])
    cc.app.command('loft'); cc.app.wait(350)
    check('solid loft offers guide curves', 'guides' in state().get('pick_fields', {}), state())
    button('guide_curves')
    cc.app.expand_row('browser:tree', 'construction')
    cc.app.click_row('browser:tree', 'curve:'+g1.id)
    cc.app.click_row('browser:tree', 'curve:'+g2.id)
    cc.app.wait(650)
    check('both guides appear in native selection', '2 selected' in cc.app.widget_text('command:guide_curves'), state())
    check('guided solid preview ready', state().get('previewing') is True, state())
    cc.app.grab_widget('command:panel', os.path.join(shots, 'guided_loft_panel.png'))
    button('ok'); cc.app.wait(400)
    check('guided solid commits', len(d.bodies) == 1 and not d.errors, d.errors)
    if cc.app.ui_state().get('feature'):
        button('cancel')
    if d.bodies:
        name = d.timeline()[-1][0]
        before = data(d, name)
        check('both guides are committed', len(before.get('guides', [])) == 2, before)
        check('guides change the solid shape', d.volume() > math.pi*25*20*1.1, d.volume())
        volume = d.volume()
        edit(d, name)
        check('loft edit restores both guides', '2 selected' in cc.app.widget_text('command:guide_curves'), state())
        button('ok'); cc.app.wait(400)
        check('loft edit preserves guides', data(d, name).get('guides') == before.get('guides'))
        check('loft edit preserves geometry', abs(d.volume()-volume) < 1e-5)
        cc.app.view('home'); cc.app.fit(); cc.app.wait(250)
        cc.app.screenshot(os.path.join(shots, 'guided_solid.png'))

    d = cc.Design('Multi-edge surface edit')
    a = d.sketch('A', 'XY'); a.polyline((-5, 0), (0, 2), (5, 0))
    p = d.plane('Top', base='XY', offset=20)
    b = d.sketch('B', p); b.polyline((-5, 0), (0, 2), (5, 0))
    g = d.curve_through_xyz('Guide', [(5, 0, 0), (8, 0, 10), (5, 0, 20)])
    d.surface_loft('Surface', [a, b], guides=[g])
    check('multi-edge guided surface builds', not d.errors, d.errors)
    before = data(d, 'Surface')
    edit(d, 'Surface')
    check('surface loft offers guides and centerline', {'guides', 'centerline'} <= set(state().get('pick_fields', {})), state())
    button('ok'); cc.app.wait(350)
    check('surface edit preserves every section segment', data(d, 'Surface')['sections'] == before['sections'], data(d, 'Surface'))
    check('surface edit preserves guide chains', data(d, 'Surface').get('guides') == before['guides'])
    check('surface edit remains valid', not d.errors, d.errors)
    d.save(os.path.join(shots, 'guided_surface.ccd'))

    d = cc.Design('Sketch length UI')
    s = d.sketch('Sketch', 'XY')
    a = s.line((0, 0), (10, 0)); b = s.line(a.p1, (10, 5))
    s.horizontal(a); s.vertical(b); s.length(a, 10)
    cc.app.edit_sketch(s); cc.app.view('top'); cc.app.fit(); cc.app.wait(300)
    cc.app.command('path_length')
    check('Path Length command prompt', 'Path Length' in cc.app.widget_text('prompt:text'))
    click(5, 0); click(10, 2.5); click(6, -4)
    cc.app.type('25 mm'); cc.app.key('Return'); cc.app.wait(300)
    check('native path dimension commits', any(x['type'] == 'path_length' for x in s.dimensions), s.dimensions)
    check('native total length drives geometry', abs(s.points[b.p1][1]-15) < 1e-6, s.points)
    cc.app.key('Escape'); cc.app.finish_sketch()
    c = s.circle((20, 10))
    cc.app.edit_sketch(s); cc.app.view('top'); cc.app.fit(); cc.app.wait(300)
    cc.app.command('equal_length')
    click(5, 0); click(25, 10)
    check('native Equal Curve Length commits', any(k['type'] == 'equal_length' for k in s._data()['constraints']), s._data())
    cc.app.screenshot(os.path.join(shots, 'sketch_lengths.png'))
    cc.app.key('Escape'); cc.app.finish_sketch()
    s.path_length(c, driven=True)
    check('mixed curve types have equal length', abs(s.dimensions[-1]['value']-10) < 1e-6, s.dimensions)
    d.save(os.path.join(shots, 'sketch_lengths.ccd'))


try:
    run()
except Exception:
    traceback.print_exc()
    check('ran to end', False)
print('RESULT '+json.dumps({'ok': all(checks.values()), 'checks': len(checks), 'failed': [k for k, v in checks.items() if not v]}), flush=True)
cc.app.quit()

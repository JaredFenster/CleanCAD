"""Native per-segment loft picks form editable section/guide chains, including on re-edit."""
import json
import math
import os
import traceback
import cleancad as cc

checks = {}
shots = os.environ.get('CLEANCAD_SHOTS', '.')


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print('CHECK', name, 'ok' if ok else 'FAILED', '' if ok else repr(detail)[:2000], flush=True)


def state():
    return cc.app.ui_state().get('feature_dialog') or {}


def chains(key):
    return state().get('path_groups', {}).get(key, {}).get('chains', [])


def segments(key):
    return [len(v) if isinstance(v, list) else 1 for v in chains(key)]


def button(name):
    r = cc.app.widget_rect('command:'+name)
    cc.app.mouse('click', r[2]/2, r[3]/2, widget='command:'+name)
    cc.app.wait(200)


def click(point):
    x, y = cc.app.project(point)
    cc.app.mouse('move', x, y)
    cc.app.mouse('click', x, y)
    cc.app.wait(250)


def data(d, name):
    return next(f['data'] for f in json.loads(d._doc.definition_json())['features'] if f['name'] == name)


def edit(d, name):
    index = [t[0] for t in d.timeline()].index(name)
    cc.app.mouse('double', 20+30*index, 18, widget='timeline')
    cc.app.wait(500)


def run():
    d = cc.Design('Loft section chains')
    a = d.sketch('Side A', 'XY'); first = a.line((-5, 0), (5, 0))
    plane = d.plane('Top', base='XY', offset=20)
    b = d.sketch('Side B', plane)
    line = b.line((-5, 0), (0, 0))
    arc = b.arc((0, 5), line.p1, (5, 5))
    # One guide, made from two tangent collinear segments, with distinct refs.
    lower = d.curve_through_xyz('Lower guide', [(-5, 0, 0), (-5, 0, 10)], interpolation='polyline')
    upper = d.curve_through_xyz('Upper guide', [(-5, 0, 10), (-5, 0, 20)], interpolation='polyline')
    cc.app.view('home'); cc.app.fit(); cc.app.wait(250)
    cc.app.select([])
    cc.app.command('surface_loft'); cc.app.wait(200)
    click((0, 0, 0)); click((-2.5, 0, 20)); click((5/math.sqrt(2), 5-5/math.sqrt(2), 20))
    check('line and tangent arc form one section', segments('_sections') == [1, 2], state())
    check('two-section preview builds', state().get('previewing') is True, state())
    button('guide_curves')
    click((-5, 0, 5)); click((-5, 0, 15))
    check('two guide segments form one guide', segments('guides') == [2], state())
    check('segmented guide preview builds', state().get('previewing') is True, state())
    # Toggle one selected segment without dropping the other.
    click((-5, 0, 15))
    check('toggle removes only one segment', segments('guides') == [1], state())
    click((-5, 0, 15))
    check('toggle restores the guide chain', segments('guides') == [2], state())
    # Explicit group selection works independently of automatic matching.
    cc.app.set_widget('command:group_guides', 'Guide 1 — 2 segments')
    check('existing guide is selectable for adding segments', state()['path_groups']['guides']['target'] == 0, state())
    button('remove_segment_guides_0_1')
    check('segment remove button retains the guide group', segments('guides') == [1], state())
    click((-5, 0, 15))
    check('chosen guide takes the replacement segment', segments('guides') == [2], state())
    cc.app.screenshot(os.path.join(shots, 'loft_chain_groups.png'))
    button('ok'); cc.app.wait(450)
    check('surface with unequal segment counts commits', not cc.app.ui_state()['feature'] and not d.errors and len(d.bodies) == 1, d.errors)
    if cc.app.ui_state()['feature']:
        button('cancel')
        return
    name = d.timeline()[-1][0]
    before = data(d, name)
    check('saved sections retain line and arc', [len(s) for s in before['sections']] == [1, 2], before)
    check('saved guide retains both segments', len(before['guides']) == 1 and len(before['guides'][0]) == 2, before)
    edit(d, name)
    check('re-edit restores both groups', segments('_sections') == [1, 2] and segments('guides') == [2], state())
    button('guide_curves')
    click((-5, 0, 15)); click((-5, 0, 15))
    check('re-edit toggles nested stored guide picks', segments('guides') == [2], state())
    cc.app.set_widget('command:group_guides', 'Guide 1 — 2 segments')
    button('remove_guides_0')
    check('removing a stored guide clears its target', not chains('guides') and state()['path_groups']['guides']['target'] == -1, state())
    button('guide_curves')
    # Removing the last reference hides the feature's previously consumed source
    # curves again; their browser rows still select them without changing visibility.
    cc.app.expand_row('browser:tree', 'construction')
    cc.app.click_row('browser:tree', 'curve:'+lower.id)
    cc.app.click_row('browser:tree', 'curve:'+upper.id)
    cc.app.wait(350)
    check('browser restores the removed guide chain', segments('guides') == [2], state())
    button('ok'); cc.app.wait(400)
    check('re-edit preserves grouped geometry', not d.errors and data(d, name)['sections'] == before['sections'], d.errors)
    path = os.path.join(shots, 'loft_chains.ccd')
    d.save(path)
    reopened = cc.open(path, show=False)
    check('save/reopen keeps grouped surface valid', not reopened.errors and len(reopened.bodies) == 1, reopened.errors)
    cc.app.view('home'); cc.app.fit(); cc.app.wait(200)
    cc.app.screenshot(os.path.join(shots, 'loft_chain_surface.png'))

    d = cc.Design('Preselected section chains')
    a = d.sketch('A', 'XY'); ca = a.polyline((-5, 0), (0, 0), (5, 0))
    p = d.plane('Top', base='XY', offset=20)
    b = d.sketch('B', p); cb = b.line((-5, 0), (5, 0))
    cc.app.select([{'kind': 'reference', 'id': 'sketch:%s/curve:%s' % (s.id, c)} for s, c in [(a, ca[0]), (b, cb), (a, ca[1])]])
    cc.app.command('surface_loft'); cc.app.wait(400)
    check('preselection groups connected segments across pick order', sorted(segments('_sections')) == [1, 2], state())
    # Force a separate chain, even where it touches an existing one.
    button('cancel')
    cc.app.select([]); cc.app.view('home'); cc.app.fit(); cc.app.wait(200)
    cc.app.command('surface_loft'); cc.app.wait(200)
    click((-2.5, 0, 0))
    cc.app.set_widget('command:group__sections', 'New section')
    click((2.5, 0, 0))
    check('New section overrides automatic endpoint grouping', segments('_sections') == [1, 1], state())
    button('cancel')

    d = cc.Design('Model-edge section chains')
    d.box('Box', length=10, width=10, height=20)
    edges = [d.edges().near(p).first for p in [(0, -5, 0), (5, 0, 0), (0, -5, 20), (5, 0, 20)]]
    cc.app.select(edges)
    cc.app.command('surface_loft'); cc.app.wait(450)
    check('model-edge preselection forms two chains', segments('_sections') == [2, 2], state())
    button('ok'); cc.app.wait(400)
    check('model-edge chains build a surface', not cc.app.ui_state()['feature'] and not d.errors and len(d.bodies) == 2, d.errors)
    if cc.app.ui_state()['feature']:
        button('cancel')
    else:
        name = d.timeline()[-1][0]
        edit(d, name)
        button('remove_segment__sections_1_1')
        check('stored model-edge segment can be removed', segments('_sections') == [2, 1], state())
        button('cancel')

    d = cc.Design('Solid guide chains')
    a = d.sketch('Bottom', 'XY'); a.circle((0, 0), r=5)
    p = d.plane('Top', base='XY', offset=20)
    b = d.sketch('Top section', p); b.circle((0, 0), r=5)
    g = d.sketch('Guide', 'XZ'); g.polyline((5, 0), (5, 10), (5, 20))
    cc.app.view('home'); cc.app.fit(); cc.app.wait(250)
    cc.app.select([{'kind': 'reference', 'id': 'profile:%s:0' % s.id} for s in [a, b]])
    cc.app.command('loft'); cc.app.wait(250)
    button('guide_curves')
    click((5, 0, 5)); click((5, 0, 15))
    check('solid loft groups guide segments too', segments('guides') == [2], state())
    button('ok'); cc.app.wait(450)
    check('solid chain guide commits', not cc.app.ui_state()['feature'] and not d.errors and d.volume() > 1500, d.errors)


try:
    run()
except Exception:
    traceback.print_exc()
    check('ran to end', False)
print('RESULT '+json.dumps({'ok': all(checks.values()), 'checks': len(checks), 'failed': [k for k, v in checks.items() if not v]}), flush=True)
cc.app.quit()

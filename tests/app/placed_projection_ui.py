"""Projection previews/commits share placed coordinates; sketches can be projection sources."""
import json
import os
import tempfile
import traceback
import cleancad as cc

checks = {}
details = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    if detail is not None:
        details[name] = detail
    print('CHECK', name, 'ok' if ok else 'FAILED', '' if ok else repr(detail), flush=True)


def editor():
    return cc.app.ui_state().get('sketch_editor', {})


def click(p):
    x, y = cc.app.project(p)
    cc.app.mouse('move', x, y)
    cc.app.mouse('click', x, y)
    cc.app.wait(100)


def close(a, b, tol=1e-4):
    return len(a) == len(b) and all(abs(x-y) < tol for x, y in zip(a, b))


def world_points(s, prefix):
    f = s.frame
    return [[f['origin'][i] + p[0]*f['x'][i] + p[1]*f['y'][i] for i in range(3)]
            for key, p in s.points.items() if key.startswith(prefix + '.')]


def bounds(points):
    return [[min(p[i] for p in points) for i in range(3)], [max(p[i] for p in points) for i in range(3)]]


try:
    source = cc.Design('placed source', show=False)
    a = source.sketch('base', 'XY')
    a.rect((-10, -6), (10, 6))
    source.extrude('block', a, 8)
    path = os.path.join(tempfile.mkdtemp(), 'source.ccd')
    source.save(path)
    d = cc.Design('placed projection')
    placed = d.insert_design(path, transform={'x': 100, 'y': 60, 'z': 20, 'rz': 90}, name='placed block')
    body = d.bodies[0]['id']
    top = d.faces(body, occurrence=placed).normal('+Z').first
    s = d.sketch('on placed face', top)
    pose = d.world_point(placed)
    cc.app.view('top')
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.wait(350)
    cc.app.sketch_tool('project')
    cc.app.set_widget('command:selection_filter', 'Bodies')
    click((100, 60, 28))
    st = editor()
    expected = [[94, 50, 28], [106, 70, 28]]
    preview = st.get('project_preview_bounds', [])
    check('placed body selected', len(st.get('project_picks', [])) == 1, st)
    check('preview at translated rotated occurrence', len(preview) == 2 and all(close(x,y) for x,y in zip(preview, expected)), preview)
    cc.app.screenshot(os.path.join(os.environ.get('CLEANCAD_SHOTS', tempfile.gettempdir()), 'placed_projection_preview.png'))
    cc.app.key('Return')
    cc.app.wait(250)
    pjs = s._data().get('projections', [])
    check('placed projection committed', len(pjs) == 1, pjs)
    if pjs:
        committed = bounds(world_points(s, pjs[0]['id']))
        check('commit and preview agree without teleport', all(close(x,y) for x,y in zip(committed, preview)), committed)
    check('source pose stays unchanged', close(d.world_point(placed), pose))
    cc.app.sketch_tool('project')
    cc.app.set_widget('command:selection_filter', 'Bodies')
    click((100, 60, 28))
    check('placed duplicate is refused', editor().get('project_picks') == [] and 'already projected' in cc.app.widget_text('prompt:text').lower())
    cc.app.key('Escape')
    cc.app.finish_sketch()
    cc.app.hide('sketch:' + s.id)

    # A separate sketch avoids the just-projected corner covering the vertex pick.
    point_sketch = d.sketch('placed corner', top)
    cc.app.edit_sketch(point_sketch)
    cc.app.wait(250)
    cc.app.sketch_tool('project')
    cc.app.set_widget('command:selection_filter', 'Points')
    click((94.8, 50.8, 28))  # face pick near the corner, exercising nearest-placed-vertex fallback
    point_preview = editor().get('project_preview_bounds', [])
    check('Points chooses the placed corner', len(point_preview) == 2 and close(point_preview[0], [94,50,28]), point_preview)
    cc.app.key('Return')
    cc.app.wait(150)
    pjs = point_sketch._data().get('projections', [])
    check('placed vertex committed at preview', bool(pjs) and all(close(p,[94,50,28]) for p in world_points(point_sketch, pjs[0]['id'])), pjs)
    cc.app.finish_sketch()

    d2 = cc.Design('sketch sources')
    a = d2.sketch('earlier sketch', 'XY')
    line = a.line((30, 10), (60, 10))
    point = a.point((45, 25))
    b = d2.sketch('later sketch', d2.plane('above', 'XY', offset=10))
    cc.app.show('sketch:' + a.id)
    cc.app.view('top')
    cc.app.fit()
    cc.app.edit_sketch(b)
    cc.app.wait(300)
    cc.app.sketch_tool('project')
    click((45, 10, 0))
    st = editor()
    check('visible source curve picked', len(st.get('project_picks', [])) == 1 and st['project_picks'][0].get('curve_ids') == [str(line)], st)
    check('sketch curve preview on target plane', st.get('project_preview_bounds') == [[30,10,10],[60,10,10]], st.get('project_preview_bounds'))
    cc.app.set_widget('command:selection_filter', 'Points')
    click((45, 25, 0))
    check('visible source point picked', any(p.get('point_ids') == [str(point)] for p in editor().get('project_picks', [])), editor())
    cc.app.key('Return')
    cc.app.wait(200)
    check('curve and point projections committed', len(b._data().get('projections', [])) == 2, b._data())
    cc.app.finish_sketch()

    c = d2.sketch('whole source', 'XY')
    cc.app.edit_sketch(c)
    cc.app.wait(200)
    cc.app.sketch_tool('project')
    cc.app.hide('sketch:' + a.id)
    cc.app.hide('sketch:' + b.id)
    cc.app.set_widget('command:selection_filter', 'Sketches')
    click((45,10,0))
    check('hidden sketches cannot be picked through the view', editor().get('project_picks') == [], editor())
    cc.app.expand_row('browser:tree', 'sketches')
    cc.app.click_row('browser:tree', 'sketch:' + a.id)
    cc.app.wait(100)
    st = editor()
    check('browser selects whole earlier sketch', len(st.get('project_picks', [])) == 1 and st['project_picks'][0].get('whole') is True, st)
    cc.app.key('Escape')
    check('cancel leaves sketch unchanged', not c._data().get('projections'))
    cc.app.show('sketch:' + a.id)
    cc.app.sketch_tool('project')
    cc.app.set_widget('command:selection_filter', 'Sketches')
    click((45,10,0))
    check('Sketches filter picks whole sketch', any(p.get('whole') for p in editor().get('project_picks', [])), editor())
    cc.app.key('Return')
    cc.app.wait(150)
    cc.app.finish_sketch()
    check('whole sketch builds successfully', not d2.errors, d2.errors)

    # An owned sketch must also stay in its component's displayed space while edited.
    d3 = cc.Design('component sketch display')
    occurrence = d3.component('offset part', transform={'x':80,'y':30,'rz':90})
    owned = d3.sketch('owned', 'XY')
    owned_line = owned.line((2,3),(12,3))
    cc.app.show('sketch:' + owned.id)
    cc.app.view('top')
    cc.app.fit()
    cc.app.edit_sketch(owned)
    cc.app.wait(250)
    frame = editor().get('frame', {})
    check('owned sketch editor uses placed origin', close(frame.get('origin', []), [80,30,0]), frame)
    check('owned sketch editor uses placed axes', close(frame.get('x', []), [0,1,0]) and close(frame.get('y', []), [-1,0,0]), frame)
    cc.app.finish_sketch()
    cc.app.wait(150)
    hits = cc.app.pick_list(*cc.app.project((77,37,0)))
    check('finished sketch remains pickable at placed position', any(h.get('id') == 'sketch:'+owned.id+'/curve:'+str(owned_line) for h in hits), hits)
    x, y = cc.app.project((77,37,0))
    xx, yy = cc.app.project((67,49,0))  # comfortably beyond the platform's drag threshold
    cc.app.mouse('press', x, y)
    for i in range(1, 6):
        cc.app.mouse('drag', x+(xx-x)*i/5, y+(yy-y)*i/5)
    cc.app.mouse('release', xx, yy)
    cc.app.wait(180)
    points_after = [owned.points[owned_line.p0], owned.points[owned_line.p1]]
    check('dragging placed sketch changes local coordinates correctly', close(points_after[0], [14,13], .5) and close(points_after[1], [24,13], .5), points_after)
    d3.undo()
    check('placed sketch drag is undoable', close(owned.points[owned_line.p0], [2,3]) and close(owned.points[owned_line.p1], [12,3]))
except Exception:
    traceback.print_exc()
    check('no exception', False)

print('RESULT', json.dumps({'ok': all(checks.values()), 'checks': checks, 'details': details}))
cc.app.quit()

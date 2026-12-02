"""Move real documents between independent editor panes and windows, using the tab drag path."""
import json
import os
import tempfile
import traceback
from pathlib import Path
import cleancad as cc

checks = []

def check(name, ok, detail=None):
    checks.append(bool(ok))
    print('CHECK', name, 'ok' if ok else 'FAILED', str(detail or '')[:1500], flush=True)

def workspace():
    return cc.app.ui_state()['workspace']

def tabs():
    return json.loads(cc.app.widget_text('docTabs'))

def pane_for(name):
    return next(p for p in workspace()['panes'] if any(d['name'] == name for d in p['documents']))

def main():
    a = cc.Design('Workspace plate')
    s = a.sketch('Profile', 'XY')
    s.rect_center((0, 0), 40, 30)
    a.extrude('Plate', s, 10)
    cc.app.view('top')
    cc.app.select([{'body': a.bodies[0]['id'], 'kind': 'body'}])
    selected_a = cc.app.selection()
    build = Path(os.environ['CLEANCAD_TEST_BUILD_DIR'])
    plugin = build / ('tests/hello_plugin.dll' if os.name == 'nt' else 'tests/libhello_plugin.so')
    cc.app.load_plugin(plugin)
    b = cc.Design('Workspace pin')
    s = b.sketch('Profile', 'XY')
    s.circle((0, 0), d=20)
    b.extrude('Pin', s, 30)
    cc.app.view('front')
    cc.app.hide('sketches')
    camera = cc.app.ui_state()['camera']
    history = (b._doc.undo_depth, b.build_stats()['features_built'])
    count = len(cc.app.designs())
    cc.app.command('split_right')
    cc.app.wait(500)
    state = workspace()
    check('split creates two editor panes in one window', len(state['panes']) == 2 and len({p['window'] for p in state['panes']}) == 1, state)
    check('moving a tab preserves document identity', len(cc.app.designs()) == count and cc.app.design().name == b.name)
    check('moving does not add undo steps or regenerate the model', history == (b._doc.undo_depth, b.build_stats()['features_built']))
    check('visibility follows moved document', not cc.app.visible('sketches'))
    check('browser remains usable after editor reparenting', cc.app.widget_rect('browser:tree')[3] > 80, cc.app.widget_rect('browser:tree'))
    moved_camera = cc.app.ui_state()['camera']
    check('moving preserves the camera pose and zoom', all(abs(camera[k] - moved_camera[k]) < .001 for k in ('yaw', 'pitch', 'distance')), (camera, moved_camera))
    cc.app.design(a.name)
    check('left model remains visible and selected', cc.app.selection() == selected_a, cc.app.selection())
    check('left model can be picked', cc.app.pick(*cc.app.project((0, 0, 10))) is not None)
    cc.app.preferences('Keybindings')
    cc.app.set_widget('keybindings:search', 'fit')
    cc.app.click_row('keybindings:tree', 'fit')
    cc.app.set_widget('keybindings:primary', 'Ctrl+Alt+1')
    cc.app.mouse('click', 6, 6, widget='keybindings:apply')
    cc.app.key('Escape', widget='preferences')
    cc.app.design(b.name)
    cc.app.triggered()
    cc.app.key('Ctrl+Alt+1')
    check('keybinding changes reach the other editor and dispatch once', cc.app.triggered().count('fit') == 1)
    cc.app.design(a.name)
    cc.app.command('extrude')
    check('left tool opens', cc.app.ui_state()['feature'])
    cc.app.design(b.name)
    check('right has independent tool state', not cc.app.ui_state()['feature'])
    cc.app.key('Ctrl+Z')
    check('right undo changes only right document', len(b.bodies) == 0 and len(a.bodies) == 1)
    cc.app.key('Ctrl+Y')
    check('right redo works', len(b.bodies) == 1)
    cc.app.design(a.name)
    check('left tool survives other pane edits', cc.app.ui_state()['feature'])
    cc.app.command('move_to_new_window')
    check('unfinished tool prevents tab movement', len(workspace()['panes']) == 2 and cc.app.ui_state()['feature'])
    cc.app.key('Escape')
    cell = next(c for c in json.loads(cc.app.widget_text('timeline'))['cells'] if c['name'] == 'Plate')
    cc.app.mouse('click', cell['x'] + 12, cell['y'] + 12, widget='timeline')
    cc.app.design(b.name)
    cc.app.key('Delete')
    check('Delete in the other editor cannot delete the selected timeline feature', len(a.bodies) == 1 and not a.errors)
    cc.app.design(a.name)
    cc.app.key('Escape')
    cc.app.design(b.name)
    cc.app.command('move_to_new_window')
    cc.app.wait(500)
    state = workspace()
    check('detaching makes a second top-level window', len(state['panes']) == 2 and len({p['window'] for p in state['panes']}) == 2, state)
    check('detached model renders and picks', cc.app.pick(*cc.app.project((0, -10, 15))) is not None)
    cc.app.triggered()
    cc.app.key('Ctrl+Alt+1')
    check('new windows inherit custom keybindings', cc.app.triggered().count('fit') == 1)
    cc.app.command('hello_plugin_add')
    check('global plugin commands target the detached document', b.params.get('from_plugin') == 12 and 'from_plugin' not in a.params)
    b.undo()
    cc.app.command('move_to_main_window')
    cc.app.wait(300)
    check('redocking collapses the empty secondary pane', len(workspace()['panes']) == 1 and len(tabs()) == count, workspace())
    cc.app.command('move_to_new_window')
    detached = pane_for(b.name)['id']
    cc.app.post_input([dict(at=10, kind='close_window', pane=detached)])
    cc.app.wait(300)
    check('closing a detached window returns unsaved tabs', len(workspace()['panes']) == 1 and len(b.bodies) == 1 and len(tabs()) == count, workspace())
    # Returned documents join as inactive tabs, preserving the main editor's current work.
    returned = next(t for t in tabs() if b.name in t['text'])
    cc.app.post_input([dict(at=i*20, kind=kind, pane=0, widget='docTabs', x=returned['x'], y=returned['y']) for i,kind in enumerate(('press','release'))])
    cc.app.wait(60)

    # A genuine mouse drag out of the tab strip, onto the viewport's right edge.
    tab = next(t for t in tabs() if t['current'])
    bar = cc.app.widget_rect('docTabs')
    width, height = cc.app.view_size()
    drop = (width - 8 - bar[0], height // 2 - bar[1])
    cc.app.mouse('press', tab['x'], tab['y'], widget='docTabs')
    cc.app.mouse('drag', *drop, widget='docTabs')
    check('drag displays a split target', workspace()['dragging'] and workspace()['drop'] == 'right', workspace())
    cc.app.mouse('release', *drop, widget='docTabs')
    cc.app.wait(350)
    check('real tab drop splits the workspace', len(workspace()['panes']) == 2, workspace())
    cc.app.design(b.name)
    tab = tabs()[0]
    cc.app.mouse('press', tab['x'], tab['y'], widget='docTabs')
    cc.app.mouse('drag', -2000, -100, widget='docTabs')
    check('outside drop offers a new window', workspace()['drop'] == 'window')
    cc.app.key('Escape', widget='docTabs')
    cc.app.mouse('release', -2000, -100, widget='docTabs')
    check('Escape cancels the drag without moving the document', len(workspace()['panes']) == 2 and not workspace()['dragging'])
    cc.app.mouse('press', tab['x'], tab['y'], widget='docTabs')
    cc.app.mouse('drag', -2000, -100, widget='docTabs')
    cc.app.mouse('release', -2000, -100, widget='docTabs')
    cc.app.wait(300)
    check('dropping a dragged tab outside creates a window', pane_for(b.name)['detached'])
    cc.app.post_input([dict(at=0, kind='move_window', pane=pane_for(b.name)['id'], x=900, y=100)])
    cc.app.wait(80)
    tab = tabs()[0]
    target = pane_for(a.name)['tabs_rect']
    source = pane_for(b.name)['tabs_rect']
    # Use the exposed tab-bar rectangle, including its own top-level window's offset.
    drop = (target[0] + target[2] - 8 - source[0], target[1] + target[3] // 2 - source[1])
    cc.app.mouse('press', tab['x'], tab['y'], widget='docTabs')
    cc.app.mouse('drag', tab['x'], 100, widget='docTabs')
    cc.app.mouse('drag', *drop, widget='docTabs')
    cc.app.mouse('release', *drop, widget='docTabs')
    cc.app.wait(200)
    check('dragging a detached tab back merges its tab group', len(workspace()['panes']) == 1 and len(tabs()) == count, workspace())
    cc.app.command('split_right')
    folder = tempfile.mkdtemp(prefix='cleancad-workspace-')
    a.save(os.path.join(folder, 'plate.ccd'))
    b.save(os.path.join(folder, 'pin.ccd'))
    check('both moved documents save normally', not a.errors and not b.errors)
    cc.app.design(a.name)
    path = os.path.join(os.environ.get('CLEANCAD_SHOTS', folder), 'workspace-split.png')
    cc.app.screenshot(path, width=-1)
    check('split workspace screenshot exists', os.path.getsize(path) > 1000)

try:
    main()
except Exception:
    traceback.print_exc()
    check('ran through', False, traceback.format_exc())
print('RESULT', json.dumps({'passed': sum(checks), 'total': len(checks), 'ok': all(checks)}), flush=True)
cc.app.quit()

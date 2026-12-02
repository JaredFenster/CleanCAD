"""Screenshot controls, exact exported background pixels, and unchanged workspace state."""
import json
import os
import struct
import sys
import time
import traceback
from pathlib import Path

import cleancad as cc
sys.path.insert(0, str(Path(__file__).parent))
from view_pixels import capture_model_pixels

shots = Path(os.environ['CLEANCAD_SHOTS'])
checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print('CHECK', name, 'ok' if ok else 'FAILED', '' if ok else repr(detail), flush=True)


def click(name):
    cc.app.mouse('click', 8, 8, widget='screenshot:' + name)
    cc.app.wait(40)


def save(name, success=True):
    path = shots / name
    cc.app.next_file(str(path))
    click('save')
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline and cc.app.widget_text('screenshot:status') == 'Saving image...':
        cc.app.wait(20)
    status = cc.app.widget_text('screenshot:status')
    check(name + ' save result', status.startswith('Saved ') if success else status.startswith('Could not save image:'), status)
    return path if path.suffix else path.with_suffix('.png')


def size(path):
    data = path.read_bytes()
    assert data[:8] == b'\x89PNG\r\n\x1a\n', data[:8]
    return struct.unpack('>II', data[16:24])


def border(path, expected):
    points = [(x, y) for x in (.01, .25, .5, .75, .99) for y in (.01, .99)]
    points += [(x, y) for x in (.01, .99) for y in (.25, .5, .75)]
    pixels = [cc.app.image_pixel(path, x, y) for x, y in points]
    check(path.stem + ' exact RGB background', all(p == expected for p in pixels), pixels)


try:
    d = cc.Design('Screenshot sample')
    d.box('Block', length=40, width=30, height=18)
    d.appearance(d.bodies[0]['id'], '#bc3030')
    cc.app.hide('origin')
    cc.app.view('iso', zoom=.65)
    cc.app.mouse('move', 3, 3)
    cc.app.wait(120)
    if cc.app.ui_state()['grid'][1] == 0:
        cc.app.command('layout_grid')
    cc.app.wait(80)
    before_pixels = capture_model_pixels(shots / 'workspace-before.bmp')
    before_state = cc.app.ui_state()
    builds, undo = d.build_stats()['features_built'], d._doc.undo_depth
    cc.app.mouse('click', 8, 8, widget='app:screenshot')
    cc.app.wait(100)
    check('top bar camera opens dialog', cc.app.visible_widget('screenshot:dialog'))
    white = save('white.png')
    border(white, (255, 255, 255))
    check('capture uses full viewport resolution', size(white) == before_pixels[:2], size(white))
    x, y = cc.app.project((0, 0, 18))
    w, h = cc.app.view_size()
    red = cc.app.image_pixel(white, x / w, y / h)
    check('model remains rendered on white', red[0] > red[1] + 30, red)
    cc.app.grab_widget('screenshot:dialog', str(shots / 'dialog-white.png'))
    cc.app.set_widget('screenshot:background', 'Pure black')
    black = save('black.png')
    border(black, (0, 0, 0))
    check('opaque model color unchanged by capture background', cc.app.image_pixel(black, x / w, y / h) == red)
    cc.app.grab_widget('screenshot:dialog', str(shots / 'dialog-black.png'))
    click('copy')
    check('copy image action succeeds', cc.app.widget_text('screenshot:status').startswith('Copied image'))
    cc.app.set_widget('screenshot:grid', True)
    grid = save('grid.png')
    check('visible grid can be included', grid.read_bytes() != black.read_bytes())
    cc.app.set_widget('screenshot:grid', False)
    no_grid = save('no-grid.png')
    check('excluding grid restores identical capture', no_grid.read_bytes() == black.read_bytes())
    cc.app.set_widget('screenshot:background', 'Current background')
    cc.app.set_widget('screenshot:grid', True)
    current = save('current.png')
    current_pixel = cc.app.image_pixel(current, .01, .01)
    workspace_pixel = cc.app.image_pixel(shots / 'workspace-before.bmp', .01, .01)
    check('current background matches workspace', current_pixel == workspace_pixel, (current_pixel, workspace_pixel))
    cc.app.set_widget('screenshot:grid', False)
    cc.app.next_file('')
    before_cancel = cc.app.widget_text('screenshot:status')
    click('save')
    check('cancel save keeps preview usable', cc.app.widget_text('screenshot:status') == before_cancel)
    save('missing-folder/fail.png', success=False)
    extension = save('without-extension')
    check('missing extension becomes PNG', extension.is_file() and size(extension) == size(white))
    click('close')
    after_pixels = capture_model_pixels(shots / 'workspace-after.bmp')
    check('workspace pixels unchanged', before_pixels == after_pixels)
    check('theme and grid unchanged', cc.app.ui_state()['theme_profile'] == before_state['theme_profile'] and cc.app.ui_state()['grid'] == before_state['grid'])
    check('capture creates no undo step or rebuild', d._doc.undo_depth == undo and d.build_stats()['features_built'] == builds)

    cc.app.command('multiple_views')
    cc.app.command('activate_view_2')
    cc.app.view('iso', zoom=.65)
    check('screenshot command is bindable and reopens', cc.app.command('screenshot'))
    cc.app.wait(100)
    cc.app.set_widget('screenshot:background', 'Pure white')
    active = save('active-view.png')
    cc.app.set_widget('screenshot:views', 'All views')
    all_views = save('all-views.png')
    aw, ah = size(active)
    mw, mh = size(all_views)
    check('all views captures the full layout', mw >= aw * 2 and mh >= ah * 2, (size(active), size(all_views)))
    border(all_views, (255, 255, 255))
    cc.app.set_widget('screenshot:background', 'Pure black')
    all_black = save('all-black.png')
    border(all_black, (0, 0, 0))
    click('close')
    cc.app.command('screenshot')
    cc.app.wait(80)
    remembered = save('remembered.png')
    check('capture preferences survive reopening', remembered.read_bytes() == all_black.read_bytes())
    click('close')
    cc.app.command('single_view')
    cc.app.reset_graphics()
    cc.app.wait(80)
    cc.app.command('screenshot')
    cc.app.wait(80)
    reset = save('after-reset.png')
    border(reset, (0, 0, 0))
    click('close')
    d.save(str(shots / 'sample.ccd'))
    check('sample remains valid', not d.errors)
    cc.app.command('screenshot')
    cc.app.wait(80)
    other = cc.Design('Another screenshot source')
    other.box('Small block', length=10, width=10, height=10)
    click('refresh')
    check('refresh cannot silently switch documents', 'active document changed' in cc.app.widget_text('screenshot:status'))
    click('close')
    other.save(str(shots / 'other.ccd'))
except Exception:
    traceback.print_exc()
    checks['ran to completion'] = False
# --python runs in an isolated test app, without an agent REPL or reservations.
print('RESULT ' + json.dumps({'ok': all(checks.values()), 'checks': len(checks),
                             'failed': [k for k, v in checks.items() if not v]}), flush=True)
cc.app.quit()

"""Draw instructions, retain geometry context and persist an agent-readable inbox without model edits."""
import json
import os
from pathlib import Path
import time
import traceback
import cleancad as cc

checks = {}
timings = {}
def click(name): cc.app.mouse('click', 10, 10, widget=name)
def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print('CHECK', name, 'ok' if ok else 'FAILED', detail or '', flush=True)
def wait_saved():
    end = time.monotonic() + 12
    while cc.app.ui_state()['markups']['busy'] and time.monotonic() < end:
        cc.app.wait(30)
    check('inbox write finishes', not cc.app.ui_state()['markups']['busy'], cc.app.ui_state()['markups'])
def stroke(tool, x1, y1, x2, y2):
    click('markup:' + tool)
    cc.app.mouse('press', x1, y1, widget='markup:canvas')
    for i in range(1, 6):
        cc.app.mouse('drag', x1+(x2-x1)*i/5, y1+(y2-y1)*i/5, widget='markup:canvas')
    cc.app.mouse('release', x2, y2, widget='markup:canvas')

try:
    cc.app.theme('dark')
    d = cc.Design('Markup bracket')
    s = d.sketch('Profile', 'XY')
    s.rect_center((0,0), 40, 30)
    d.extrude('Plate', s, 8)
    cc.app.view('top')
    cc.app.projection('orthographic')
    cc.app.fit()
    projected = cc.app.project((0,0,8))
    vw,vh = cc.app.view_size()
    nx,ny = projected[0]/vw, projected[1]/vh
    before = d.build_stats()
    timeline = d.timeline()
    started = time.perf_counter()
    cc.app.command('agent_markup')
    timings['open_editor_ms'] = (time.perf_counter()-started)*1000
    cc.app.wait(150)
    editor = cc.app.ui_state()['markup_editor']
    check('bindable command opens markup editor', editor['visible'], editor)
    x,y,w,h = editor['image_rect']
    stroke('pen', x+w*(nx-.07), y+h*(ny-.05), x+w*(nx+.07), y+h*(ny+.05))
    stroke('arrow', x+w*(nx-.2), y+h*(ny-.2), x+w*nx, y+h*ny)
    stroke('circle', x+w*(nx-.1), y+h*(ny-.1), x+w*(nx+.1), y+h*(ny+.1))
    check('pen arrow and circle are recorded', cc.app.ui_state()['markup_editor']['strokes'] == 3)
    check('marked faces have body topology and world position', any(r.get('body') and 'topo' in r and len(r.get('world',[])) == 3 for r in cc.app.ui_state()['markup_editor']['references']))
    cc.app.key('Ctrl+Z', widget='markup:canvas')
    check('keyboard undo belongs to the drawing', cc.app.ui_state()['markup_editor']['strokes'] == 2 and d.timeline() == timeline)
    stroke('circle', x+w*(nx-.1), y+h*(ny-.1), x+w*(nx+.1), y+h*(ny+.1))
    click('markup:undo')
    check('undo affects only markup', cc.app.ui_state()['markup_editor']['strokes'] == 2 and d.timeline() == timeline)
    cc.app.mouse('press', x+w*nx, y+h*ny, widget='markup:canvas')
    cc.app.key('Ctrl+Z', widget='markup:canvas')
    cc.app.mouse('drag', x+w*(nx+.05), y+h*(ny+.05), widget='markup:canvas')
    cc.app.mouse('release', x+w*(nx+.05), y+h*(ny+.05), widget='markup:canvas')
    check('undo during a stroke cancels it safely', cc.app.ui_state()['markup_editor']['strokes'] == 2 and d.timeline() == timeline)
    cc.app.set_widget('markup:message', 'Make this plate thicker around the arrow.')
    started = time.perf_counter()
    click('markup:submit')
    wait_saved()
    timings['submit_and_save_ms'] = (time.perf_counter()-started)*1000
    entries = cc.app.markups(document=d.name)
    check('agent can read the submitted instruction', len(entries) == 1 and 'thicker' in entries[0]['message'], entries)
    entry = entries[0]
    check('marked image and source context are saved', Path(entry['image_path']).is_file() and entry['document']['uuid'] and entry['camera']['projection'] == 'orthographic')
    red, green, blue = cc.app.image_pixel(entry['image_path'], nx, ny)
    check('saved screenshot contains the drawn ink', red > green + 35 and red > blue + 35, [red,green,blue])
    check('saved vectors match pen and arrow', [s['tool'] for s in entry['strokes']] == ['pen','arrow'])
    check('markup leaves modelling history and geometry intact', d.timeline() == timeline and len(d.bodies) == 1)
    check('markups trigger zero feature rebuilds', d.build_stats()['features_built'] == before['features_built'])
    cc.app.grab_widget('markup:dialog', os.path.join(os.environ['CLEANCAD_SHOTS'], 'agent-markup.png'))
    old_generation = entry['document']['generation']
    click('markup:close')
    cc.app.wait(50)
    d.param('future_change', 12)
    check('request retains its original capture after a design edit', cc.app.markup(entry['id'])['document']['generation'] == old_generation)
    cc.app.resolve_markup(entry['id'], 'Completed and checked.')
    check('resolved requests leave the pending inbox', not cc.app.markups(document=d.name))
    check('agent reply is retained', cc.app.markup(entry['id'])['reply'] == 'Completed and checked.')
    cc.app.reopen_markup(entry['id'])
    check('requests can be reopened', len(cc.app.markups(document=d.name)) == 1)
    # No document access after release: inbox operations themselves must leave ownership empty.
    if cc.app.agent() is not None: cc.app.release()
    cc.app.markups()
    check('reading the inbox needs no reservation', not cc.app.ui_state()['agent_reservations'])
    Path(os.environ['CLEANCAD_SHOTS'], 'markup-id.txt').write_text(entry['id'])
except Exception:
    traceback.print_exc()
    checks['ran to end'] = False
finally:
    try: cc.app.release()
    except Exception: pass
print('RESULT', json.dumps({'ok': all(checks.values()), 'checks':len(checks), 'failed':[k for k,v in checks.items() if not v], 'timings':timings}), flush=True)
cc.app.quit()

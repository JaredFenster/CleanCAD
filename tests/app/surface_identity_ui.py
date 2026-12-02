"""Browser identities follow actual geometry, across Stitch, history and folders."""
import json
import os
import traceback
import cleancad as cc

checks = []


def check(name, ok, detail=''):
    checks.append((name, bool(ok)))
    print(('ok ' if ok else 'FAILED ') + name + (' ' + str(detail) if not ok else ''), flush=True)


def row(key):
    cc.app.wait(40)
    return next((r for r in cc.app.rows('browser:tree') if r['key'] == key), {})


def scenario():
    d = cc.Design('Surface identities')
    d.box('Box', 10, 10, 10)
    first = d.bodies[0]['id']
    key = 'body:' + first
    check('solid folder', row('bodies').get('text') == 'Bodies')
    check('solid label and tooltip', row(key).get('text') == 'Body1' and row(key).get('tip') == 'Solid body')
    d.unstitch('Sheets', ['Body1'])
    check('surface folder', row('bodies').get('text') == 'Surfaces')
    check('surface labels', all(r['text'].startswith('Surface') for r in cc.app.rows('browser:tree') if r['key'].startswith('body:')))
    check('surface tooltip', 'no enclosed solid volume' in row(key).get('tip', ''))
    check('surface selection uses stable identity', d.body('Surface1')['id'] == first)
    cc.app.click_row('browser:tree', key)
    check('surface row is selectable', row(key).get('selected'))
    cc.app.context_menu('browser:tree', row=key, entry='Stitch')
    check('surface context opens Stitch', cc.app.visible_widget('command:tolerance'))
    cc.app.key('Escape')
    cc.app.context_menu('browser:tree', row=key, entry='Thicken')
    check('surface context opens Thicken', cc.app.visible_widget('command:thickness'))
    cc.app.wait(200)
    cc.app.key('Return')
    cc.app.wait(100)
    check('surface context thickens its selected sheet', not d.errors and any(b['kind'] == 'solid' for b in d.bodies), d.errors)
    d.undo()
    d.rename_body('Surface2', 'Cap')
    check('custom surface name', row('body:' + d.body('Cap')['id']).get('text') == 'Cap')
    folder = d.folder('bodies', 'Skin')
    d.move_to_folder('Surface1', folder)
    cc.app.expand_row('browser:tree', 'folder:' + folder)
    check('custom folder retains surface', row(key).get('depth', 0) > row('folder:' + folder).get('depth', 0))
    d.box('Separate solid', 5, 5, 5, center=(30, 0))
    check('mixed folder describes both types', row('bodies').get('text') == 'Bodies and Surfaces')
    check('mixed solid remains a body', row('body:' + d.bodies[-1]['id']).get('tip') == 'Solid body')
    shots = os.environ.get('CLEANCAD_SHOTS')
    if shots:
        cc.app.view('home')
        cc.app.theme('light')
        cc.app.screenshot(os.path.join(shots, 'mixed-light.png'), width=-1)
        cc.app.theme('dark')
        cc.app.screenshot(os.path.join(shots, 'mixed-dark.png'), width=-1)
    d.undo()
    cc.app.select([{'kind': 'body', 'body': b['id']} for b in d.bodies])
    cc.app.command('surface_stitch')
    cc.app.wait(200)
    cc.app.key('Return')
    cc.app.wait(200)
    check('UI stitch creates valid solid', not d.errors and len(d.bodies) == 1 and d.bodies[0]['kind'] == 'solid', d.errors)
    check('stitch updates browser category', row('bodies').get('text') == 'Bodies')
    check('stitch updates label and icon kind', row(key).get('text') == 'Body1' and row(key).get('tip') == 'Solid body')
    check('stitch retains custom folder', row(key).get('depth', 0) > row('folder:' + folder).get('depth', 0))
    d.undo()
    check('undo restores surface labels', row(key).get('text') == 'Surface1' and row('bodies').get('text') == 'Surfaces')
    d.redo()
    check('redo restores solid label', row(key).get('text') == 'Body1')
    if shots:
        path = os.path.join(shots, 'stitched.ccd')
        d.save(path)
        reopened = cc.open(path)
        check('saved solid keeps browser identity', row(key).get('text') == 'Body1' and reopened.bodies[0]['kind'] == 'solid')


try:
    scenario()
except Exception:
    traceback.print_exc()
    checks.append(('scenario completed', False))
failed = [name for name, ok in checks if not ok]
print('RESULT ' + json.dumps(dict(ok=not failed, checks=len(checks), failed=failed)), flush=True)
cc.app.quit()

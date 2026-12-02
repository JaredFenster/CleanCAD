"""Position shortcuts through the settings page and raw widget input."""
import json
import traceback
import cleancad as cc
checks=[]
failed=[]
def check(name, ok, detail=None):
    checks.append(name)
    print('CHECK',name,bool(ok),detail if not ok else '',flush=True)
    if not ok: failed.append({'check':name,'detail':detail})
def bind(action, key):
    cc.app.preferences('Keybindings'); cc.app.wait(80)
    entries={r['id']:r for r in cc.app.ui_state()['keybindings']}
    print('ENTRY',json.dumps(entries.get(action)),flush=True)
    cc.app.set_widget('keybindings:search',action)
    cc.app.click_row('keybindings:tree',action)
    cc.app.set_widget('keybindings:primary',key)
    cc.app.mouse('click',6,6,widget='keybindings:replace')
    print('ASSIGN',cc.app.widget_text('keybindings:message'),flush=True)
    cc.app.key('Escape',widget='preferences'); cc.app.wait(80)
def move():
    d.drive('Pivot',20,commit=False); cc.app.wait(100)
    check('move pending', d.position_pending)
try:
    d=cc.Design('Position keys')
    s=d.sketch('Arm profile','XY'); s.rect((14,-6),(54,6)); d.extrude('Arm',s,4,op='component')
    arm=d.occurrences[0]['path']
    d.joint('Pivot','revolute',a=('',d.origin(point=(0,0,0))),b=arm)
    cc.app.view('top'); cc.app.fit(); cc.app.wait(100)
    cc.app.preferences('Keybindings'); cc.app.wait(80)
    rows=cc.app.rows('keybindings:tree')
    check('new position assignments show only real commands', not any(r['key'].startswith('menu/') and r['key'].endswith(('/revert','/revert_position','/capture_position')) for r in rows))
    cc.app.key('Escape',widget='preferences')
    bind('revert_position','Ctrl+Shift+R')
    move(); cc.app.key('Ctrl+Shift+R'); cc.app.wait(100)
    check('global revert from view',not d.position_pending and abs(d.joint_value('Pivot'))<1e-6,cc.app.ui_state()['position'])
    move(); cc.app.key('Ctrl+Shift+R',widget='browser:tree'); cc.app.wait(100)
    check('global revert from browser',not d.position_pending and abs(d.joint_value('Pivot'))<1e-6,cc.app.ui_state()['position'])
    bind('revert_position','')
    bind('capture_position','Ctrl+Shift+R')
    move(); cc.app.key('Ctrl+Shift+R',widget='browser:tree'); cc.app.wait(100)
    check('capture position from browser',not d.position_pending and abs(d.joint_value('Pivot')-20)<1e-6,cc.app.ui_state()['position'])
except Exception:
    failed.append({'exception':traceback.format_exc()})
print('RESULT',json.dumps({'ok':not failed,'checks':len(checks),'failed':failed}),flush=True)
cc.app.quit()
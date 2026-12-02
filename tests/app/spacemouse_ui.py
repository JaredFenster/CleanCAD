"""Preferences, imported controls, and no geometry changes from navigation settings."""
import json
import os
import traceback
from pathlib import Path
import cleancad as cc
checks = {}
def check(name, ok):
    checks[name] = bool(ok)
    print('CHECK', name, 'ok' if ok else 'FAILED', flush=True)
try:
    d = cc.Design('SpaceMouse preferences')
    d.box('Block', length=40, width=30, height=20)
    undo = d._doc.undo_depth
    built = d.build_stats()['features_built']
    cc.app.preferences('General')
    check('general has SpaceMouse shortcut', bool(cc.app.visible_widget('preferences:action:SpaceMouse')))
    check('general has Keybindings shortcut', bool(cc.app.visible_widget('preferences:action:Keybindings')))
    cc.app.mouse('click', 12, 12, widget='preferences:action:SpaceMouse')
    check('general shortcut opens SpaceMouse', bool(cc.app.visible_widget('preferences:spacemouse')))
    cc.app.preferences('SpaceMouse')
    check('preferences opens', bool(cc.app.visible_widget('preferences:spacemouse')))
    cc.app.wait(60)
    cc.app.set_widget('spacemouse:enabled', True)
    cc.app.set_widget('spacemouse:native', False)
    cc.app.set_widget('spacemouse:speed', .45)
    cc.app.set_widget('spacemouse:button', 'Back side button')
    cc.app.set_widget('spacemouse:toggle', True)
    check('enabled state exposed', cc.app.ui_state()['spacemouse']['enabled'])
    check('changing preferences never starts navigation', not cc.app.ui_state()['spacemouse']['active'])
    cc.app.set_widget('spacemouse:enabled', False)
    check('disable takes effect immediately', not cc.app.ui_state()['spacemouse']['enabled'])
    check('no undo from controls', d._doc.undo_depth == undo)
    check('no rebuild from controls', d.build_stats()['features_built'] == built)
    folder = Path(os.environ.get('CLEANCAD_SHOTS', '.')); folder.mkdir(parents=True, exist_ok=True)
    cc.app.grab_widget('preferences', str(folder / 'spacemouse-preferences.png'))
except Exception:
    traceback.print_exc(); checks['exception'] = False
finally:
    folder = Path(os.environ.get('CLEANCAD_SHOTS', '.')); folder.mkdir(parents=True, exist_ok=True)
    (folder / 'checks.json').write_text(json.dumps(checks, indent=2))
    print('RESULT ' + json.dumps({'checks': len(checks), 'failed': [k for k,v in checks.items() if not v], 'ok': all(checks.values())}), flush=True)
    cc.app.quit()

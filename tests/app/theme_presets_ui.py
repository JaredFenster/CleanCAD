"""Complete workspace themes: real card clicks, mode pairing and model preservation."""
import json
import os
import traceback
import cleancad as cc

checks = {}
def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print('CHECK', name, 'ok' if ok else 'FAILED', repr(detail) if detail is not None else '', flush=True)

try:
    d = cc.Design('Theme workspace')
    d.box('Plate', length=60, width=42, height=8)
    d.box('Upright', length=12, width=42, height=32, center=(-24, 0), op='join')
    d.errors
    d.appearance(d.bodies[0]['name'], '#607c91')
    colour = d.bodies[0]['color']
    cc.app.view('iso')
    undo, builds = d._doc.undo_depth, d.build_stats()['features_built']
    cc.app.preferences('Theme')
    check('custom colours collapsed', not cc.app.visible_widget('theme:custom'))
    presets = [('studio', 'light'), ('drafting', 'light'), ('graphite', 'dark'), ('carbon', 'dark')]
    for i, (preset, mode) in enumerate(presets):
        cc.app.mouse('click', 40, 40, widget='theme:preset:' + str(i))
        check(preset + ' card applies profile', cc.app.ui_state()['theme_profile'] == preset)
        check(preset + ' sets mode', cc.app.theme() == mode)
        check(preset + ' summary', preset.title() in cc.app.widget_text('theme:summary'))
        check(preset + ' preserves appearance', d.bodies[0]['color'] == colour)
        check(preset + ' resets custom colours', cc.app.theme(body='steel') == dict(mode=mode, body='steel', accent='blue', usage='cad'))
        cc.app.theme('dark' if mode == 'light' else 'light')
        cc.app.theme(mode)
        check(preset + ' mode pair restores profile', cc.app.ui_state()['theme_profile'] == preset)
        if os.environ.get('CLEANCAD_SHOTS'):
            cc.app.grab_widget('preferences', os.path.join(os.environ['CLEANCAD_SHOTS'], preset + '-preferences.png'))
    cc.app.mouse('click', 5, 5, widget='theme:custom_toggle')
    check('custom colours expand', cc.app.visible_widget('theme:body:steel'))
    cc.app.mouse('click', 5, 5, widget='theme:accent:teal')
    check('custom override keeps workspace', cc.app.ui_state()['theme_profile'] == 'carbon')
    cc.app.key('Escape', widget='preferences')
    for preset, mode in presets:
        result = cc.app.theme(preset=preset)
        check(preset + ' Python API', result == dict(mode=mode, body='steel', accent='blue', usage='cad'))
        cc.app.command('fillet')
        cc.app.theme(preset=preset)
        check(preset + ' open tool survives', bool(cc.app.ui_state()['feature']))
        cc.app.key('Escape')
    try:
        cc.app.theme(preset='not-a-theme')
        check('unknown preset refused', False)
    except ValueError:
        check('unknown preset refused', True)
    check('no undo steps', d._doc.undo_depth == undo)
    check('no geometry rebuilds', d.build_stats()['features_built'] == builds)
except Exception:
    traceback.print_exc()
    checks['ran to end'] = False
print('RESULT ' + json.dumps({'checks': len(checks), 'failed': [k for k,v in checks.items() if not v], 'ok': all(checks.values())}), flush=True)
cc.app.quit()

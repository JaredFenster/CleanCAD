"""User bindings shared by sketch and solid commands follow the current editing mode."""
import json
import traceback
import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print('CHECK', name, 'ok' if ok else 'FAILED', '' if ok else repr(detail), flush=True)


def bind(command, key, alternate=''):
    cc.app.set_widget('keybindings:search', command)
    cc.app.click_row('keybindings:tree', command)
    cc.app.set_widget('keybindings:primary', key)
    cc.app.set_widget('keybindings:alternate', alternate)
    cc.app.mouse('click', 6, 6, widget='keybindings:apply')
    check(command + ' binding saved', 'saved' in cc.app.widget_text('keybindings:message').lower())


def invoke(command, key, sketch):
    cc.app.triggered()
    cc.app.key(key)
    state = cc.app.ui_state()
    ran = cc.app.triggered()
    right_mode = (state['sketch'] and not state['feature'] and state['sketch_editor']['tool_on']) if sketch else (
        not state['sketch'] and state['feature'])
    check(('sketch ' if sketch else 'solid ') + command + ' via ' + key, command in ran and right_mode,
          (ran, {k: state[k] for k in ('sketch', 'feature', 'tool', 'panels')}))
    cc.app.key('Escape')
    if sketch:
        if not cc.app.ui_state()['sketch']:
            cc.app.edit_sketch(s)
        cc.app.sketch_tool('select')


try:
    d = cc.Design('Context shortcuts')
    s = d.sketch('Base', 'XY')
    s.rect_center((0, 0), 40, 30)
    d.extrude('Block', s, 10)
    pairs = [('mirror', 'Shift+X'), ('circular_pattern', 'Shift+C'), ('rectangular_pattern', 'Shift+R'),
             ('fillet', 'Shift+F'), ('chamfer', 'Shift+H'), ('move_copy', 'Ctrl+Shift+M')]
    cc.app.preferences('Keybindings')
    cc.app.mouse('click', 6, 6, widget='keybindings:reset_all')
    for command, key in pairs:
        bind(command, key, 'Alt+X' if command == 'mirror' else '')
    # Distinct command IDs already use sketch priority; keep that alongside shared-ID dispatch.
    bind('offset_face', 'Shift+O')
    bind('offset', 'Shift+O')
    cc.app.key('Escape', widget='preferences')
    for command, key in pairs + [('offset_face', 'Shift+O')]:
        invoke(command, key, False)
    cc.app.edit_sketch(s)
    for command, key in pairs + [('offset', 'Shift+O'), ('mirror', 'Alt+X')]:
        invoke(command, key, True)
    cc.app.finish_sketch()
    invoke('mirror', 'Shift+X', False)
    invoke('mirror', 'Alt+X', False)
except Exception:
    traceback.print_exc()
    checks['completed'] = False
print('RESULT', json.dumps({'ok': all(checks.values()), 'checks': len(checks),
                           'failed': [name for name, ok in checks.items() if not ok]}), flush=True)
cc.app.quit()

"""Model-shaded additions, red cuts, single-layer hidden tint and graphics resets."""
import json
import os
from pathlib import Path
import traceback
import cleancad as cc

checks = {}
shots = Path(os.environ['CLEANCAD_SHOTS'])


def check(name, value, detail=None):
    checks[name] = bool(value)
    print('CHECK', name, bool(value), '' if value else detail, flush=True)


def pixel(path, point):
    x, y = cc.app.project(point)
    w, h = cc.app.view_size()
    return cc.app.image_pixel(str(path), x/w, y/h)


def shot(name):
    cc.app.mouse('move', 3, 3)
    cc.app.wait(80)
    path = shots/(name+'.png')
    cc.app.screenshot(str(path))
    return path


def distance(value):
    cc.app.set_widget('command:value_box', str(value))
    cc.app.wait(450)


try:
    cc.app.projection('orthographic')
    for theme in ('light', 'dark'):
        cc.app.theme(theme)
        d = cc.Design('Cut preview '+theme)
        d.box('Block', 40, 40, 20)
        if theme == 'dark':
            d.appearance('Body1', '#359278')
        plane = d.plane('Top', base='XY', offset=20)
        s = d.sketch('Cut profile', plane)
        s.rect((-6, -6), (6, 6))
        cc.app.hide('sketches')
        cc.app.hide('plane:'+d._feature('Top')['id'])
        cc.app.view('front')
        cc.app.fit()
        points = [(3, -20, z) for z in (7, 10, 13)]
        baseline = shot(theme+'-body')
        base = [pixel(baseline, p) for p in points]
        initial_volume = d.volume()
        cc.app.command('extrude')
        cc.app.wait(100)
        distance(6)
        if theme == 'light':
            cc.app.set_widget('command:operation', 'New Body')
            cc.app.wait(250)
            new_body = pixel(shot('new-body'), (3, -6, 23))
            check('new body uses the default model finish',
                  max(abs(a-b) for a,b in zip(new_body, base[2])) <= 4, (new_body, base[2]))
        cc.app.set_widget('command:operation', 'Join')
        cc.app.wait(250)
        added = shot(theme+'-join')
        # Parallel faces should have the same material and lighting, including
        # the explicit body appearance above. Sample away from the handle.
        exposed = pixel(added, (3, -6, 23))
        check(theme+' exposed addition matches its body',
              max(abs(a-b) for a,b in zip(exposed, base[2])) <= 4, (exposed, base[2]))
        arrow = cc.app.arrow('command:value_box')
        if arrow:
            (x, y), (x2, y2) = arrow
            w, h = cc.app.view_size()
            def handle_pixel(dx, dy):
                return cc.app.image_pixel(str(added), (x+dx)/w, (y-dy)/h)

            def blue(dx, dy):
                r, g, b = handle_pixel(dx, dy)
                return b > r + 60 and b > g + 30
            check(theme+' compact handle', 38 <= y-y2 <= 48 and abs(x-x2) <= 1, arrow)
            check(theme+' thick shaft and flared head',
                  blue(4, 10) and blue(-4, 10) and blue(9, 24) and blue(-9, 24))
            check(theme+' flat fill across shaft and head',
                  handle_pixel(-4, 10) == handle_pixel(4, 10) == handle_pixel(0, 29))
            cc.app.mouse('press', x+11, y-22)
            check(theme+' can grab the shoulder of the arrowhead', cc.app.ui_state()['feature_dialog']['dragging'])
            cc.app.mouse('release', x+11, y-22)
        else:
            check(theme+' extrude handle present', False)
        # An overlapping Join has no buried red pass. Switch this same tool to Cut below.
        distance(-16)
        joined = shot(theme+'-buried-join')
        check(theme+' join leaves the front face untinted',
              max(abs(a-b) for a,b in zip(pixel(joined, points[1]), base[1])) <= 2)
        cc.app.set_widget('command:operation', 'Cut')
        cc.app.wait(250)
        state = cc.app.ui_state()['feature_dialog']
        check(theme+' keeps the fast tool-only preview', state['tool_only'] and state['previewing'])
        check(theme+' uses the shared depth-aware preview', state.get('preview_style') == 'depth-aware' and state['tool_edges'] > 0)
        preview = shot(theme+'-hidden-cut')
        colors = [pixel(preview, p) for p in points]
        for i, (before, after) in enumerate(zip(base, colors)):
            expected = [round(a*.78 + b*.22) for a,b in zip(before, (255, 54, 54))]
            check(theme+' hidden fill is one translucent layer '+str(i), max(abs(a-b) for a,b in zip(expected, after)) <= 3,
                  dict(before=before, after=after, expected=expected))
        check(theme+' preview has not changed the solid', abs(d.volume()-initial_volume) < 1e-5)

        # A shorter tool must stop tinting the material below its new endpoint.
        distance(-4)
        short = shot(theme+'-short-cut')
        check(theme+' shortening removes the old ghost', max(abs(a-b) for a,b in zip(pixel(short, points[1]), base[1])) <= 2)
        # The part of a long tool outside the body is visible material, with a stronger tint.
        distance(-26)
        long = shot(theme+'-through-cut')
        hidden = pixel(long, points[1])
        visible = pixel(long, (3, -6, -3))
        check(theme+' exposed cut is red', visible[0] > max(visible[1:])+65, visible)
        check(theme+' visible tool is stronger than its hidden portion', visible[0]-visible[1] > hidden[0]-hidden[1]+8,
              dict(visible=visible, hidden=hidden))

        cc.app.reset_graphics()
        reset = shot(theme+'-reset')
        check(theme+' hidden preview survives graphics reset', pixel(reset, points[1]) == hidden)
        check(theme+' visible preview survives graphics reset', max(abs(a-b) for a,b in zip(pixel(reset, (3,-6,-3)), visible)) <= 1)
        cc.app.key('Escape')
        after = shot(theme+'-cancel')
        check(theme+' cancel removes all preview tint', max(abs(a-b) for a,b in zip(pixel(after, points[1]), base[1])) <= 2)
        check(theme+' cancel preserves the solid', abs(d.volume()-initial_volume) < 1e-5)
except Exception:
    traceback.print_exc()
    checks['ran to the end'] = False
print('RESULT '+json.dumps(dict(ok=all(checks.values()), checks=len(checks), failed=[k for k,v in checks.items() if not v])))
cc.app.quit()

"""Opaque finishes survive live refinement and anti-aliased visible edges."""
import json
import os
import struct
import traceback
import zlib
from pathlib import Path
import cleancad as cc

folder = Path(os.environ['CLEANCAD_SHOTS'])
checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print('CHECK', name, 'ok' if ok else 'FAILED', detail or '', flush=True)


def texture(name, color):
    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    path = folder / name
    raw = b''.join(b'\0' + bytes((*color, 255)) * 32 for _ in range(32))
    path.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', 32, 32, 8, 6, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b''))
    return path


def bright_pixels(path):
    data = path.read_bytes()
    offset = struct.unpack_from('<I', data, 10)[0]
    w, signed_h = struct.unpack_from('<ii', data, 18)
    h = abs(signed_h)
    bpp = struct.unpack_from('<H', data, 28)[0] // 8
    stride = (w * bpp + 3) & ~3
    colors = [data[p:p+3] for y in range(h//5, 4*h//5) for x in range(w//4, 3*w//4)
              for p in [offset + (h-1-y if signed_h > 0 else y)*stride + x*bpp]]
    return sum(min(c) > 100 for c in colors)


def live_color(index):
    # Markup captures the currently displayed frame without waiting for meshes
    # or materials. Ordinary screenshots deliberately settle and hide this race.
    cc.app.command('agent_markup')
    path = folder / ('live-%02d.png' % index)
    cc.app.grab_panel('markup:canvas', path)
    color = cc.app.image_pixel(path, .5, .5)
    cc.app.mouse('click', 8, 8, widget='markup:close')
    return color


try:
    cc.app.markups()
    cc.app.theme(preset='carbon')
    black = texture('opaque-black.png', (4, 4, 4))
    blue = texture('opaque-blue.png', (8, 24, 180))
    for kind in ('block', 'ring'):
        d = cc.Design('Material edge ' + kind)
        if kind == 'block': d.box('Block', 50, 40, 25)
        else: d.torus('Ring', 60, 18)
        d.appearance('Body1', '#ffffff', texture=black, roughness=1, metallic=0)
        cc.app.hide('origin', 'construction', 'sketches')
        cc.app.mouse('move', 3, 3)
        cc.app.view('iso', zoom=1.4)
        counts = {}
        for style in ('shaded', 'shaded_with_visible_edges_only'):
            cc.app.command('action/display/visual_style/' + style)
            path = folder / (kind + '-' + style + '.bmp')
            cc.app.screenshot(path)
            counts[style] = bright_pixels(path)
        check(kind + ': edges do not expose the bright body below its finish', counts['shaded_with_visible_edges_only'] <= counts['shaded'] + 5, counts)
        cc.app.close(d, answer='discard')

    d = cc.Design('Live refined finish')
    d.torus('Curved surface', 100, 45)
    d.appearance('Body1', '#ffffff', texture=blue, roughness=1, metallic=0)
    part = folder / 'blue-ring.ccd'
    d.save(part)
    cc.app.close(d, answer='discard')
    d = cc.Design('Refined finish assembly', kind='assembly')
    with d.batch('Repeated curved parts', strict=True):
        for x in range(-2, 3):
            for z in range(-2, 3):
                d.insert_design(part, transform=(x*330, 0, z*330), grounded=True)
    cc.app.hide('origin', 'construction', 'sketches')
    cc.app.command('action/display/visual_style/shaded')
    cc.app.view('front')
    cc.app.screenshot(folder / 'ready.png')
    before = cc.app.ui_state()['frame_stats']['triangles']
    colors = []
    triangles = []
    for index in range(60):
        if index % 10 == 0:
            cc.app.view('front', zoom=(12, 40, 120, 240, 40, 1)[index//10])
        cc.app.wait(8)
        colors.append(live_color(index))
        triangles.append(cc.app.ui_state()['frame_stats']['triangles'])
    flashes = [(i, c) for i, c in enumerate(colors) if c[2] < c[0] + 50]
    check('live material remains visible while refined meshes arrive', not flashes, flashes[:12])
    check('live sequence actually refines the geometry', max(triangles) > before, (before, max(triangles)))
    (folder / 'refinement.json').write_text(json.dumps({'colors': colors, 'triangles': triangles, 'flashes': flashes}, indent=2))
    d.save(folder / 'refined-finish.cca')
    cc.app.close(d, answer='discard')

    # Retaining a mesh/finish pair must not retain an old B-rep after an edit.
    d = cc.Design('Edited material geometry')
    d.param('axial_length', '10 mm')
    d.cylinder('Editable cylinder', 60, 'axial_length')
    assert not d.errors, d.errors
    d.appearance('Body1', '#ffffff', texture=blue, roughness=1, metallic=0)
    cc.app.hide('origin', 'construction', 'sketches')
    cc.app.view('front', zoom=60)
    cc.app.screenshot(folder / 'before-edit-close.png')
    cc.app.view('front', zoom=.5)
    cc.app.screenshot(folder / 'before-edit.png')
    x, y = cc.app.project((0, 0, 25))
    w, h = cc.app.view_size()
    before_edit = cc.app.image_pixel(folder / 'before-edit.png', x/w, y/h)
    d.set(axial_length='30 mm')
    cc.app.screenshot(folder / 'after-edit.png')
    after_edit = cc.app.image_pixel(folder / 'after-edit.png', x/w, y/h)
    check('geometry edits replace the retained mesh and its finish',
          before_edit[2] < before_edit[0]+50 and after_edit[2] > after_edit[0]+50,
          (before_edit, after_edit))
    d.appearance('Body1', None)
    cc.app.screenshot(folder / 'removed-finish.png')
    removed = cc.app.image_pixel(folder / 'removed-finish.png', x/w, y/h)
    check('removing a finish releases the retained presentation', removed[2] < removed[0]+50, removed)
except Exception:
    traceback.print_exc()
    checks['scenario completed'] = False

print('RESULT ' + json.dumps({'ok': all(checks.values()), 'checks': len(checks), 'failed': [k for k, v in checks.items() if not v]}), flush=True)
cc.app.quit()

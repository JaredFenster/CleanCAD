"""Opaque textured edges and material-heavy zooms stay clean and responsive."""
import json, math, os, struct, time, traceback, zlib
from pathlib import Path
import cleancad as cc

folder=Path(os.environ['CLEANCAD_SHOTS'])
checks={}
def check(name,ok,detail=None):
    checks[name]=bool(ok)
    print('CHECK',name,'ok' if ok else 'FAILED',str(detail)[:800] if detail is not None else '',flush=True)
def png(path, checker=False):
    def chunk(k,d):return struct.pack('>I',len(d))+k+d+struct.pack('>I',zlib.crc32(k+d))
    raw=b''.join(b'\0'+b''.join(bytes(((255 if (x+y)%2 else 0),)*3+(255,)) if checker else bytes((4,4,4,255)) for x in range(32)) for y in range(32))
    path.write_bytes(b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',32,32,8,6,0,0,0))+chunk(b'IDAT',zlib.compress(raw))+chunk(b'IEND',b''))
def rgb(path):
    data=path.read_bytes();off=struct.unpack_from('<I',data,10)[0];w,h=struct.unpack_from('<ii',data,18)
    bpp=struct.unpack_from('<H',data,28)[0]//8;stride=(w*bpp+3)&~3
    return w,abs(h),[tuple(data[off+(abs(h)-1-y if h>0 else y)*stride+x*bpp:off+(abs(h)-1-y if h>0 else y)*stride+x*bpp+3]) for y in range(abs(h)) for x in range(w)]
try:
    cc.app.theme(preset='carbon');cc.app.markups()
    d=cc.Design('Opaque texture edge regression')
    d.box('Sharp block',50,40,25)
    cc.app.hide('origin','construction','sketches')
    cc.app.command('action/display/visual_style/shaded')
    cc.app.mouse('move',3,3);cc.app.view('iso',zoom=1.4)
    tex=folder/'opaque-black.png';png(tex)
    d.appearance('Body1','#ffffff',texture=tex,roughness=1,metallic=0)
    cc.app.wait(200);cc.app.screenshot(folder/'opaque-black.png.bmp')
    w,h,pix=rgb(folder/'opaque-black.png.bmp')
    region=[pix[y*w+x] for y in range(h//5,h*4//5) for x in range(w//4,w*3//4)]
    bright=sum(min(p)>90 for p in region)
    check('opaque dark texture has no bright base-coat outline',bright<5,{'bright_pixels':bright,'max':max(max(p) for p in region)})
    cc.app.screenshot(folder/'opaque-edge.png')
    d.save(folder/'edge-regression.ccd')
    cc.app.close(d,answer='discard')

    d=cc.Design('Rough finish grazing edge regression')
    d.torus('Rough ring',60,18)
    cc.app.hide('origin','construction','sketches');cc.app.view('iso',zoom=1.25)
    d.appearance('Body1','#ffffff',texture=tex,roughness=1,metallic=0)
    cc.app.mouse('move',3,3);cc.app.wait(200)
    cc.app.screenshot(folder/'rough-ring.bmp')
    w,h,pix=rgb(folder/'rough-ring.bmp')
    bright=sum(min(pix[y*w+x])>90 for y in range(h//5,h*4//5) for x in range(w//4,w*3//4))
    check('rough dark finish has no artificial white grazing rim',bright<5,{'bright_pixels':bright})
    cc.app.screenshot(folder/'rough-ring.png')
    d.save(folder/'rough-ring.ccd');cc.app.close(d,answer='discard')

    d=cc.Design('Texture minification regression')
    d.box('Fine weave sample',120,90,2)
    cc.app.hide('origin','construction','sketches');cc.app.view('top',zoom=1.3)
    checker=folder/'fine-checker.png';png(checker,checker=True)
    d.appearance('Body1','#ffffff',texture=checker,texture_scale=.2,roughness=1,metallic=0)
    cc.app.screenshot(folder/'minification.bmp')
    w,h,pix=rgb(folder/'minification.bmp')
    patch=[pix[y*w+x][0] for y in range(h//2-40,h//2+40) for x in range(w//2-40,w//2+40)]
    check('subpixel texture detail is filtered without jagged bands',max(patch)-min(patch)<4,{'min':min(patch),'max':max(patch)})
    cc.app.screenshot(folder/'minification.png');cc.app.close(d,answer='discard')

    d=cc.Design('Textured loft navigation regression')
    with d.batch('Curved material fixture',strict=True):
        sections=[]
        for i,(x,wy,wz) in enumerate([(-90,25,30),(-60,65,50),(0,80,55),(60,65,50),(90,25,30)]):
            plane=d.plane('Station '+str(i),base='YZ',offset=x)
            s=d.sketch('Oval '+str(i),plane);s.ellipse((0,0),(wy/2,0),wz/2);sections.append(s)
        d.loft('Curved plenum',sections)
    cc.app.hide('origin','construction','sketches');cc.app.view('iso');cc.app.wait(300)
    base=cc.app.ui_state();samples=[]
    d.appearance('Body1',preset='carbon_fiber')
    for zoom in (1.8,3.0,1.2,2.5,1.0):
        t=time.perf_counter();cc.app.view('iso',zoom=zoom);cc.app.wait(180)
        state=cc.app.ui_state();samples.append((time.perf_counter()-t)*1000)
    after=cc.app.ui_state()
    recent=[r for r in after['stalls']['recent'] if r['n']>base['stalls']['count']]
    check('zoom does not stall the window for 250ms',not any(r['ms']>250 for r in recent),recent)
    check('zoom input and event delivery remain responsive',max(samples)<750,samples)
    cc.app.screenshot(folder/'textured-loft.png')
    check('capture waits for the latest prepared materials',not cc.app.ui_state().get('pictures',{}).get('pending',False))
    (folder/'navigation.json').write_text(json.dumps({'zoom_ms':samples,'before':base['stalls'],'after':after['stalls']},indent=2))
    d.save(folder/'navigation-regression.ccd')
    # A late background result must never overwrite the next document's finish.
    for color in ('#2010e0','#10e020','#f02020'):
        d.appearance('Body1',color,roughness=.8,texture=tex)
    next_doc=cc.Design('Latest material publication')
    next_doc.box('Visible block',80,60,20)
    for color in ('#2010e0','#10e020','#f02020'):
        next_doc.appearance('Body1',color,roughness=.8)
    cc.app.hide('origin','construction','sketches');cc.app.view('top')
    cc.app.screenshot(folder/'latest-material.png')
    color=cc.app.image_pixel(folder/'latest-material.png',.5,.5)
    check('latest finish survives queued work and document switches',color[0]>color[1]+80 and color[0]>color[2]+80,color)
    before_reset=color
    cc.app.reset_graphics();cc.app.screenshot(folder/'latest-reset.png')
    color=cc.app.image_pixel(folder/'latest-reset.png',.5,.5)
    check('material samplers survive graphics reset',max(abs(a-b) for a,b in zip(color,before_reset))<=1,(before_reset,color))
except Exception:
    traceback.print_exc();checks['scenario completed']=False
print('RESULT '+json.dumps({'ok':all(checks.values()),'checks':len(checks),'failed':[n for n,v in checks.items() if not v]}),flush=True)
cc.app.quit()

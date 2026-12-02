"""The view's graphics device started again (what the view does by itself when a frame finds it lost: an NVIDIA driver reset
left the view white for good): every GPU resource made again, the model drawn as before, picking and a sketch's overlay too.
cleancad --no-recover --size 1400x900 --python <this>
"""
import json
import os
import traceback

import cleancad as cc

SHOTS = os.environ.get("CLEANCAD_SHOTS", ".")
checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if ok or detail is None else ascii(detail)[:600], flush=True)


def pixel(path, xyz):
    x, y = cc.app.project(xyz)
    w, h = cc.app.view_size()
    return cc.app.image_pixel(path, x / w, y / h)


try:
    cc.app.theme("light")
    d = cc.Design("reset")
    s = d.sketch("s", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("E", s, 10)
    d.appearance("Body1", "#c03030")
    cc.app.view("home")
    cc.app.wait(400)
    before = os.path.join(SHOTS, "graphics_before.png")
    cc.app.screenshot(before)
    p0 = pixel(before, (20, 15, 10))
    r = cc.app.reset_graphics()
    check("the device started again", r["ok"] and r["restarts"] == 1, r)
    cc.app.wait(400)
    after = os.path.join(SHOTS, "graphics_after.png")
    cc.app.screenshot(after)
    p1 = pixel(after, (20, 15, 10))
    check("the body drawn as before (its top's colour)", p0 == p1 and p1[0] > p1[1] + 40, (p0, p1))
    hit = cc.app.pick(*cc.app.project((20, 15, 10)))
    check("picking still finds the body", hit and hit.get("kind") == "face", hit)
    # Twice more, then a new body: uploaded on the new device.
    cc.app.reset_graphics()
    r = cc.app.reset_graphics()
    check("restarts counted", r["restarts"] == 3, r)
    s2 = d.sketch("s2", "XY")
    s2.circle((70, 15), r=8)
    d.extrude("E2", s2, 20)
    cc.app.view("home")
    cc.app.wait(400)
    third = os.path.join(SHOTS, "graphics_third.png")
    cc.app.screenshot(third)
    p2 = pixel(third, (70, 15, 20))
    bg = pixel(third, (70, 60, 0))
    check("a body made after it is drawn", p2 != bg, (p2, bg))
    # The sketch overlay (text, dimensions) on the new device.
    cc.app.edit_sketch(s2)
    cc.app.wait(800)
    cc.app.reset_graphics()
    cc.app.wait(400)
    sk = os.path.join(SHOTS, "graphics_sketch.png")
    cc.app.screenshot(sk)
    check("sketch mode draws after it", os.path.getsize(sk) > 1000)
    cc.app.finish_sketch()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

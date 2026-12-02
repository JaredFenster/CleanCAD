# Orbit, Fusion's: about the point on the model under the cursor where the orbit starts (that point stays put on screen),
# off the model about the middle of what's shown; a marker on the pivot while orbiting; Z stays up; scripted views as before.
#   QT_QPA_PLATFORM=offscreen cleancad --no-recover --size 1400x900 --python tests/app/orbit_pivot_ui.py
# Prints RESULT {..., "ok": ...}.
import json
import math
import os
import traceback

import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def near(a, b, tol):
    return a is not None and b is not None and math.dist(a, b) <= tol


def orbit(x, y, steps, dx, dy, during=None):
    """A middle drag (SolidWorks' scheme, the default: middle = orbit) from (x, y) by (dx, dy) in `steps` moves."""
    cc.app.mouse("move", x, y)
    cc.app.mouse("press", x, y, button="middle")
    for i in range(1, steps + 1):
        cc.app.mouse("drag", x + dx * i / steps, y + dy * i / steps, button="middle")
        if during:
            during(i)
    cc.app.mouse("release", x + dx, y + dy, button="middle")
    cc.app.wait(30)


def run():
    d = cc.Design("orbit")
    s = d.sketch("base", "XY")
    s.rect((10, 10), (70, 50))   # off the origin: the model's middle isn't (0, 0, 0)
    d.extrude("block", s, "20 mm")
    d.errors
    cc.app.hide("sketches")
    cc.app.view("iso")
    cc.app.wait(80)
    lo, hi = d.bodies[0]["bbox"]
    centre = [(a + b) / 2 for a, b in zip(lo, hi)]
    w, h = cc.app.view_size()
    sx, sy = cc.app.project(centre)
    check("a scripted view frames the model (its middle in the view's middle)", abs(sx - w / 2) < 3 and abs(sy - h / 2) < 3, (sx, sy, w, h))

    # On the model: the point under the press stays where it is through the drag.
    corner = (64, 16, 20)   # near a corner of the top, far from the middle
    x, y = cc.app.project(corner)
    hit = cc.app.pick(x, y)
    check("there's the model under the press", hit is not None and hit.get("point"), hit)
    p = hit["point"]
    far = cc.app.project((10, 50, 0))
    drifts, states = [], []

    def during(i):
        drifts.append(math.dist(cc.app.project(p), (x, y)))
        states.append(cc.app.ui_state()["orbit"])
        if i == 3:
            shot = os.path.join(os.environ.get("TEMP", "/tmp"), "cc_orbit_pivot.png")
            cc.app.screenshot(shot)
            r, g, b = cc.app.image_pixel(shot, x / w, y / h)
            check("the pivot's marker is drawn on it while orbiting", g > r + 40 and g > b + 30, (r, g, b))

    orbit(x, y, 8, 160, 60, during)
    check("orbiting, it says so", all(st["active"] for st in states), states[:2])
    check("the pivot is the point on the model under the press", all(near(st["pivot"], p, 0.5) for st in states), (states[0]["pivot"], p))
    check("that point stays where it was on screen through the drag", max(drifts) < 1.5, [round(v, 2) for v in drifts])
    check("the view did turn", math.dist(cc.app.project((10, 50, 0)), far) > 30, (far, cc.app.project((10, 50, 0))))
    check("after the drag, no marker", not cc.app.ui_state()["orbit"]["active"])
    # Z stays up (a turntable): a vertical line in the world is vertical on screen.
    a, b = cc.app.project(centre), cc.app.project([centre[0], centre[1], centre[2] + 10])
    check("Z is still up", abs(a[0] - b[0]) < 0.6 and b[1] < a[1], (a, b))

    # The same speed as before: 0.35 degrees a pixel about Z (a horizontal drag of 100 px turns the view 35 degrees).
    cc.app.view("top")
    cc.app.wait(60)
    x, y = cc.app.project(centre[:2] + [20])
    v0 = [u - v for u, v in zip(cc.app.project((70, 30, 20)), cc.app.project((10, 30, 20)))]
    orbit(x, y, 5, 100, 0)
    v1 = [u - v for u, v in zip(cc.app.project((70, 30, 20)), cc.app.project((10, 30, 20)))]
    turned = abs(math.degrees(math.atan2(v1[1], v1[0]) - math.atan2(v0[1], v0[0])))
    turned = min(turned, 360 - turned)
    check("an even speed: 100 px turns it 35 degrees", abs(turned - 35) < 1.0, turned)

    # Off the model: about the middle of what's shown, not empty space behind it.
    cc.app.view("iso")
    cc.app.wait(60)
    ex, ey = 60, h - 60
    check("nothing under the corner of the view", cc.app.pick(ex, ey) is None)
    at = cc.app.project(centre)
    states.clear()
    drifts.clear()

    def during2(i):
        states.append(cc.app.ui_state()["orbit"])
        drifts.append(math.dist(cc.app.project(centre), at))

    orbit(ex, ey, 6, 120, -40, during2)
    check("off the model it pivots about the model's middle", all(near(st["pivot"], centre, 0.5) for st in states), (states[0], centre))
    check("which stays where it was on screen", max(drifts) < 1.5, [round(v, 2) for v in drifts])

    # Panning (Ctrl + middle) isn't orbiting: no pivot marker.
    states.clear()
    cc.app.mouse("press", 400, 300, button="middle", modifiers="ctrl")
    cc.app.mouse("drag", 440, 320, button="middle", modifiers="ctrl")
    states.append(cc.app.ui_state()["orbit"])
    cc.app.mouse("release", 440, 320, button="middle", modifiers="ctrl")
    check("a pan shows no pivot", not states[0]["active"], states)
    # The ViewCube's home and the scripted views are as they were.
    cc.app.view("front")
    cc.app.wait(60)
    a, b = cc.app.project(centre), cc.app.project([centre[0] + 10, centre[1], centre[2]])
    check("front still looks along +Y (X to the right), framed", abs(a[0] - w / 2) < 3 and b[0] > a[0] + 5 and abs(b[1] - a[1]) < 0.6, (a, b))


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

"""Extrude's arrow, dragged as SolidCraft's: round steps that follow the zoom (1, 2 or 5 x 10^n near a fortieth of the view's
half height), Alt or Ctrl for a free drag; the tip within 8 px of a flat face parallel to the profile, over it, takes that
face's distance exactly (the face outlined while it rests there); Esc in a drag puts the value back; the operation is latched
per side (a cut dragged on through the block's far side stays a cut; back through zero it's decided afresh); the taper handle
beside the arrow tilts the walls in whole degrees. cleancad --no-recover --size 1400x900 --python <this>
"""
import json
import math
import os
import traceback

import cleancad as cc

SHOTS = os.environ.get("CLEANCAD_SHOTS", ".")
checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if ok or detail is None else ascii(detail)[:400], flush=True)


def state():
    return cc.app.ui_state().get("feature_dialog") or {}


def op():
    return cc.app.widget_text("command:operation")


def box():
    return cc.app.widget_text("command:value_box")


def value(text):
    try:
        return float(text.split()[0])
    except Exception:
        return None


def click(p):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(250)


class Arrow:
    """The arrow on screen (along +Z from base): grabbed 30 px past its value point, along the arrow."""

    def __init__(self, base, length):
        x0, y0 = cc.app.project((base[0], base[1], base[2] + length))
        x1, y1 = cc.app.project((base[0], base[1], base[2] + length + 5))
        n = math.hypot(x1 - x0, y1 - y0)
        self.ux, self.uy = (x1 - x0) / n, (y1 - y0) / n
        self.base = base
        self.grab = (x0 + self.ux * 30, y0 + self.uy * 30)

    def at(self, height):
        x, y = cc.app.project((self.base[0], self.base[1], self.base[2] + height))
        return x + self.ux * 30, y + self.uy * 30


def run():
    # A block 40 x 30 x 10, a sketch on its top with a 10 x 10 square; a second, lower block beside it to stop at.
    d = cc.Design("drag")
    b = d.sketch("b", "XY")
    b.rect((0, 0), (40, 30))
    d.extrude("blk", b, "10 mm")
    t = d.sketch("t", d.faces().normal("+Z").max("Z").first)
    t.rect((10, 10), (20, 20))
    cc.app.view("home")
    cc.app.wait(300)
    cc.app.command("extrude")
    cc.app.wait(300)
    click((15, 15, 10))
    cc.app.set_widget("command:value_box", "5")
    cc.app.wait(400)
    st = state()
    step = st.get("drag_step")
    print("STATE", st, flush=True)
    check("the drag step is 1, 2 or 5 x 10^n", step and round(step / 10 ** math.floor(math.log10(step)), 6) in (1, 2, 5), step)

    arrow = Arrow((15, 15, 10), 5)
    cc.app.mouse("move", *arrow.grab)
    cc.app.wait(100)
    cc.app.mouse("press", *arrow.grab)
    cc.app.wait(50)
    check("pressed on the arrow: a drag", state().get("dragging"), state())
    check("the block's bottom is a stop (10 below the top)", any(abs(s + 10) < 1e-6 for s in state().get("stops", [])), state().get("stops"))
    # Up to an off-step height: the value lands on the step.
    cc.app.mouse("drag", *arrow.at(7.3 + step * 0.2))
    cc.app.wait(150)
    v = value(box())
    check("dragged: the value is a whole number of steps", v is not None and abs(v / step - round(v / step)) < 1e-6, (box(), step))
    # Alt held: free.
    cc.app.mouse("drag", *arrow.at(7.3), modifiers="alt")
    cc.app.wait(150)
    v = value(box())
    check("Alt: free (not on a step)", v is not None and abs(v / step - round(v / step)) > 1e-3, (box(), step))
    cc.app.mouse("drag", *arrow.at(7.3), modifiers="ctrl")
    cc.app.wait(150)
    check("Ctrl: free too", value(box()) is not None and abs(value(box()) / step - round(value(box()) / step)) > 1e-3, box())
    # Down into the block: Cut, latched; on through its bottom (-10) to -14: still Cut, and near -10 it stops there exactly.
    for h in (3, 1, -1, -3, -5, -7):
        cc.app.mouse("drag", *arrow.at(h))
        cc.app.wait(120)
    cc.app.wait(600)
    check("into the block: Cut", op() == "Cut", (op(), state()))
    cc.app.mouse("drag", *arrow.at(-10.0 + 0.6 * step))
    cc.app.wait(200)
    st = state()
    check("near the bottom face: stopped there exactly", st.get("stop") is not None and abs(st["stop"] + 10) < 1e-6 and abs(value(box()) + 10) < 1e-6,
          (box(), st))
    cc.app.screenshot(os.path.join(SHOTS, "extrude_drag_stop.png"))
    for h in (-11, -12, -13, -14):
        cc.app.mouse("drag", *arrow.at(h))
        cc.app.wait(150)
    cc.app.wait(600)
    check("on through the far side: still Cut (latched)", op() == "Cut", (op(), state().get("latch")))
    check("off the face: no stop", state().get("stop") is None, state())
    # Esc in the drag: the value back as it was (5), still open.
    cc.app.key("Escape")
    cc.app.wait(300)
    check("Esc in a drag puts the value back", value(box()) == 5 and not state().get("dragging"), (box(), state()))
    cc.app.mouse("release", *arrow.at(-14))
    cc.app.wait(300)
    check("and the dialog is still open", cc.app.visible_widget("command:value_box"))
    # Back up: Join again (out of the block, decided afresh on this side).
    cc.app.wait(600)
    check("back above: Join", op() == "Join", (op(), state().get("latch")))

    # A drag through zero decides afresh: down to -4 (Cut), up to +4 (Join).
    arrow = Arrow((15, 15, 10), 5)
    cc.app.mouse("move", *arrow.grab)
    cc.app.mouse("press", *arrow.grab)
    seen = []
    for i in range(19):
        cc.app.mouse("drag", *arrow.at(5 - i * 0.5))
        cc.app.wait(60)
        now = op()
        if not seen or seen[-1] != now:
            seen.append(now)
    cc.app.wait(600)
    if seen[-1] != op():
        seen.append(op())
    check("down through the face: Join then Cut", seen == ["Join", "Cut"], (seen, state()))
    cc.app.mouse("release", *arrow.at(-4))
    cc.app.wait(300)

    # The taper handle: beside the arrow's base; dragged sideways, whole degrees.
    st = state()
    check("a taper handle", st.get("taper") is not None, st)
    if st.get("taper"):
        tx, ty = st["taper"]
        cc.app.mouse("move", tx, ty)
        cc.app.wait(80)
        cc.app.mouse("press", tx, ty)
        for k in range(1, 6):
            cc.app.mouse("drag", tx - 6 * k, ty)
            cc.app.wait(60)
        cc.app.wait(200)
        taper = cc.app.widget_text("command:taper_angle")
        print("TAPER", taper, flush=True)
        a = value(taper)
        check("the taper follows the handle, in whole degrees", a is not None and a != 0 and abs(a - round(a)) < 1e-9, taper)
        cc.app.screenshot(os.path.join(SHOTS, "extrude_drag_taper.png"))
        # Far in: stopped short of the sides meeting (the 10 mm square's inradius 5 over the 4 mm depth: atan(0.99 * 5 / 4)).
        for k in range(1, 8):
            cc.app.mouse("drag", tx + 80 * k, ty)
            cc.app.wait(40)
        cc.app.wait(200)
        a = value(cc.app.widget_text("command:taper_angle"))
        limit = math.degrees(math.atan(0.99 * 5 / 4))
        check("dragged far in: held short of closing up", a is not None and -limit - 1e-6 <= a <= -limit + 1.5, (a, -limit))
        cc.app.mouse("release", tx + 560, ty)
        cc.app.wait(600)
    cc.app.key("Escape")
    cc.app.wait(300)
    check("Esc closes it", not cc.app.visible_widget("command:value_box"))
    check("nothing was added", len(d.timeline()) == 3, d.timeline())


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

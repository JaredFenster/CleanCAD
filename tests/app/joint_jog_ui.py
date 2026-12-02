"""Jog handles at a joint's origin (cc/ui/JointJog.h): a revolute joint with limits, a slider with limits, a cylindrical and a
ball, each selected (its glyph, or its cell on the timeline) and jogged by scripted mouse drags.

  - selected, the handles stand at the joint's origin (ui_state()["jog"]): a ring per rotation, an arrow per slide;
  - the ring's knob dragged: the value in 5 degree steps and the part following, live (uncommitted); released, it's
    pending (Fusion's: Capture Position keeps it, d.undo puts it back); Alt drags it free; past a limit it stops there ("at limit"); Esc mid-drag puts it back;
  - the arrow's knob dragged: the slide in the zoom's steps; its limit holds;
  - a value typed in the box (a double-click on the knob) drives it there;
  - nothing shown with no joint selected, nor with a dialog open;
  - pixels: the ring and the knob are drawn (light and dark), and a screenshot of each joint kind's handles is kept
    (JOG_SHOTS: where; default the temp folder).

cleancad --no-recover --size 1400x900 --python tests/app/joint_jog_ui.py   (prints RESULT {..., "ok": ...})
"""
import math
import os
import tempfile
import traceback

import cleancad as cc

SHOTS = os.environ.get("JOG_SHOTS") or tempfile.gettempdir()
os.makedirs(SHOTS, exist_ok=True)
checks = []
failed = []


def check(name, ok, detail=""):
    checks.append(name)
    print("CHECK", name, bool(ok), "" if ok else detail, flush=True)
    if not ok:
        failed.append({"check": name, "detail": str(detail)})


def jog():
    return cc.app.ui_state().get("jog")


def select(key):
    cc.app.select([{"kind": "reference", "id": "joint:" + key}])
    cc.app.wait(150)


def ring_point(h, deg):
    t = math.radians(deg)
    c, u, v, r = h["center"], h["u"], h["v"], h["radius"]
    return cc.app.project(tuple(c[i] + r * (math.cos(t) * u[i] + math.sin(t) * v[i]) for i in range(3)))


def arrow_point(h, mm):
    # Where the knob would be with the slide `mm` further on (the arrow rides the part).
    c, a, n = h["center"], h["axis"], h["length"]
    return cc.app.project(tuple(c[i] + a[i] * (n + mm) for i in range(3)))


def handle(kind, name=None):
    j = jog()
    for h in (j or {}).get("handles", []):
        if h["kind"] == kind and (name is None or h["value_name"] == name):
            return h
    return None


def drag_ring(h, to_degs, modifiers="", release=True):
    """Press the ring's knob and drag it round through these angles (degrees, on the ring)."""
    kx, ky = h["knob"]
    cc.app.mouse("move", kx, ky)
    cc.app.mouse("press", kx, ky)
    for deg in to_degs:
        x, y = ring_point(h, deg)
        cc.app.mouse("drag", x, y, modifiers=modifiers)
    if release:
        x, y = ring_point(h, to_degs[-1])
        cc.app.mouse("release", x, y)


def undo_to(depth):
    """Undoes back to that depth (a jog's moves are pending: undo takes them back first; nothing else goes if none did)."""
    while d._doc.undo_depth > depth or d.position_pending:
        if not d.undo():
            break
    cc.app.wait(300)


def rotation_of(path):
    w = d.world(path)
    return math.degrees(math.atan2(w[4], w[0]))


def coloured_near(path, x, y, radius, want, tol=60):
    """How many pixels within `radius` px of (x, y) (logical px) are near the colour `want` (r, g, b)."""
    w, h = cc.app.view_size()
    n = 0
    for dy in range(-radius, radius + 1):
        for dx in range(-radius, radius + 1):
            p = cc.app.image_pixel(path, (x + dx) / w, (y + dy) / h)
            if abs(p[0] - want[0]) + abs(p[1] - want[1]) + abs(p[2] - want[2]) < tol:
                n += 1
    return n


try:
    d = cc.Design("Jog")

    def part(name, w, h, t, centred=False, start=0):
        before = {o["path"] for o in d.occurrences}
        s = d.sketch(name + "Sketch", "XY")
        if centred:
            s.rect((-w / 2, -h / 2), (w / 2, h / 2))
        else:
            s.rect((start, -h / 2), (start + w, h / 2))
        d.extrude(name, s, t, op="component")
        return next(o["path"] for o in d.occurrences if o["path"] not in before)

    arm = part("Arm", 40, 8, 4, start=14)   # (clear of its origin: the ring's knob is seen)
    block = part("Block", 16, 10, 6, centred=True)
    pin = part("Pin", 30, 6, 6)
    knob = part("Knob", 24, 6, 6)
    d.joint("Hinge", "revolute", a=("", d.origin(point=(0, 0, 0))), b=arm, limits={"rotation": ("-90 deg", "90 deg", "0 deg")})
    d.joint("Slide", "slider", a=("", d.origin(point=(90, 0, 0), z=(1, 0, 0), x=(0, 1, 0))), b=block,
            limits={"slide": ("-15 mm", "25 mm", "0 mm")})
    d.joint("Cyl", "cylindrical", a=("", d.origin(point=(0, 80, 0))), b=pin)
    d.joint("Ball", "ball", a=("", d.origin(point=(90, 80, 0))), b=knob)
    check("the joints build", d.errors == {}, d.errors)
    keys = {j["name"]: j["key"] for j in d.joints}
    cc.app.view("iso")
    cc.app.fit()
    cc.app.wait(400)

    # ---- Nothing shown with nothing selected; the joints' glyphs are there to click.
    cc.app.select([])
    cc.app.wait(150)
    check("nothing shown with no joint selected", jog() is None, jog())
    ox, oy = cc.app.project((0, 0, 0))
    hits = cc.app.pick_list(ox, oy)
    check("a joint's glyph picks at its origin", any(h.get("id") == "joint:" + keys["Hinge"] for h in hits),
          [h.get("id") or h.get("hit") for h in hits])

    # ---- The revolute joint: a ring at its origin, its limits.
    select(keys["Hinge"])
    j = jog()
    check("the hinge's handles show", j is not None and j["joint"] == keys["Hinge"] and j["type"] == "revolute", j)
    ring = handle("ring")
    check("one ring, no arrow", ring is not None and len(j["handles"]) == 1, j)
    check("at the joint's origin", j and abs(j["origin"][0]) < 1e-6 and abs(j["origin"][1]) < 1e-6 and abs(j["origin_px"][0] - ox) < 1.5
          and abs(j["origin_px"][1] - oy) < 1.5, j)
    check("its limits", ring and abs(ring["min"] + 90) < 1e-6 and abs(ring["max"] - 90) < 1e-6, ring)
    r_px = math.hypot(ring["knob"][0] - ring["center_px"][0], ring["knob"][1] - ring["center_px"][1])
    check("a fixed size on screen (35 px radius, the knob on it)", 15 < r_px < 45, r_px)
    cc.app.view("iso", zoom=2)
    cc.app.wait(300)
    ring2 = handle("ring")
    r2_px = math.hypot(ring2["knob"][0] - ring2["center_px"][0], ring2["knob"][1] - ring2["center_px"][1])
    check("the same size zoomed in", abs(r2_px - r_px) < 3, (r_px, r2_px))
    cc.app.view("iso")
    cc.app.fit()
    cc.app.wait(300)

    # Hovered: hot, the chip.
    ring = handle("ring")
    cc.app.mouse("move", *ring["knob"])
    check("hovered, the knob is hot", handle("ring")["hot"], handle("ring"))
    depth = d._doc.undo_depth

    # Dragged round to 37 degrees: 35 (5 degree steps), the arm following, live.
    drag_ring(ring, [12, 25, 37], release=False)
    live = jog()
    check("dragging", live and live["dragging"], live)
    check("5 degree steps while dragged", abs(d.joint_value("Hinge") - 35) < 1e-6, d.joint_value("Hinge"))
    check("the arm follows, live", abs(rotation_of(arm) - 35) < 1e-3, rotation_of(arm))
    check("the knob follows", abs(handle("ring")["value"] - 35) < 1e-6 and handle("ring")["text"] == "35.0°", handle("ring"))
    x, y = ring_point(ring, 37)
    cc.app.mouse("release", x, y)
    cc.app.wait(200)
    check("released: pending, no undo step of its own (Capture Position keeps it)", d._doc.undo_depth == depth and d.position_pending,
          (depth, d._doc.undo_depth, d.position_pending))
    check("released: it stays", abs(d.joint_value("Hinge") - 35) < 1e-6, d.joint_value("Hinge"))
    d.undo()
    cc.app.wait(300)
    check("undo puts it back", abs(d.joint_value("Hinge")) < 1e-6 and abs(rotation_of(arm)) < 1e-3, d.joint_value("Hinge"))

    # Alt: free (tenths).
    ring = handle("ring")
    base = d._doc.undo_depth
    drag_ring(ring, [15, 37.3], modifiers="alt")
    cc.app.wait(200)
    v = d.joint_value("Hinge")
    check("Alt drags it free", abs(v - 37.3) < 0.15 and abs(v - 35) > 1, v)
    undo_to(base)

    # Past its limit: stops at 90, "at limit".
    ring = handle("ring")
    drag_ring(ring, [30, 60, 85, 110, 130], release=False)
    h = handle("ring")
    check("stops at its limit", abs(d.joint_value("Hinge") - 90) < 1e-6, d.joint_value("Hinge"))
    check("says it's at its limit", h and h["at_limit"], h)
    cc.app.screenshot(os.path.join(SHOTS, "jog_limit.png"))
    x, y = ring_point(ring, 130)
    cc.app.mouse("release", x, y)
    cc.app.wait(200)
    undo_to(base)

    # Esc mid-drag: back where it was, nothing committed.
    ring = handle("ring")
    depth = d._doc.undo_depth
    drag_ring(ring, [20, 50], release=False)
    check("dragged to 50", abs(d.joint_value("Hinge") - 50) < 1e-6, d.joint_value("Hinge"))
    cc.app.key("Escape")
    cc.app.wait(100)
    check("Esc puts it back", abs(d.joint_value("Hinge")) < 1e-6 and abs(rotation_of(arm)) < 1e-3, d.joint_value("Hinge"))
    x, y = ring_point(ring, 50)
    cc.app.mouse("release", x, y)
    cc.app.wait(200)
    check("Esc: nothing committed", d._doc.undo_depth == depth and abs(d.joint_value("Hinge")) < 1e-6, (depth, d._doc.undo_depth))
    check("Esc in a drag keeps the joint selected", jog() is not None and jog()["joint"] == keys["Hinge"], jog())

    # A value typed: the knob double-clicked, its box.
    ring = handle("ring")
    cc.app.mouse("double", *ring["knob"])
    cc.app.wait(150)
    check("a double-click opens the value box", jog()["box"] and cc.app.visible_widget("jog:value"), jog())
    cc.app.key("Ctrl+A")
    cc.app.type("-42.5")
    cc.app.key("Return")
    cc.app.wait(300)
    check("the typed value drives it", abs(d.joint_value("Hinge") + 42.5) < 1e-6 and abs(rotation_of(arm) + 42.5) < 1e-3,
          d.joint_value("Hinge"))
    check("the box closes", not cc.app.visible_widget("jog:value"), jog())
    undo_to(base)

    # ---- Pixels: the ring and the knob drawn, light and dark; a picture of each kind's handles.
    def shot_checks(tag):
        cc.app.mouse("move", 5, 450)   # (nothing hovered: the handles in their own colour)
        ring = handle("ring")
        path = os.path.join(SHOTS, "jog_revolute_%s.png" % tag)
        cc.app.screenshot(path)
        m = theme_manipulator[tag]
        kx, ky = ring["knob"]
        n = coloured_near(path, kx, ky, 3, m)
        check("the knob is drawn (%s)" % tag, n >= 4, (kx, ky, n, ring["knob_seen"]))
        x, y = ring_point(ring, 45)   # (away from the knob, inside the limits)
        n = coloured_near(path, x, y, 2, m, tol=150)
        check("the ring is drawn (%s)" % tag, n >= 1, (x, y, n))
        x, y = ring_point(ring, 180)   # (outside the limits: faint)
        n = coloured_near(path, x, y, 2, m, tol=60)
        check("the ring is drawn faint outside its limits (%s)" % tag, n == 0, (x, y, n))

    theme_manipulator = {}
    for tag in ("light", "dark"):
        cc.app.theme(tag)
        cc.app.wait(300)
        select(keys["Hinge"])
        theme_manipulator[tag] = {"light": (0x0B, 0x6B, 0xCB), "dark": (0x3D, 0x8E, 0xF0)}[tag]
        shot_checks(tag)
        for name in ("Slide", "Cyl", "Ball"):
            select(keys[name])
            cc.app.screenshot(os.path.join(SHOTS, "jog_%s_%s.png" % (name.lower(), tag)))
    cc.app.theme("light")
    cc.app.wait(200)

    # ---- The slider: an arrow along x, the slide in the zoom's steps, its limit holding.
    select(keys["Slide"])
    j = jog()
    arrow = handle("arrow")
    check("the slider's arrow", j and j["type"] == "slider" and arrow and len(j["handles"]) == 1, j)
    check("along its axis", arrow and abs(arrow["axis"][0] - 1) < 1e-6, arrow)
    step = j["step"]
    kx, ky = arrow["knob"]
    cc.app.mouse("move", kx, ky)
    cc.app.mouse("press", kx, ky)
    for mm in (3, 7.3):
        x, y = arrow_point(arrow, mm)
        cc.app.mouse("drag", x, y)
    v = d.joint_value("Slide")
    check("slides in the zoom's steps", abs(v / step - round(v / step)) < 1e-6 and abs(v - 7.3) <= step, (v, step))
    check("the block follows", abs(d.world(block)[3] - (90 + v)) < 1e-3, d.world(block))
    for mm in (20, 40):
        x, y = arrow_point(arrow, mm)
        cc.app.mouse("drag", x, y)
    check("stops at its limit (25 mm)", abs(d.joint_value("Slide") - 25) < 1e-6 and handle("arrow")["at_limit"], d.joint_value("Slide"))
    cc.app.mouse("release", x, y)
    cc.app.wait(200)
    check("the slide committed", abs(d.joint_value("Slide") - 25) < 1e-6, d.joint_value("Slide"))
    undo_to(base)

    # ---- Cylindrical: a ring and an arrow.
    select(keys["Cyl"])
    j = jog()
    check("cylindrical: a ring and an arrow", j and sorted(h["kind"] for h in j["handles"]) == ["arrow", "ring"], j)
    ring = handle("ring")
    drag_ring(ring, [20, 31])
    cc.app.wait(200)
    check("cylindrical: spun", abs(d.joint_value("Cyl", "rotation") - 30) < 1e-6, d.joint_value("Cyl", "rotation"))
    undo_to(base)

    # ---- Ball: three rings (yaw, pitch, roll).
    select(keys["Ball"])
    j = jog()
    check("ball: three rings", j and [h["value_name"] for h in j["handles"]] == ["yaw", "pitch", "roll"]
          and all(h["kind"] == "ring" for h in j["handles"]), j)
    yaw = handle("ring", "yaw")
    drag_ring(yaw, [10, 22])
    cc.app.wait(200)
    check("ball: the yaw ring turns it", abs(d.joint_value("Ball", "yaw") - 20) < 1e-6, d.joint_value("Ball", "yaw"))
    undo_to(base)

    # ---- On the timeline: a joint's cell selects it too; a click on empty space ends it.
    names = [t[0] for t in d.timeline()]
    i = names.index("Hinge")
    cc.app.select([])
    cc.app.mouse("click", 20 + 30 * i, 18, widget="timeline")
    cc.app.wait(200)
    check("a joint clicked on the timeline shows its handles", jog() is not None and jog()["joint"] == keys["Hinge"], jog())
    cc.app.mouse("click", 5, 450)
    cc.app.wait(200)
    check("a click on nothing: gone", jog() is None, jog())

    # ---- Not while a dialog is open.
    select(keys["Hinge"])
    cc.app.command("joint")
    cc.app.wait(300)
    check("nothing shown with a dialog open", jog() is None, jog())
    cc.app.key("Escape")
    cc.app.wait(300)
    select(keys["Hinge"])
    check("back once it's closed", jog() is not None, jog())
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
print("RESULT", {"checks": len(checks), "failed": failed, "ok": not failed})
cc.app.quit()

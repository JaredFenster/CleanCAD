"""Jog handles on the other joint kinds (cc/ui/JointJog.h): pin slot, planar, and the mate-made parallel, angle (perpendicular)
and tangent joints; and the other joints' glyphs (and joint origins' triads) riding a live drag.

For each kind:
  - the handles shown are one per value that moves (a ring per rotation, an arrow per slide), each on its axis in the world;
  - each knob dragged changes just that value, live, and moves the part as it should (a rotation turns it about the ring's
    axis, a slide carries it along the arrow), the rest of its values kept; a limit holds it; released, it's pending (undo takes it back);
    Esc mid-drag puts it all back;
  - a screenshot of each kind's handles, light and dark (JOG_SHOTS: where; default the temp folder).
Glyphs: during a scripted jog drag of a hinge, the glyph of the joint on the arm it turns (and the arm's joint origin) has moved
with the arm (ui_state()["joint_glyphs"] / ["joint_origin_glyphs"]), and likewise for d.drive(commit=False), d.drag and
cc.app.play.

cleancad --no-recover --size 1400x900 --python tests/app/joint_jog_more_ui.py   (prints RESULT {..., "ok": ...})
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
    c, a, n = h["center"], h["axis"], h["length"]
    return cc.app.project(tuple(c[i] + a[i] * (n + mm) for i in range(3)))


def by_name(name):
    for h in (jog() or {}).get("handles", []):
        if h["value_name"] == name:
            return h
    return None


def dot(a, b):
    return sum(x * y for x, y in zip(a, b))


def cross(a, b):
    return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]


def rotate(p, c, axis, deg):
    """p turned about the line through c along axis (unit), by deg (right-handed)."""
    t = math.radians(deg)
    r = [p[i] - c[i] for i in range(3)]
    k = axis
    kr = cross(k, r)
    kd = dot(k, r)
    return [c[i] + r[i] * math.cos(t) + kr[i] * math.sin(t) + k[i] * kd * (1 - math.cos(t)) for i in range(3)]


def dist(a, b):
    return math.sqrt(sum((x - y) ** 2 for x, y in zip(a, b)))


def values(name, names):
    return {n: d.joint_value(name, n) for n in names}


def undo_to(depth):
    while d._doc.undo_depth > depth or d.position_pending:   # (a jog's moves are pending: undo takes them back first)
        if not d.undo():
            break
    cc.app.wait(250)


SAMPLE = [(5, 3, 2), (-4, 7, 1)]


def jog_each(label, name, key, part, expect, limits=None):
    """Every handle of joint `name` dragged in turn: its value, the part, one undo step; then Esc."""
    global d
    select(key)
    j = jog()
    check("%s: handles shown" % label, j is not None and j["joint"] == key, j)
    if not j:
        return
    got = [(h["value_name"], h["kind"]) for h in j["handles"]]
    check("%s: one handle per value (%s)" % (label, got), got == expect, (got, expect))
    names = [n for n, _ in expect]
    for h in j["handles"]:
        a = h["axis"]
        check("%s: %s's axis is a unit vector" % (label, h["value_name"]), abs(dot(a, a) - 1) < 1e-6, a)
    base = d._doc.undo_depth
    for n, kind in expect:
        select(key)
        h = by_name(n)
        before = values(name, names)
        pts = [d.world_point(part, p) for p in SAMPLE]
        kx, ky = h["knob"]
        cc.app.mouse("move", kx, ky)
        cc.app.mouse("press", kx, ky)
        if kind == "ring":
            for deg in (12, 22):
                x, y = ring_point(h, h["value"] + deg)
                cc.app.mouse("drag", x, y)
            want = round((before[n] + 22) / 5) * 5 - before[n]   # (whole 5 degree steps, as Revolve's)
        else:
            step = j["step"]
            for mm in (3, 9.2):
                x, y = arrow_point(h, mm)
                cc.app.mouse("drag", x, y)
            want = round((before[n] + 9.2) / step) * step - before[n]   # (whole steps of the zoom's)
        live = values(name, names)
        moved = live[n] - before[n]
        check("%s: dragging %s moves it by %.3g (live)" % (label, n, want), abs(moved - want) < 1e-6 and jog()["dragging"],
              (moved, want, before, live))
        others = all(abs(live[m] - before[m]) < 1e-6 for m in names if m != n)
        check("%s: dragging %s keeps the other values" % (label, n), others, (before, live))
        now = [d.world_point(part, p) for p in SAMPLE]
        if kind == "ring":
            exp = [rotate(p, h["center"], h["axis"], moved) for p in pts]
        else:
            exp = [[p[i] + h["axis"][i] * moved for i in range(3)] for p in pts]
        err = max(dist(a, b) for a, b in zip(now, exp))
        check("%s: the part %s about / along the %s's axis" % (label, "turns" if kind == "ring" else "slides", kind), err < 1e-3,
              (err, now, exp))
        cc.app.mouse("release", x, y)
        cc.app.wait(150)
        check("%s: %s released: pending, no undo step of its own (Capture Position keeps it)" % (label, n),
              d._doc.undo_depth == base and d.position_pending, (base, d._doc.undo_depth, d.position_pending))
        d.undo()
        cc.app.wait(250)
        back = values(name, names)
        check("%s: %s undone" % (label, n), all(abs(back[m] - before[m]) < 1e-6 for m in names), (before, back))

    # Esc mid-drag: every value and the part back, nothing committed.
    select(key)
    n, kind = expect[-1]
    h = by_name(n)
    before = values(name, names)
    pts = [d.world_point(part, p) for p in SAMPLE]
    kx, ky = h["knob"]
    cc.app.mouse("move", kx, ky)
    cc.app.mouse("press", kx, ky)
    if kind == "ring":
        x, y = ring_point(h, h["value"] + 32)
    else:
        x, y = arrow_point(h, 12)
    cc.app.mouse("drag", x, y)
    mid = values(name, names)
    cc.app.key("Escape")
    cc.app.wait(100)
    cc.app.mouse("release", x, y)
    cc.app.wait(150)
    after = values(name, names)
    back = max(dist(a, b) for a, b in zip(pts, [d.world_point(part, p) for p in SAMPLE]))
    check("%s: Esc puts it back" % label, abs(mid[n] - before[n]) > 1 and all(abs(after[m] - before[m]) < 1e-6 for m in names)
          and back < 1e-6 and d._doc.undo_depth == base, (before, mid, after, back, d._doc.undo_depth, base))

    # Limits: drawn and held.
    for n, (lo, hi) in (limits or {}).items():
        select(key)
        h = by_name(n)
        check("%s: %s's limits" % (label, n), h and abs(h["min"] - lo) < 1e-6 and abs(h["max"] - hi) < 1e-6, h)
        kx, ky = h["knob"]
        cc.app.mouse("move", kx, ky)
        cc.app.mouse("press", kx, ky)
        for mm in (5, 15, 30, 45):
            x, y = arrow_point(h, mm) if h["kind"] == "arrow" else ring_point(h, h["value"] + mm * 3)
            cc.app.mouse("drag", x, y)
        v = d.joint_value(name, n)
        check("%s: %s stops at its limit (%g)" % (label, n, hi), abs(v - hi) < 1e-6 and by_name(n)["at_limit"], (v, by_name(n)))
        cc.app.key("Escape")
        cc.app.mouse("release", x, y)
        cc.app.wait(150)
    undo_to(base)


def shots(label, key):
    for tag in ("light", "dark"):
        cc.app.theme(tag)
        cc.app.wait(250)
        select(key)
        cc.app.mouse("move", 5, 450)
        cc.app.wait(100)
        cc.app.screenshot(os.path.join(SHOTS, "jog_%s_%s.png" % (label, tag)))
    cc.app.theme("light")
    cc.app.wait(200)


def part(name, w, h, t, centred=True, start=0):
    before = {o["path"] for o in d.occurrences}
    s = d.sketch(name + "Sketch", "XY")
    if centred:
        s.rect((-w / 2, -h / 2), (w / 2, h / 2))
    else:
        s.rect((start, -h / 2), (start + w, h / 2))
    d.extrude(name, s, t, op="component")
    return next(o["path"] for o in d.occurrences if o["path"] not in before)


def two_boxes(title, tilt=True):
    global d
    d = cc.Design(title)
    a = d.component("Base")
    d.box("BaseBody", 100, 100, 10)
    d.activate()
    b = d.component("Block", transform=(0, 0, 50))
    d.box("BlockBody", 30, 20, 16)
    d.activate()
    d.ground(a)
    base, block = [x["id"] for x in d.bodies]
    if tilt:
        d.move_occurrence(b, z=50, rx=12, ry=-7)
    top = d.faces(base, occurrence=a).normal("+Z").first
    bottom = d.faces(block, occurrence=b).normal("-Z").first
    return a, b, top, bottom


def view():
    cc.app.view("iso")
    cc.app.fit()
    cc.app.wait(300)


try:
    # ---- Pin slot and planar, on the ground.
    d = cc.Design("JogMore")
    peg = part("Peg", 30, 8, 5, centred=False, start=6)
    puck = part("Puck", 24, 16, 5)
    d.joint("Slot", "pin_slot", a=("", d.origin(point=(0, 0, 0))), b=peg, limits={"slide": ("-10 mm", "20 mm", "0 mm")})
    d.joint("Flat", "planar", a=("", d.origin(point=(110, 0, 0))), b=puck, limits={"slide1": ("-15 mm", "18 mm", "0 mm")})
    check("pin slot and planar build", d.errors == {}, d.errors)
    keys = {j["name"]: j["key"] for j in d.joints}
    view()
    jog_each("pin slot", "Slot", keys["Slot"], peg, [("rotation", "ring"), ("slide", "arrow")], limits={"slide": (-10, 20)})
    select(keys["Slot"])
    ring, arrow = by_name("rotation"), by_name("slide")
    check("pin slot: the ring about z, the arrow along x", ring and abs(ring["axis"][2] - 1) < 1e-6 and arrow and abs(arrow["axis"][0] - 1) < 1e-6,
          (ring, arrow))
    jog_each("planar", "Flat", keys["Flat"], puck, [("rotation", "ring"), ("slide1", "arrow"), ("slide2", "arrow")],
             limits={"slide1": (-15, 18)})
    select(keys["Flat"])
    j = jog()
    check("planar: the ring about z, the arrows along x and y, all at its origin",
          abs(by_name("rotation")["axis"][2] - 1) < 1e-6 and abs(by_name("slide1")["axis"][0] - 1) < 1e-6
          and abs(by_name("slide2")["axis"][1] - 1) < 1e-6 and all(dist(h["center"], (110, 0, 0)) < 1e-6 for h in j["handles"]), j)
    check("planar: its two arrows in their axes' colours (not alike)", by_name("slide1")["tint"] != by_name("slide2")["tint"],
          [h["tint"] for h in j["handles"]])
    shots("pin_slot", keys["Slot"])
    shots("planar", keys["Flat"])

    # ---- Glyphs ride a live drag: a hinge turning an arm, an pivot joint on the arm's end, a joint origin on the arm.
    arm = part("Arm", 40, 8, 4, centred=False, start=0)
    fore = part("Outer link", 30, 6, 4, centred=False, start=0)
    d.joint("Hinge", "revolute", a=("", d.origin(point=(0, 80, 0))), b=arm)
    d.joint("Link pivot", "revolute", a=(arm, d.origin(point=(40, 0, 0))), b=fore)
    d.activate(next(o["component"] for o in d.occurrences if o["path"] == arm))
    arm_body = d.bodies[-2]["id"]
    d.joint_origin("Tip", d.faces(arm_body, occurrence=arm).normal("+Z").first, offset=(0, 0, 0))
    d.activate()
    check("the arm builds", d.errors == {}, d.errors)
    keys = {j["name"]: j["key"] for j in d.joints}
    view()
    select(keys["Hinge"])
    st = cc.app.ui_state()
    pivot0 = st["joint_glyphs"].get(keys["Link pivot"])
    tips = st["joint_origin_glyphs"]
    tip_id = next(iter(tips), None)
    tip0 = tips.get(tip_id)
    check("the pivot's glyph is drawn at the arm's end", pivot0 and dist(pivot0, (40, 80, 0)) < 1e-3, st["joint_glyphs"])
    check("the arm's joint origin is drawn", tip0 is not None, tips)
    ring = by_name("rotation")
    kx, ky = ring["knob"]
    cc.app.mouse("move", kx, ky)
    cc.app.mouse("press", kx, ky)
    for deg in (15, 30, 47):
        x, y = ring_point(ring, deg)
        cc.app.mouse("drag", x, y)
    st = cc.app.ui_state()
    a = d.joint_value("Hinge")
    pivot = st["joint_glyphs"].get(keys["Link pivot"])
    want = rotate((40, 80, 0), (0, 80, 0), (0, 0, 1), a)
    check("mid-jog: the pivot's glyph has moved with the arm", st["jog"]["dragging"] and pivot and dist(pivot, want) < 1e-3
          and dist(pivot, pivot0) > 5, (a, pivot, want))
    tip = st["joint_origin_glyphs"].get(tip_id)
    check("mid-jog: the arm's joint origin has moved with it",
          tip and dist(tip, rotate(tip0, (0, 80, 0), (0, 0, 1), a)) < 1e-3 and dist(tip, tip0) > 1, (tip0, tip, a))
    cc.app.key("Escape")
    cc.app.mouse("release", x, y)
    cc.app.wait(150)
    st = cc.app.ui_state()
    check("Esc: the glyphs back too", dist(st["joint_glyphs"][keys["Link pivot"]], pivot0) < 1e-3
          and dist(st["joint_origin_glyphs"][tip_id], tip0) < 1e-3, st["joint_glyphs"])
    cc.app.select([])
    cc.app.wait(100)
    # d.drive uncommitted.
    d.drive("Hinge", 60, commit=False)
    st = cc.app.ui_state()
    want = rotate((40, 80, 0), (0, 80, 0), (0, 0, 1), 60)
    check("d.drive(commit=False): the pivot's glyph follows", dist(st["joint_glyphs"][keys["Link pivot"]], want) < 1e-3,
          (st["joint_glyphs"][keys["Link pivot"]], want))
    d.rest(commit=False)
    d.end_drag(commit=False)
    cc.app.wait(150)
    
    e0 = cc.app.ui_state()["joint_glyphs"][keys["Link pivot"]]
    d.drag(arm, (0, 120, 0), grab=(40, 80, 2), commit=False)
    e1 = cc.app.ui_state()["joint_glyphs"][keys["Link pivot"]]
    check("d.drag: the pivot's glyph follows", dist(e1, e0) > 5 and abs(dist(e1, (0, 80, 0)) - 40) < 1e-3, (e0, e1))
    d.end_drag(commit=False)
    d.rest(commit=False)
    cc.app.wait(150)
    # A motion played in the window.
    e0 = cc.app.ui_state()["joint_glyphs"][keys["Link pivot"]]
    cc.app.play("Hinge", from_=0, to=90, duration=0.6)
    cc.app.wait(900)
    e1 = cc.app.ui_state()["joint_glyphs"][keys["Link pivot"]]
    v = d.joint_value("Hinge")
    check("cc.app.play: the pivot's glyph follows", dist(e1, rotate((40, 80, 0), (0, 80, 0), (0, 0, 1), v)) < 1e-3 and dist(e1, e0) > 5,
          (e0, e1, v))
    cc.app.stop()
    d.revert_position()   # (played: pending; put back, so what's added next doesn't ask)
    cc.app.wait(150)

    # ---- Mate-made joints: parallel (a turn, three slides), angle (two turns, three slides), tangent (two turns, two slides).
    a, b, top, bottom = two_boxes("JogParallel")
    d.mate("Level", "parallel", top, bottom)
    check("parallel mate builds", d.errors == {} and d.joints[0]["type"] == "parallel", d.errors)
    view()
    key = d.joints[0]["key"]
    jog_each("parallel", "Level", key, b, [("rotation", "ring"), ("slide1", "arrow"), ("slide2", "arrow"), ("slide3", "arrow")])
    select(key)
    j = jog()
    ax = [by_name(n)["axis"] for n in ("slide1", "slide2", "slide3")]
    check("parallel: the ring about the faces' normal, the three slides square", abs(abs(by_name("rotation")["axis"][2]) - 1) < 1e-6
          and abs(dot(ax[0], ax[1])) < 1e-6 and abs(dot(ax[1], ax[2])) < 1e-6 and abs(abs(ax[2][2]) - 1) < 1e-6, j)
    check("parallel: no limits", all(h["min"] is None and h["max"] is None for h in j["handles"]), j)
    shots("parallel", key)

    a, b, top, bottom = two_boxes("JogAngle")
    d.mate("Square", "perpendicular", top, bottom)
    check("perpendicular mate builds", d.errors == {} and d.joints[0]["type"] == "angle", d.errors)
    view()
    key = d.joints[0]["key"]
    jog_each("angle", "Square", key, b,
             [("rotation", "ring"), ("slide1", "arrow"), ("slide2", "arrow"), ("slide3", "arrow"), ("rotation2", "ring")])
    select(key)
    r1, r2 = by_name("rotation"), by_name("rotation2")
    check("angle: the first ring about the base's normal, the second square to it (the block's normal)",
          abs(abs(r1["axis"][2]) - 1) < 1e-6 and abs(dot(r1["axis"], r2["axis"])) < 1e-6, (r1, r2))
    check("angle: its two rings apart (the second smaller)", r2["radius"] < r1["radius"] * 0.9, (r1["radius"], r2["radius"]))
    shots("angle", key)

    d = cc.Design("JogTangent")
    a = d.component("Base")
    d.box("Plate", 100, 100, 10)
    d.activate()
    b = d.component("Roller", transform={"x": 0, "y": 0, "z": 40, "ry": 90})
    d.cylinder("Drum", diameter=16, height=60)
    d.activate()
    d.ground(a)
    top = d.faces(d.bodies[0]["id"], occurrence=a).normal("+Z").first
    drum = d.faces(d.bodies[1]["id"], occurrence=b).type("cylinder").first
    d.mate("Roll", "tangent", drum, top)
    check("tangent mate builds", d.errors == {} and d.joints[0]["type"] == "tangent", d.errors)
    view()
    key = d.joints[0]["key"]
    jog_each("tangent", "Roll", key, b, [("rotation", "ring"), ("slide1", "arrow"), ("slide2", "arrow"), ("rotation2", "ring")])
    select(key)
    r2 = by_name("rotation2")
    o = d.world_point(b, (0, 0, 0))
    z = d.world_point(b, (0, 0, 1))
    drum_axis = [z[i] - o[i] for i in range(3)]
    check("tangent: the second ring about the drum's axis, on it", abs(abs(dot(r2["axis"], drum_axis)) - 1) < 1e-6
          and abs(r2["center"][2] - 18) < 1e-6, (r2, drum_axis))
    check("tangent: the slides along the plate", all(abs(by_name(n)["axis"][2]) < 1e-6 for n in ("slide1", "slide2")), jog())
    shots("tangent", key)
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
print("RESULT", {"checks": len(checks), "failed": failed, "ok": not failed})
cc.app.quit()

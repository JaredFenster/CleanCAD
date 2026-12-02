"""Extrude's smart defaults (SolidCraft's Smart Extrude) on CleanCAD's options: with nothing selected the lone profile of the
last sketch nothing builds from is taken (a first click elsewhere starts again); a sketch's profile picked from behind
extrudes towards the eye, until the way is set by hand; with profiles picked, a face, a corner or a parallel plane off their
plane is where it goes up to (Up To Object, its distance and way from its height), unless Profiles was clicked into; the
operation is latched per side (a join reaching another body stays a join); a sketch clicked on the timeline gives its
profiles. cleancad --no-recover --size 1400x900 --python <this>
"""
import json
import os
import traceback

import cleancad as cc

SHOTS = os.environ.get("CLEANCAD_SHOTS", ".")
checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if ok or detail is None else ascii(detail)[:500], flush=True)


def state():
    return cc.app.ui_state().get("feature_dialog") or {}


def vals():
    return state().get("values", {})


def click(p, wait=300):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.wait(40)
    cc.app.mouse("click", x, y)
    cc.app.wait(wait)


def chip():
    return cc.app.widget_text("command:profiles_faces")


def vol(d):
    return sum(b["volume"] for b in d.bodies)


def extrudes(d):
    return [f for f in json.loads(d._doc.definition_json())["features"] if f["type"] == "extrude"]


def run():
    # ---- 1. The default profile: a block (its sketch used), then a circle sketched beside it, nothing selected.
    d = cc.Design("defaults")
    b = d.sketch("b", "XY")
    b.rect((0, 0), (40, 30))
    d.extrude("blk", b, "10 mm")
    c = d.sketch("c", "XY")
    c.circle((70, 15), r=5)
    cc.app.view("home")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.command("extrude")
    cc.app.wait(500)
    st = state()
    check("nothing selected: the last unused sketch's lone profile taken", st.get("default_taken") and "1" in chip(), (chip(), st))
    check("its arrow and value box", cc.app.visible_widget("command:value_box"))
    cc.app.set_widget("command:value_box", "8")
    cc.app.wait(400)
    cc.app.key("Return")
    cc.app.wait(800)
    ex = extrudes(d)
    check("OK: the circle extruded", len(ex) == 2 and abs(vol(d) - (40 * 30 * 10 + 3.14159265 * 25 * 8)) < 2, (len(ex), vol(d)))

    # A used sketch, or one of two profiles: nothing taken.
    cc.app.command("extrude")
    cc.app.wait(400)
    check("the last sketch used: nothing taken", not state().get("default_taken") and "Select" in chip(), chip())
    cc.app.key("Escape")
    cc.app.wait(200)
    two = d.sketch("two", "XY")
    two.rect((0, 50), (10, 60))
    two.rect((20, 50), (30, 60))
    cc.app.wait(300)
    cc.app.command("extrude")
    cc.app.wait(400)
    check("two profiles: nothing taken", not state().get("default_taken") and "Select" in chip(), chip())
    cc.app.key("Escape")
    cc.app.wait(200)

    # The default replaced by a click elsewhere (the block's top face): the face is the profile, alone.
    one = d.sketch("one", "XY")
    one.circle((70, 50), r=4)
    cc.app.wait(300)
    cc.app.command("extrude")
    cc.app.wait(400)
    check("a new lone profile taken by default", state().get("default_taken"), state())
    click((20, 15, 10))
    st = state()
    check("a click on the block's face: the face instead", not st.get("default_taken") and "1" in chip() and
          st.get("values", {}).get("extent") == "distance", (chip(), st.get("values")))
    cc.app.key("Escape")
    cc.app.wait(200)

    # ---- 2. The way it goes: from the side the profile is picked from.
    e = cc.Design("sides")
    s = e.sketch("s", "XY")
    s.rect((0, 0), (20, 10))
    s.rect((30, 0), (50, 10))
    cc.app.view("bottom")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.command("extrude")
    cc.app.wait(300)
    click((10, 5, 0))
    check("picked from below: it goes down (flipped)", vals().get("flip") is True, vals())
    cc.app.key("Escape")
    cc.app.wait(200)
    cc.app.view("top")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.command("extrude")
    cc.app.wait(300)
    click((10, 5, 0))
    check("picked from above: it goes up", vals().get("flip") is False, vals())
    # Flip by hand (F), then a new first pick keeps it.
    cc.app.key("F")
    cc.app.wait(200)
    check("F: flipped by hand", vals().get("flip") is True and state().get("dir_touched"), state())
    click((10, 5, 0))   # out
    click((40, 5, 0))   # a new first pick
    check("set by hand: a new pick keeps it", vals().get("flip") is True, vals())
    cc.app.key("Escape")
    cc.app.wait(200)

    # ---- 3. Up To Object: a profile up on a plane at 30, the block's top (10) clicked: down to it.
    f = cc.Design("upto")
    b = f.sketch("b", "XY")
    b.rect((0, 0), (40, 30))
    f.extrude("blk", b, "10 mm")
    f.plane("high", base="XY", offset="30 mm")
    h = f.sketch("h", "high")
    h.rect((10, 10), (20, 20))
    cc.app.view("home")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.command("extrude")
    cc.app.wait(400)
    click((15, 15, 30))      # the profile (taken by default: kept)
    check("the default profile clicked: kept", "1" in chip() and not state().get("default_taken"), (chip(), state()))
    click((30, 25, 10))      # the block's top, off the profile's plane
    st = state()
    v = st.get("values", {})
    print("UPTO", v, flush=True)
    check("a face below: Up To Object", v.get("extent") == "to", v)
    check("its height: the distance 20 and the way down", v.get("flip") is True and cc.app.widget_text("command:distance").startswith("20"),
          (v, cc.app.widget_text("command:distance")))
    check("the Object field holds it", "Face" in cc.app.widget_text("command:object"), cc.app.widget_text("command:object"))
    cc.app.screenshot(os.path.join(SHOTS, "extrude_smart_upto.png"))
    cc.app.key("Return")
    cc.app.wait(1000)
    check("built down to the block", not f.errors and abs(vol(f) - (12000 + 100 * 20)) < 2, (vol(f), f.errors))

    # A corner as the target, and Profiles clicked into first: then an off-plane face is a profile's distance, not a target.
    h2 = f.sketch("h2", "high")
    h2.rect((25, 5), (35, 10))
    cc.app.command("extrude")
    cc.app.wait(400)
    click((30, 7, 30))
    # A corner of the block's top seen from here (the first one a click there takes as a vertex).
    for corner in ((40, 0, 10), (0, 0, 10), (40, 30, 10), (0, 30, 10), (40, 0, 0)):
        x, y = cc.app.project(corner)
        hits = cc.app.pick_list(x, y)
        if hits and hits[0].get("hit") == "vertex" and not hits[0].get("hidden"):
            break
    print("CORNER", corner, flush=True)
    click(corner, wait=400)
    v = vals()
    check("a corner: Up To Object", v.get("extent") == "to" and "Vertex" in cc.app.widget_text("command:object"),
          (v, cc.app.widget_text("command:object")))
    cc.app.key("Escape")
    cc.app.wait(200)
    cc.app.command("extrude")
    cc.app.wait(400)
    click((30, 7, 30))
    cc.app.mouse("click", 5, 5, widget="command:profiles_faces")   # Profiles clicked into
    cc.app.wait(150)
    check("Profiles clicked into: no automatic target", not state().get("auto_target"), state())
    cc.app.key("Escape")
    cc.app.wait(200)

    # ---- 4. Latched: a boss joined to the block stays a join when it reaches a body above.
    g = cc.Design("latch")
    b = g.sketch("b", "XY")
    b.rect((0, 0), (40, 30))
    g.extrude("blk", b, "10 mm")
    g.plane("p20", base="XY", offset="20 mm")
    br = g.sketch("br", "p20")
    br.rect((5, 5), (35, 25))
    g.extrude("bridge", br, "5 mm", op="new")
    t = g.sketch("t", g.faces("Body1").normal("+Z").max("Z").first)
    t.rect((15, 10), (25, 20))
    cc.app.view("home")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.command("extrude")
    cc.app.wait(400)
    click((20, 15, 10))
    cc.app.set_widget("command:value_box", "5")
    cc.app.wait(800)
    check("up off the block: Join", cc.app.widget_text("command:operation") == "Join", state().get("latch"))
    cc.app.set_widget("command:value_box", "15")
    cc.app.wait(1000)
    check("on into the bridge: still Join (latched)", cc.app.widget_text("command:operation") == "Join", state().get("latch"))
    cc.app.set_widget("command:value_box", "-4")
    cc.app.wait(1000)
    check("down into the block: Cut (the other side, decided afresh)", cc.app.widget_text("command:operation") == "Cut", state().get("latch"))
    cc.app.key("Escape")
    cc.app.wait(200)

    # ---- 5. A sketch clicked on the timeline while Extrude is open: its profiles.
    k = cc.Design("timeline")
    s1 = k.sketch("s1", "XY")
    s1.rect((0, 0), (10, 10))
    s2 = k.sketch("s2", "XY")
    s2.rect((20, 0), (30, 10))
    s2.rect((40, 0), (50, 10))
    cc.app.view("home")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.command("extrude")
    cc.app.wait(400)
    cc.app.mouse("click", 20 + 30 * 1, 18, widget="timeline")
    cc.app.wait(400)
    check("the timeline's sketch: its two profiles", "2" in chip(), chip())
    cc.app.key("Return")
    cc.app.wait(800)
    check("both extruded", len(k.bodies) == 2, k.bodies)


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

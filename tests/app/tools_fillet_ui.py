"""Fillet and Chamfer on Extrude's pattern (SolidCraft's): compact fields ("N selected", folded), the arrow on the zoom's steps
and never below one step (a radius stays a radius), a refusal in plain words with what to try, "Edit Fillet" when edited; a
two-distance chamfer gets a second arrow, along the other face, for Distance 2 (Flip swaps the faces). Select Similar and the
rule fillets are kept (similar_ui, solid_ui). cleancad --no-recover --size 1400x900 --python <this>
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
    print("CHECK", name, "ok" if ok else "FAILED", "" if ok or detail is None else ascii(detail)[:500], flush=True)


def state():
    return cc.app.ui_state().get("feature_dialog") or {}


def text(name):
    try:
        return cc.app.widget_text(name)
    except Exception:
        return None


def num(t):
    try:
        return float(str(t).split()[0])
    except Exception:
        return None


def click(p, wait=300):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.wait(40)
    cc.app.mouse("click", x, y)
    cc.app.wait(wait)


def block(name):
    d = cc.Design(name)
    s = d.sketch("s", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("blk", s, "20 mm")
    cc.app.view("home")
    cc.app.fit()
    cc.app.wait(300)
    return d


def drag_arrow(which, frame_key, to_lengths, modifiers=""):
    """Drags arrow 1 or 2 along its line (frame from the state) to each length in turn; returns the values before release."""
    st = state()
    fr = st.get(frame_key)
    h = st.get("arrow" if which == 1 else "arrow2")
    b, dvec = fr[:3], fr[3:]
    cc.app.mouse("move", h[0], h[1])
    cc.app.wait(60)
    cc.app.mouse("press", h[0], h[1])
    cc.app.wait(60)
    grab0 = None
    for L in to_lengths:
        x, y = cc.app.project(tuple(b[i] + dvec[i] * L for i in range(3)))
        cc.app.mouse("drag", x, y, modifiers=modifiers)
        cc.app.wait(80)
    cc.app.wait(150)
    v = dict(state().get("values", {}))
    cc.app.mouse("release", x, y, modifiers=modifiers)
    cc.app.wait(500)
    return v


def run():
    d = block("fil")
    cc.app.command("fillet")
    cc.app.wait(400)
    check("empty: a plain note says what to pick", "edges" in (text("command:note") or "").lower(), text("command:note"))
    click((20, 0, 20))
    st = state()
    check("compact: 1 selected", "1 selected" in (text("command:edges_faces") or ""), text("command:edges_faces"))
    check("folded: no rows till the arrow's clicked", not cc.app.visible_widget("command:remove_edges_0"))
    check("the radius arrow", st.get("arrow") is not None and st.get("frame") is not None, st)
    if st.get("arrow"):
        x, y, x2, y2 = st["arrow"]
        check("a compact, legible radius arrow in isometric view", abs(math.hypot(x2-x, y2-y) - 43) < 1, st["arrow"])
    cc.app.grab_panel("command:panel", os.path.join(SHOTS, "tools_fillet_panel.png"))
    cc.app.screenshot(os.path.join(SHOTS, "tools_fillet_arrow.png"))
    # Dragged in past nothing: never below one step.
    v = drag_arrow(1, "frame", [1.5, 0.5, -2, -6])
    step = state().get("drag_step")
    r = num(v.get("radius"))
    check("a radius stays above zero (at least a step)", r is not None and r > 0 and abs(r - step) < 1e-6, (v, step))
    v = drag_arrow(1, "frame", [2, 3, 4.1 + 0.3 * step])
    r = num(v.get("radius"))
    check("dragged out: on the steps", r is not None and abs(r / step - round(r / step)) < 1e-6, (v, step))
    # Too big: refused in plain words, with what to try.
    cc.app.set_widget("command:value_box", "25")
    cc.app.wait(2500)
    prob = text("command:problem") or ""
    print("PROBLEM", prob, flush=True)
    check("too big: plain words, what to try", "radius" in prob.lower() and "try" in prob.lower(), prob)
    cc.app.set_widget("command:value_box", "3")
    cc.app.wait(1200)
    check("put right: the problem goes", not (text("command:problem") or "").strip(), text("command:problem"))
    def sample_fillet(name):
        cc.app.mouse("move", 3, 3)
        cc.app.wait(80)
        path = os.path.join(SHOTS, name + ".png")
        cc.app.screenshot(path)
        w, h = cc.app.view_size()
        # Stay clear of the selected edge drawn along the middle of the round.
        t = math.radians(18)
        rounded = (8, 3 - 3*math.cos(t), 17 + 3*math.sin(t))
        return [cc.app.image_pixel(path, x/w, y/h) for x, y in
                (cc.app.project(rounded), cc.app.project((8, 0, 10)))]
    preview = sample_fillet("fillet_preview")
    cc.app.key("Return")
    cc.app.wait(1200)
    check("OK: rounded", len(d.timeline()) == 3, d.timeline())
    finished = sample_fillet("fillet_finished")
    check("fillet preview matches finished shading",
          all(abs(a-b) < 6 for p, q in zip(preview, finished) for a, b in zip(p, q)), (preview, finished))
    cc.app.mouse("double", 20 + 30 * 2, 18, widget="timeline")
    cc.app.wait(800)
    check("edited: Edit Fillet", state().get("title") == "Edit Fillet", state().get("title"))
    cc.app.key("Escape")
    cc.app.wait(300)

    # Chamfer, two distances: a second arrow along the other face for Distance 2.
    d = block("cha")
    cc.app.command("chamfer")
    cc.app.wait(400)
    click((20, 0, 20))
    cc.app.set_widget("command:chamfer_type", "Two Distances")
    cc.app.wait(600)
    st = state()
    print("STATE", st, flush=True)
    check("two distances: two arrows", st.get("arrow") is not None and st.get("arrow2") is not None, st)
    f1, f2 = st.get("frame"), st.get("frame2")
    check("each along a face (one down the front, one into the top)",
          f1 and f2 and sorted([abs(round(f1[3 + 2])), abs(round(f2[3 + 2]))]) == [0, 1], (f1, f2))
    cc.app.screenshot(os.path.join(SHOTS, "tools_chamfer_two.png"))
    v = drag_arrow(2, "frame2", [2.2, 2.8, 3.1, 4.05])
    d2 = num(v.get("distance2"))
    check("the second arrow sets Distance 2", d2 is not None and abs(d2 - 4) < 0.6, v)
    cc.app.set_widget("command:flip", True)
    cc.app.wait(400)
    g1, g2 = state().get("frame"), state().get("frame2")
    check("Flip: the faces swap", g1 and g2 and abs(g1[5] - f2[5]) < 1e-6 and abs(g2[5] - f1[5]) < 1e-6, (f1, f2, g1, g2))
    cc.app.key("Return")
    cc.app.wait(1200)
    check("OK: chamfered", len(d.timeline()) == 3 and d.timeline()[-1][2] == "ok", d.timeline())


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

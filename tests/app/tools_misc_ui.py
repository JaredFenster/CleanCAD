"""The other tools on Extrude's pattern (SolidCraft's): Shell's wall arrow never below a step; Combine takes what's selected (the
first body the target, the rest its tools) and refuses the target as a tool, saying so; Thread's size from the face picked (a
12 mm hole M12, a 10 mm shaft M10) until chosen by hand; a sweep's cut previewed as its tool alone, X-rayed; an offset plane's
arrow signed (through zero, the other way); Draft's dial in whole degrees; every one compact.
cleancad --no-recover --size 1400x900 --python <this>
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


def click(p, wait=400):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.wait(40)
    cc.app.mouse("click", x, y)
    cc.app.wait(wait)


def drag(frame_key, lengths):
    st = state()
    fr, h = st.get(frame_key), st.get("arrow")
    cc.app.mouse("move", h[0], h[1])
    cc.app.wait(60)
    cc.app.mouse("press", h[0], h[1])
    for L in lengths:
        x, y = cc.app.project(tuple(fr[i] + fr[3 + i] * L for i in range(3)))
        cc.app.mouse("drag", x, y)
        cc.app.wait(80)
    cc.app.wait(150)
    v = dict(state().get("values", {}))
    cc.app.mouse("release", x, y)
    cc.app.wait(400)
    return v


def block(name, h=20):
    d = cc.Design(name)
    s = d.sketch("s", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("blk", s, "%g mm" % h)
    cc.app.view("home")
    cc.app.fit()
    cc.app.wait(300)
    return d


def run():
    # Shell: the wall's arrow into the body, never below a step.
    d = block("shell")
    cc.app.command("shell")
    cc.app.wait(300)
    check("shell: compact", state().get("compact") and "Select" in (text("command:faces_to_remove") or ""), text("command:faces_to_remove"))
    click((20, 15, 20))
    st = state()
    check("shell: an arrow into the body", st.get("frame") and st["frame"][5] < -0.99, st.get("frame"))
    v = drag("frame", [1, 0, -3, -6])
    step = state().get("drag_step")
    check("shell: the wall stays a step at least", num(v.get("thickness")) is not None and abs(num(v["thickness"]) - step) < 1e-6, (v, step))
    cc.app.key("Escape")
    cc.app.wait(200)

    # Combine: the first body selected the target, the rest the tools; the target as a tool refused.
    e = cc.Design("comb")
    for i, x in enumerate((0, 20, 40)):
        k = e.sketch("k%d" % i, "XY")
        k.rect((x, 0), (x + 15, 10))
        e.extrude("b%d" % i, k, "10 mm")
    ids = [b["id"] for b in e.bodies]
    cc.app.view("home")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.select([{"body": ids[0], "kind": "body"}, {"body": ids[1], "kind": "body"}, {"body": ids[2], "kind": "body"}])
    cc.app.command("combine")
    cc.app.wait(400)
    check("combine: the first body the target", text("command:target_body") not in (None, "") and "Select" not in text("command:target_body"),
          text("command:target_body"))
    check("combine: the other two its tools", "2 selected" in (text("command:tool_bodies") or ""), text("command:tool_bodies"))
    cc.app.mouse("click", 5, 5, widget="command:tool_bodies")
    cc.app.wait(150)
    click((7, 5, 10))   # the target, clicked as a tool
    check("combine: the target as a tool refused, said", "itself" in (text("command:note") or ""), text("command:note"))
    check("combine: still two tools", "2 selected" in (text("command:tool_bodies") or ""), text("command:tool_bodies"))
    cc.app.key("Escape")
    cc.app.wait(200)

    # Thread: the size from the face (a 12 mm hole: M12; a 10 mm shaft: M10).
    f = block("thr")
    c = f.sketch("c", f.faces().normal("+Z").max("Z").first)
    c.circle((20, 15), d="12 mm")
    f.extrude("bore", c, "-20 mm", op="cut")
    cc.app.view("top")
    cc.app.fit()
    cc.app.wait(300)
    cyl = f.faces().type("cylinder").first
    cc.app.select([{"body": f.bodies[0]["id"], "kind": "face", "topo": cyl["topo"], "index": cyl["topo"]}])
    cc.app.command("thread")
    cc.app.wait(400)
    check("thread: a 12 mm hole is M12", text("command:size") == "M12", (text("command:size"), text("command:faces")))
    cc.app.key("Escape")
    cc.app.wait(200)
    g = cc.Design("shaft")
    k = g.sketch("k", "XY")
    k.circle((0, 0), d="10 mm")
    g.extrude("rod", k, "20 mm")
    cc.app.view("front", zoom=1.0)
    cc.app.wait(300)
    cc.app.command("thread")
    cc.app.wait(200)
    click((0, -5, 10))
    check("thread: a 10 mm shaft is M10", text("command:size") == "M10", text("command:size"))
    cc.app.key("Escape")
    cc.app.wait(200)

    # Sweep: a cut previewed as its tool alone, X-rayed.
    h = block("sweep")
    p = h.sketch("p", "XZ")
    p.circle((20, 10), r=3)
    q = h.sketch("q", "XY")
    q.line((20, -5), (20, 35))
    cc.app.show("p", "q")
    cc.app.view("home")
    cc.app.fit()
    cc.app.wait(300)
    cc.app.command("sweep")
    cc.app.wait(300)
    click((20, 0, 10))   # the profile (on the block's front face)
    cc.app.mouse("click", 5, 5, widget="command:path")
    cc.app.wait(150)
    click((20, -3, 0))   # the path, in front of the block
    cc.app.set_widget("command:operation", "Cut")
    cc.app.wait(2500)
    st = state()
    print("SWEEP", st, text("command:profile"), text("command:path"), flush=True)
    check("sweep: its cut previewed as the tool alone, X-rayed", st.get("tool_only") and st.get("tool_edges", 0) > 0, st)
    cc.app.screenshot(os.path.join(SHOTS, "tools_sweep_cut.png"))
    cc.app.key("Escape")
    cc.app.wait(200)

    # An offset plane's arrow is signed.
    m = block("plane")
    cc.app.command("offset_plane")
    cc.app.wait(300)
    click((20, 15, 20))
    st = state()
    check("offset plane: its arrow", st.get("frame") is not None and st.get("arrow") is not None, st)
    v = drag("frame", [8, 2, -4, -9])
    check("offset plane: signed, through zero", num(v.get("offset")) is not None and num(v["offset"]) < 0, v)
    cc.app.key("Escape")
    cc.app.wait(200)

    # Draft's dial: whole degrees.
    cc.app.command("draft")
    cc.app.wait(300)
    check("draft: the dial in whole degrees", state().get("dial_step") == 1, state().get("dial_step"))
    cc.app.grab_panel("command:panel", os.path.join(SHOTS, "tools_draft_panel.png"))
    cc.app.key("Escape")


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

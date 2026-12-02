"""Hover is the click: what lights up under the mouse is exactly what a click there takes, with nothing open (the
selection filter) and in a dialog (its active field's kind: edges, faces, bodies, profiles), in Measure too.

cleancad --no-recover --size 1400x900 --python tests/app/hover_click_ui.py
"""
import json
import traceback

import cleancad as cc

checks = []


def check(name, ok, info=""):
    checks.append((name, bool(ok), info))
    print(("ok   " if ok else "FAILED ") + name + ("  " + str(info) if info and not ok else ""), flush=True)


def at(p, dx=0, dy=0):
    x, y = cc.app.project(p)
    return x + dx, y + dy


def hovered(x, y):
    cc.app.mouse("move", x, y)
    h = cc.app.hover()
    if h["reference"]:
        return ("reference", h["reference"])
    m = h["model"]
    return None if m is None else (m["kind"], m["body"], m.get("index", -1))


def selected():
    out = []
    for s in cc.app.selection():
        out.append(("reference", s["id"]) if s["kind"] == "reference" else (s["kind"], s["body"], s.get("index", -1)))
    return out


def picks(key):
    # (Compact fields, every tool's: their picks folded out.)
    for name in {"profiles": ["profiles_faces", "profiles"], "edges": ["edges_faces"]}.get(key, [key]):
        if cc.app.visible_widget("command:%s:list" % name) and not cc.app.visible_widget("command:%s:rows" % name):
            cc.app.mouse("click", 5, 5, widget="command:%s:list" % name)
    n = 0
    while cc.app.visible_widget("command:remove_%s_%d" % (key, n)):
        n += 1
    return n


def scenario():
    d = cc.Design("hoverclick")
    d.box("A", 40, 40, 10)
    assert not d.errors, d.errors
    lo, hi = d.bodies[0]["bbox"][0], d.bodies[0]["bbox"][1]
    z = hi[2]
    s = d.sketch("Top", d.faces().normal("+Z").max("Z").first)
    s.line((-15, 8), (15, 8))
    s.circle((0, -8), r=5)
    cc.app.show("sketch:" + s.id)
    cc.app.command("snap_to_grid")
    cc.app.view("iso")
    cc.app.select([])

    # ---- Nothing open: the selection filter's (everything); each spot's hover is what the click selects.
    spots = {
        "face middle": at((8, 0, z)),
        "near an edge": at((0, lo[1], z), 0, -3),
        "a corner": at((hi[0], lo[1], z), 1, 1),
        "a sketch curve": at((0, 8, z)),
        "a profile": at((0, -8, z)),
        "empty space": (20, 20),
    }
    for name, (x, y) in spots.items():
        h = hovered(x, y)
        cc.app.mouse("click", x, y)
        sel = selected()
        check("nothing open, %s: the click takes what's hovered" % name, (sel == [h]) if h else sel == [], (h, sel))
        cc.app.select([])
        cc.app.mouse("move", 5, 5)
    h = hovered(*spots["near an edge"])
    check("near an edge the hover is the edge", h and h[0] == "edge", h)
    h = hovered(*spots["a corner"])
    check("at a corner the hover is the vertex", h and h[0] == "vertex", h)

    # ---- Fillet: its Edges / Faces field. Near an edge, the edge; at a corner the edge too (corners aren't taken); a face's
    # middle, the face; over a sketch line on it, the face under it (sketch curves aren't taken): each as hovered, so clicked.
    cc.app.command("fillet")
    cc.app.wait(200)
    x, y = spots["a corner"]
    h = hovered(x, y)
    check("fillet: at a corner the edge (vertices aren't taken)", h and h[0] == "edge", h)
    x, y = spots["near an edge"]
    h = hovered(x, y)
    check("fillet: near an edge, the edge", h and h[0] == "edge", h)
    cc.app.mouse("click", x, y)
    check("fillet: the click took one edge", picks("edges") == 1, picks("edges"))
    shown = [s_ for s_ in cc.app.selection() if s_["kind"] == "edge"]
    check("fillet: the edge taken is the one hovered", shown and (shown[0]["kind"], shown[0]["body"], shown[0]["index"]) == h,
          (shown, h))
    x, y = spots["a sketch curve"]
    h = hovered(x, y)
    check("fillet: over a sketch line, the face under it", h and h[0] == "face", h)
    x, y = spots["face middle"]
    h = hovered(x, y)
    check("fillet: a face's middle, the face", h and h[0] == "face", h)
    cc.app.mouse("click", x, y)
    check("fillet: and the click takes it", picks("edges") == 2, picks("edges"))
    cc.app.key("Escape")
    cc.app.wait(150)

    # ---- Shell: faces only. Near an edge, the face beside it (the edge isn't taken: the next thing there is).
    cc.app.command("shell")
    cc.app.wait(200)
    x, y = spots["near an edge"]
    h = hovered(x, y)
    check("shell: near an edge, the face under the mouse", h and h[0] == "face", h)
    cc.app.mouse("click", x, y)
    shown = [s_ for s_ in cc.app.selection() if s_["kind"] == "face"]
    check("shell: and that face is what's taken", shown and (shown[0]["kind"], shown[0]["body"], shown[0]["index"]) == h, (shown, h))
    cc.app.key("Escape")
    cc.app.wait(150)

    # ---- Extrude: profiles (and faces). Over the circle: its profile; over the face elsewhere: the face's outline.
    cc.app.command("extrude")
    cc.app.wait(200)
    x, y = spots["a profile"]
    h = hovered(x, y)
    check("extrude: over the circle, its profile", h and h[0] == "reference" and h[1].startswith("profile:"), h)
    cc.app.mouse("click", x, y)
    check("extrude: the click took it", picks("profiles") == 1 or cc.app.visible_widget("command:remove_profiles_0"),
          picks("profiles"))
    x, y = spots["near an edge"]
    h = hovered(x, y)
    check("extrude: near an edge, the face (edges aren't profiles)", h and h[0] == "face", h)
    cc.app.key("Escape")
    cc.app.wait(150)

    # ---- Measure: hover and click agree (a vertex at a corner).
    cc.app.command("measure")
    cc.app.wait(150)
    x, y = spots["a corner"]
    h = hovered(x, y)
    cc.app.mouse("click", x, y)
    text = cc.app.widget_text("measure:selection1")
    check("measure: the corner hovered and measured as a point", h and h[0] == "vertex" and "Point" in text, (h, text))
    cc.app.key("Escape")
    cc.app.wait(150)

    # ---- Body priority: the face stands for its body, hovered and clicked.
    cc.app.command("select_body_priority")
    x, y = spots["face middle"]
    h = hovered(x, y)
    cc.app.mouse("click", x, y)
    check("bodies: the body hovered and selected", h and h[0] == "body" and selected() == [h], (h, selected()))


try:
    scenario()
except Exception:
    traceback.print_exc()
    checks.append(("scenario ran", False, "exception"))
bad = [c for c in checks if not c[1]]
print("RESULT " + json.dumps({"ok": not bad, "passed": len(checks) - len(bad), "failed": [c[0] for c in bad]}), flush=True)
cc.app.quit()

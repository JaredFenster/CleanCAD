"""Fusion's joint snapping, as clicked: Ctrl held over a face locks onto it and shows all its snap points (its centre, the
corners, each edge's middle, each round edge's centre), the nearest lit; a click takes that one; Ctrl let go, the hover is
back. And the modes: Between Two Faces (Joint Origin) and Two Edge Intersection (Joint).

  - Ctrl held over a part's top face (cc.app.mouse("move", ..., modifiers="ctrl")): ui_state()["joint_snaps"] lists its
    points (kind, world, px), the face is that part's, the nearest to the mouse is "hot";
  - a plate's top with a hole and a slot: the hole's centre, the slot's two arc centres and its outline's centre, each closed
    outline's centre (a rectangle's middle), corners and middles are offered;
  - Ctrl clicks on a corner of one part and the hole's centre of the other make the joint there: the corner lands on the
    hole's centre within 1e-6, and the joint holds them as persistent references ("at" in its origin);
  - Ctrl let go (a move without it): joint_snaps is null again;
  - Joint Origin, Between Two Faces: two flat tops clicked, OK: the origin on the plane midway, as d.origin(between=...) has it;
  - Joint, Two Edge Intersection for Component 2: two edges clicked, OK: Component 1's place lands where their lines meet;
  - screenshots of the snap points on the plate's top, light and dark (JSNAP_SHOTS: where; default the temp folder).

cleancad --no-recover --size 1400x900 --python tests/app/joint_snap_ui.py   (prints RESULT {..., "ok": ...})
"""
import math
import os
import tempfile
import traceback

import cleancad as cc

SHOTS = os.environ.get("JSNAP_SHOTS") or tempfile.gettempdir()
os.makedirs(SHOTS, exist_ok=True)
checks = []
failed = []


def check(name, ok, detail=""):
    checks.append(name)
    print("CHECK", name, bool(ok), "" if ok else detail, flush=True)
    if not ok:
        failed.append({"check": name, "detail": str(detail)})


def snaps():
    return cc.app.ui_state().get("joint_snaps")


def near(a, b, tol=1e-6):
    return all(abs(x - y) <= tol for x, y in zip(a, b))


def move(p, mods=""):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y, modifiers=mods)
    cc.app.wait(60)
    return x, y


def nearest(points, x, y):
    best, k = 1e300, -1
    for i, p in enumerate(points):
        if p["px"] is None:
            continue
        dd = math.hypot(p["px"][0] - x, p["px"][1] - y)
        if dd < best:
            best, k = dd, i
    return k


def find(points, kind, at):
    for i, p in enumerate(points):
        if p["kind"] == kind and near(p["at"], at, 1e-6):
            return i
    return -1


def ctrl_click_on(points, i):
    """Moves (Ctrl held) just beside snap i, then clicks there."""
    x, y = points[i]["px"]
    x, y = x + 2, y + 1
    cc.app.mouse("move", x, y, modifiers="ctrl")
    cc.app.wait(60)
    s = snaps()
    cc.app.mouse("click", x, y, modifiers="ctrl")
    cc.app.wait(300)
    return s


try:
    cc.app.theme("light")
    d = cc.Design("JointSnap")
    plate = d.component("Plate")
    s = d.sketch("ps", "XY")
    s.rect((-30, -20), (30, 20))
    s.circle((-15, 0), d=8)
    s.slot((2, 0), (12, 0), width=6)
    d.extrude("P", s, 8)
    d.box("Step", 10, 40, 16, center=(25, 0), op="join")
    d.activate()
    d.ground(plate, True)
    block = d.component("Block", transform=(0, 50, 0))
    d.box("B", 10, 10, 6)
    d.activate()
    pbody = next(b["id"] for b in d.bodies if b["createdBy"] == "P")
    bbody = next(b["id"] for b in d.bodies if b["createdBy"] == "B")
    check("built", not d.errors, d.errors)
    cc.app.view("iso"); cc.app.fit(); cc.app.wait(400)

    # ---- Ctrl over the block's top: its snap points; the nearest lit.
    cc.app.command("joint"); cc.app.wait(400)
    move((2, 51, 6))
    check("no lock without Ctrl", snaps() is None, snaps())
    x, y = move((2, 51, 6), "ctrl")
    j = snaps()
    check("Ctrl over the block's top: locked onto it", j is not None and j["face"].get("body", "").startswith(bbody), j and j["face"])
    pts = j["points"] if j else []
    kinds = sorted(p["kind"] for p in pts)
    check("the block's top: its centre, 4 corners, 4 middles", kinds == ["center"] + ["corner"] * 4 + ["midpoint"] * 4, kinds)
    check("each point on the top, z its normal", all(abs(p["at"][2] - 6) < 1e-9 and near(p["z"], [0, 0, 1], 1e-9) for p in pts),
          [(p["at"], p["z"]) for p in pts])
    check("the nearest is lit", j is not None and j["hot"] == nearest(pts, x, y), (j and j["hot"], nearest(pts, x, y)))
    corner = find(pts, "corner", [5, 55, 6])
    check("its corner (5, 55, 6) offered", corner >= 0, [p["at"] for p in pts])
    # Near the corner: it's lit; a click takes it.
    cx, cy = pts[corner]["px"]
    cc.app.mouse("move", cx + 2, cy + 1, modifiers="ctrl"); cc.app.wait(60)
    check("near the corner, the corner is lit", snaps() and snaps()["hot"] == corner, snaps() and snaps()["hot"])
    cc.app.mouse("click", cx + 2, cy + 1, modifiers="ctrl"); cc.app.wait(300)
    check("the click took it (the lock let go)", snaps() is None, snaps())
    # Let go of Ctrl: the plain hover again.
    move((-25, 10, 8))
    check("Ctrl let go: no snap points", snaps() is None, snaps())

    # ---- Ctrl over the plate's top (a hole and a slot): their centres too.
    ON = (-22, 10, 8)   # (on the top, clear of the hole)

    def lock_near_hole():
        """Ctrl down over the top, then (held) over to the hole's centre, beside it: the lock stays on the top."""
        move(ON)
        move(ON, "ctrl")
        hx, hy = cc.app.project((-15, 0, 8))
        cc.app.mouse("move", hx + 3, hy + 2, modifiers="ctrl")
        cc.app.wait(150)
        return hx + 3, hy + 2

    x, y = lock_near_hole()
    j = snaps()
    check("Ctrl over the plate's top: locked onto it", j is not None and j["face"].get("body", "").startswith(pbody), j and j["face"])
    pts = j["points"] if j else []
    hole = find(pts, "circle_center", [-15, 0, 8])
    check("the hole's centre offered", hole >= 0, [(p["kind"], p["at"]) for p in pts])
    check("the slot's arc centres offered", find(pts, "circle_center", [2, 0, 8]) >= 0 and find(pts, "circle_center", [12, 0, 8]) >= 0,
          [(p["kind"], p["at"]) for p in pts])
    check("the slot's outline centre offered (a closed outline's middle)", find(pts, "loop_center", [7, 0, 8]) >= 0,
          [(p["kind"], p["at"]) for p in pts])
    check("the top's outline (60 x 40 less the step) centre offered", find(pts, "loop_center", [-5, 0, 8]) >= 0,
          [(p["kind"], p["at"]) for p in pts])
    check("the plate's corners and middles offered", find(pts, "corner", [-30, -20, 8]) >= 0 and find(pts, "midpoint", [-30, 0, 8]) >= 0,
          [(p["kind"], p["at"]) for p in pts])
    check("about ten or more of them", len(pts) >= 10, len(pts))
    check("the hole's centre lit (the nearest)", j is not None and j["hot"] == nearest(pts, x, y) == hole, j and (j["hot"], hole))
    cc.app.screenshot(os.path.join(SHOTS, "joint_snap_light.png"))
    cc.app.theme("dark")
    lock_near_hole(); cc.app.wait(200)
    cc.app.screenshot(os.path.join(SHOTS, "joint_snap_dark.png"))
    cc.app.theme("light")
    x, y = lock_near_hole()
    check("still the hole's centre lit", snaps() and snaps()["hot"] == hole, snaps() and snaps()["hot"])
    cc.app.mouse("click", x, y, modifiers="ctrl"); cc.app.wait(300)
    cc.app.key("Return"); cc.app.wait(1500)
    joints = [t for t in d.timeline() if t[1] == "joint"]
    check("one joint made", len(joints) == 1 and not d.errors, (d.timeline(), d.errors))
    # The block's corner (5, 5, 6) in its own coordinates, on the hole's centre.
    landed = d.world_point(block, (5, 5, 6))
    check("the corner landed on the hole's centre (1e-6)", near(landed, [-15, 0, 8], 1e-6), landed)
    jf = next((f for f in d._definition()["features"] if f.get("type") == "joint"), None)
    a_origin, b_origin = jf["data"]["a"]["origin"], jf["data"]["b"]["origin"]
    check("held as the face and where on it (persistent)", "at" in a_origin and "at" in b_origin and "face" in a_origin["ref"] and
          isinstance(a_origin["ref"]["face"], dict) and "edge" in a_origin["at"]["ref"] and "vertex" in b_origin["at"]["ref"], (a_origin, b_origin))
    check("its references resolve by name", all(r["how"] in ("name", "context") for r in d.refs(joints[0][0])), d.refs(joints[0][0]))
    d.undo(); cc.app.wait(300)

    # ---- Joint Origin: Between Two Faces (the plate's top and the step's top, z = 8 and 16).
    cc.app.command("joint_origin"); cc.app.wait(400)
    cc.app.set_widget("command:mode", "Between Two Faces"); cc.app.wait(200)
    for p in ((-25, 12, 8), (25, 5, 16)):
        x, y = cc.app.project(p)
        cc.app.mouse("move", x, y); cc.app.mouse("click", x, y); cc.app.wait(300)
    cc.app.key("Return"); cc.app.wait(1200)
    jos = d.joint_origins
    check("a joint origin between the faces", len(jos) == 1 and not d.errors, (jos, d.errors))
    up = d.faces(pbody).normal("+Z")
    d.joint_origin("Ref", d.origin(between=(up.min("Z").first, up.max("Z").first)))
    ref = next(j for j in d.joint_origins if j["name"] == "Ref")
    made = next(j for j in d.joint_origins if j["name"] != "Ref") if jos else None
    check("on the plane midway (z = 12), as d.origin(between=...)", made is not None and abs(made["position"][2] - 12) < 1e-6 and
          near(made["position"], ref["position"], 1e-6), (made, ref))
    d.undo(); d.undo(); cc.app.wait(300)

    # ---- Joint: Component 2 by Two Edge Intersection (the plate's top front and left edges: their corner).
    cc.app.command("joint"); cc.app.wait(400)
    x, y = move((0, 50, 6))
    cc.app.mouse("click", x, y); cc.app.wait(300)   # Component 1: the block's top, its centre
    cc.app.set_widget("command:mode_2", "Two Edge Intersection"); cc.app.wait(200)
    check("Edges 2 shown", cc.app.visible_widget("command:edges_2"), cc.app.ui_state().get("panels"))
    for p in ((-10, -20, 8), (-30, 8, 8)):
        x, y = move(p)
        cc.app.mouse("click", x, y); cc.app.wait(300)
    cc.app.key("Return"); cc.app.wait(1500)
    joints = [t for t in d.timeline() if t[1] == "joint"]
    check("a joint by two edges", len(joints) == 1 and not d.errors, (d.timeline(), d.errors))
    landed = d.world_point(block, (0, 0, 6))
    check("the block's top centre where the edges meet (1e-6)", near(landed, [-30, -20, 8], 1e-6), landed)
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
print("RESULT", {"checks": len(checks), "failed": failed, "ok": not failed})
cc.app.quit()

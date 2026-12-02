"""A joint place's Normal Axis, as clicked: which of its triad's axes takes the pick's normal (a face's, a hole's axis).

  - Joint: Component 1 the block's top; Component 2 Ctrl-locked on the plate's top at the hole's centre. Ctrl+X before the
    click: the lit point's triad (under the mouse) has its X along the hole's axis; the click keeps it (normal "x");
  - the placed triad's X along the hole (+-Z, 1e-9), and the preview moves the block so its own up (its pick's normal, Z)
    lies along the triad's Z, across the hole; Y: the triad's Y along it, the block's up along the new Z; Z: back to today's
    (the block's top meets the plate's face to face: upside down on it);
  - OK: the joint's stored a-origin has "normal": "x", b's none, and the block stands as previewed;
  - the Normal Axis buttons ("command:normal_axis_2:y", ...) do as the keys do;
  - Joint Origin: Y on the hole's centre, OK: its X / Y / Z as d.origin(..., normal="y") has them;
  - a value field typed in (Offset): X goes into it, the Normal Axis stays.

cleancad --no-recover --size 1400x900 --python tests/app/joint_normal_ui.py   (prints RESULT {..., "ok": ...})
"""
import math
import traceback

import cleancad as cc

checks = []
failed = []


def check(name, ok, detail=""):
    checks.append(name)
    print("CHECK", name, bool(ok), "" if ok else detail, flush=True)
    if not ok:
        failed.append({"check": name, "detail": str(detail)})


def fd():
    return cc.app.ui_state().get("feature_dialog") or {}


def near(a, b, tol=1e-9):
    return a is not None and b is not None and all(abs(x - y) <= tol for x, y in zip(a, b))


def along(v, axis, tol=1e-9):
    """v along +-axis."""
    return v is not None and abs(abs(sum(x * y for x, y in zip(v, axis))) - 1) <= tol


def placed():
    """The triad drawn on the place (not the faint one under the mouse)."""
    t = [t for t in fd().get("triads", []) if not t["faint"]]
    return t[-1] if t else None


def hovered():
    t = [t for t in fd().get("triads", []) if t["faint"]]
    return t[-1] if t else None


def col(m, k):
    return [m[k], m[4 + k], m[8 + k]]


def move(p, mods=""):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y, modifiers=mods)
    cc.app.wait(60)
    return x, y


def click(p):
    x, y = move(p)
    cc.app.mouse("click", x, y)
    cc.app.wait(300)


HOLE = (-15, 0, 10)
ON = (-22, 10, 10)   # (the plate's top, clear of the hole)


def lock_near_hole():
    """Ctrl down over the plate's top, then (held) over beside the hole's centre: its centre lit."""
    move(ON)
    move(ON, "ctrl")
    hx, hy = cc.app.project(HOLE)
    cc.app.mouse("move", hx + 3, hy + 2, modifiers="ctrl")
    cc.app.wait(150)
    return hx + 3, hy + 2


def block_pose():
    return fd().get("preview_poses", {}).get(block)


try:
    cc.app.theme("light")
    d = cc.Design("JointNormal")
    plate = d.component("Plate")
    s = d.sketch("ps", "XY")
    s.rect((-30, -20), (30, 20))
    s.circle((-15, 0), d=8)
    d.extrude("P", s, 10)
    d.activate()
    d.ground(plate, True)
    block = d.component("Block", transform=(0, 50, 0))
    d.box("B", 10, 10, 6)
    d.activate()
    pbody = next(b["id"] for b in d.bodies if b["createdBy"] == "P")
    bbody = next(b["id"] for b in d.bodies if b["createdBy"] == "B")
    check("built", not d.errors, d.errors)
    cc.app.view("iso"); cc.app.fit(); cc.app.wait(400)

    # ---- Joint: Component 1 the block's top, Component 2 the hole's centre (Ctrl-locked), X before the click.
    cc.app.command("joint"); cc.app.wait(400)
    click((0, 51, 6))
    check("Component 2 takes the next pick", fd().get("active_field") == "_a", fd().get("active_field"))
    check("both places' Normal Axis Z to start", fd().get("normals") == {"_b": "z", "_a": "z"}, fd().get("normals"))
    x, y = lock_near_hole()
    j = cc.app.ui_state().get("joint_snaps")
    hot = j and j["points"][j["hot"]]
    check("locked, the hole's centre lit", hot and hot["kind"] == "circle_center" and near(hot["at"], HOLE, 1e-6), hot)
    h0 = hovered()
    check("the lit point's triad: Z along the hole", h0 and along(h0["z"], (0, 0, 1)), h0)
    cc.app.key("Ctrl+X"); cc.app.wait(200)
    check("Ctrl+X: Component 2's Normal Axis X", fd().get("normals", {}).get("_a") == "x", fd().get("normals"))
    check("still locked (Ctrl+X didn't take it)", cc.app.ui_state().get("joint_snaps") is not None)
    h1 = hovered()
    check("the lit point's triad turned: X along the hole, at its centre", h1 and along(h1["x"], (0, 0, 1)) and near(h1["at"], HOLE, 1e-6), h1)
    check("nothing undone by Ctrl+X", len(d.timeline()) >= 3 and not d.errors, d.timeline())
    cc.app.mouse("click", x, y, modifiers="ctrl"); cc.app.wait(1200)
    t = placed()
    check("the click kept it: the triad's X along the hole (1e-9)", t and along(t["x"], (0, 0, 1)) and near(t["at"], HOLE, 1e-6), t)
    check("X / Y / Z now set Component 2's", fd().get("normal_key") == "_normal_a", fd().get("normal_key"))
    m = block_pose()
    check("the preview moves the block: its up along the triad's Z (across the hole)", m and t and near(col(m, 2), t["z"], 1e-6) and abs(col(m, 2)[2]) < 1e-6,
          (m, t))
    check("the preview puts the block's top centre on the hole's centre", m and near([m[3] + 6 * m[2], m[7] + 6 * m[6], m[11] + 6 * m[10]], HOLE, 1e-6), m)

    cc.app.key("Y"); cc.app.wait(1200)
    t = placed()
    m = block_pose()
    check("Y: the triad's Y along the hole", fd().get("normals", {}).get("_a") == "y" and t and along(t["y"], (0, 0, 1)), (fd().get("normals"), t))
    check("Y: the block's up along the new Z", m and t and near(col(m, 2), t["z"], 1e-6) and abs(col(m, 2)[2]) < 1e-6, (m, t))
    cc.app.key("Z"); cc.app.wait(1200)
    t = placed()
    m = block_pose()
    check("Z: the triad's Z along the hole again", fd().get("normals", {}).get("_a") == "z" and t and along(t["z"], (0, 0, 1)), (fd().get("normals"), t))
    check("Z: face to face (the block upside down on the plate)", m and near(col(m, 2), [0, 0, -1], 1e-6), m)
    cc.app.key("X"); cc.app.wait(1200)
    cc.app.key("Return"); cc.app.wait(1500)
    jf = next((f for f in d._definition()["features"] if f.get("type") == "joint"), None)
    check("one joint made", jf is not None and not d.errors, (d.timeline(), d.errors))
    if jf:
        check("its a-origin holds normal x, b's none", jf["data"]["a"]["origin"].get("normal") == "x" and "normal" not in jf["data"]["b"]["origin"],
              jf["data"])
    w = d.world(block)
    check("the block stands as previewed: its up across the hole", abs(col(w, 2)[2]) < 1e-6, w)
    landed = d.world_point(block, (0, 0, 6))
    check("its top centre on the hole's centre", near(landed, HOLE, 1e-6), landed)

    # ---- Edited from the timeline: its Normal Axis comes back into the field.
    ji = next(i for i, t in enumerate(d.timeline()) if t[1] == "joint")
    cc.app.mouse("double", 20 + 30 * ji, 18, widget="timeline"); cc.app.wait(800)
    check("edited: Component 2's Normal Axis X in its field", fd().get("normals", {}).get("_a") == "x" and fd().get("normals", {}).get("_b") == "z",
          (cc.app.ui_state().get("feature"), fd().get("normals")))
    t = placed()
    check("edited: the triad's X along the hole", t and along(t["x"], (0, 0, 1)), t)
    cc.app.key("Escape"); cc.app.wait(400)
    # ---- The buttons do as the keys.
    d.undo(); cc.app.wait(400)
    cc.app.command("joint"); cc.app.wait(400)
    click((0, 51, 6))
    x, y = lock_near_hole()
    cc.app.mouse("click", x, y, modifiers="ctrl"); cc.app.wait(1000)
    cc.app.mouse("click", 5, 5, widget="command:normal_axis_2:y"); cc.app.wait(1000)
    t = placed()
    check("the Y button: Component 2's Normal Axis Y", fd().get("normals", {}).get("_a") == "y" and t and along(t["y"], (0, 0, 1)), (fd().get("normals"), t))
    cc.app.mouse("click", 5, 5, widget="command:normal_axis_1:x"); cc.app.wait(1000)
    check("the X button of Component 1: its own", fd().get("normals") == {"_b": "x", "_a": "y"}, fd().get("normals"))
    m = block_pose()
    # b's frame turned too: its x (the block's own up, its top's normal) lies along a's x (horizontal: a's x is old x).
    check("the block's up along Component 2's X now", m and t and near(col(m, 2), t["x"], 1e-6), (m, t))
    # A value field being typed in: X is a letter there.
    cc.app.key("X", widget="command:offset"); cc.app.wait(200)
    check("X typed into Offset goes into it", cc.app.widget_text("command:offset").lower().endswith("x"), cc.app.widget_text("command:offset"))
    check("... and the Normal Axis stays", fd().get("normals") == {"_b": "x", "_a": "y"}, fd().get("normals"))
    cc.app.key("Escape"); cc.app.wait(200)
    cc.app.key("Escape"); cc.app.wait(300)
    check("cancelled: no joint", not any(t[1] == "joint" for t in d.timeline()), d.timeline())

    # ---- Joint Origin: Y on the hole's centre.
    cc.app.command("joint_origin"); cc.app.wait(400)
    check("Joint Origin: its Normal Axis Z to start", fd().get("normals") == {"_at": "z"}, fd().get("normals"))
    x, y = lock_near_hole()
    cc.app.mouse("click", x, y, modifiers="ctrl"); cc.app.wait(600)
    cc.app.key("Y"); cc.app.wait(400)
    t = placed()
    check("Y: its triad's Y along the hole", fd().get("normals") == {"_at": "y"} and t and along(t["y"], (0, 0, 1)), (fd().get("normals"), t))
    cc.app.key("Return"); cc.app.wait(1200)
    made = [j for j in d.joint_origins]
    check("a joint origin", len(made) == 1 and not d.errors, (made, d.errors))
    top = d.faces(pbody).normal("+Z").max("Z").first
    hole_edge = d.edges(pbody).type("circle").max("Z").first
    d.joint_origin("Ref", d.origin(top, at=hole_edge, normal="y"))
    ref = next(j for j in d.joint_origins if j["name"] == "Ref")
    jo = next(j for j in d.joint_origins if j["name"] != "Ref") if made else None
    check("as d.origin(..., normal='y') has it", jo and near(jo["position"], ref["position"], 1e-6) and near(jo["x"], ref["x"], 1e-9) and
          near(jo["z"], ref["z"], 1e-9), (jo, ref))
    jf = next((f for f in d._definition()["features"] if f.get("type") == "joint_origin" and f["name"] != "Ref"), None)
    check("stored with normal y", jf and jf["data"]["origin"].get("normal") == "y", jf and jf["data"])
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
print("RESULT", {"checks": len(checks), "failed": failed, "ok": not failed})
cc.app.quit()

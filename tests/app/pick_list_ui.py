"""The pick list: everything under the cursor in SolidCraft's order (sketch points, sketch curves, vertices, edges, axes,
then by depth profiles, faces, planes), hidden things flagged (judged by the body's mesh tolerance, whatever the zoom),
kept while nothing changes; and the single pick (cc.app.pick) as before.

cleancad --no-recover --size 1400x900 --python tests/app/pick_list_ui.py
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


def kinds(lst):
    return [h["hit"] for h in lst]


def scenario():
    d = cc.Design("picklist")
    d.box("A", 40, 40, 10)          # -20..20, -20..20, 0..10
    assert not d.errors, d.errors
    cc.app.command("snap_to_grid")
    cc.app.view("iso")
    body = d.bodies[0]["id"]

    # ---- On the top face, near its front edge (y = -20, z = 10): the edge first, then the face.
    x, y = at((0, -20, 10))
    lst = cc.app.pick_list(x, y - 3)
    seen = [h for h in lst if not h["hidden"]]
    check("an edge 3 px off is listed", any(h["hit"] == "edge" for h in seen), kinds(lst))
    check("edges come before faces", kinds(seen).index("edge") < kinds(seen).index("face"), kinds(seen))
    cand = cc.app.pick_list(x, y - 3, "candidate")
    check("the candidate is the edge", cand and cand[0]["hit"] == "edge", cand)
    single = cc.app.pick(x, y - 3)
    check("cc.app.pick still answers with the one a click takes", single and single["kind"] == "edge", single)
    # Each kind's reach: an edge within 6 px, not 9.
    check("an edge 9 px off isn't", not any(h["hit"] == "edge" and not h["hidden"] and h["pixels"] < 6.5
                                            for h in cc.app.pick_list(x, y - 9)), cc.app.pick_list(x, y - 9))

    # ---- A corner: the vertex first, then its edges, then the face.
    x, y = at((20, -20, 10))
    lst = [h for h in cc.app.pick_list(x + 1, y + 1) if not h["hidden"]]
    ks = kinds(lst)
    check("a corner lists its vertex first", ks and ks[0] == "vertex", ks)
    check("then edges, then the face", "edge" in ks and ks.index("edge") > ks.index("vertex") and
          ("face" not in ks or ks.index("face") > max(i for i, k in enumerate(ks) if k == "edge")), ks)

    # ---- Hidden: the bottom back edge (y = +20, z = 0) seen through the box from the front-ish iso view.
    x, y = at((0, 20, 0))
    lst = cc.app.pick_list(x, y)
    back = [h for h in lst if h["hit"] == "edge" and abs(h["point"][1] - 20) < 1e-3 and abs(h["point"][2]) < 1e-3]
    check("a hidden edge is listed, flagged", back and back[0]["hidden"], lst)
    cand = cc.app.pick_list(x, y, "candidate")
    check("and the click takes what's in front", cand and not cand[0]["hidden"] and cand[0]["hit"] != "edge" or
          (cand and cand[0]["hit"] == "edge" and abs(cand[0]["point"][1] - 20) > 1e-3), cand)
    # Zoomed right out, the far edge is still hidden: the slack is the body's, not the camera's.
    cc.app.view("iso", zoom=0.08)
    x, y = at((0, 20, 0))
    far = [h for h in cc.app.pick_list(x, y) if h["hit"] == "edge" and abs(h["point"][1] - 20) < 1e-3 and abs(h["point"][2]) < 1e-3]
    check("zoomed out, still hidden", far and far[0]["hidden"], far)
    cc.app.view("iso")

    # ---- Reference geometry: a sketch on the top face (a line and a circle), its curve and profile before the model.
    s = d.sketch("Top", d.faces().normal("+Z").max("Z").first)
    s.line((-15, 5), (15, 5))
    s.circle((0, -8), r=5)
    cc.app.show("sketch:" + s.id)
    x, y = at((0, 5, 10))
    lst = [h for h in cc.app.pick_list(x, y) if not h["hidden"]]
    ks = kinds(lst)
    check("a sketch curve on a face is listed before the face", "sketch_curve" in ks and "face" in ks and
          ks.index("sketch_curve") < ks.index("face"), ks)
    check("the candidate is the curve", cc.app.pick_list(x, y, "candidate")[0]["hit"] == "sketch_curve",
          cc.app.pick_list(x, y, "candidate"))
    x, y = at((0, -8, 10))
    lst = [h for h in cc.app.pick_list(x, y) if not h["hidden"]]
    ks = kinds(lst)
    check("a profile on a face comes before the face (pulled towards the eye)", "profile" in ks and "face" in ks and
          ks.index("profile") < ks.index("face"), ks)

    # ---- A construction plane under the box: off the model it's listed; over a face, the face is (the plane hidden).
    d.plane("Under", base="XY", offset="-5 mm")
    x, y = at((24, 24, -5))
    lst = cc.app.pick_list(x, y)
    check("off the model the plane is there", any(h["hit"] == "plane" and not h["hidden"] for h in lst), lst)
    x, y = at((8, -2, 10))
    lst = cc.app.pick_list(x, y)
    seen = [h for h in lst if not h["hidden"]]
    check("over a face the plane under it is hidden, the face first", seen and seen[0]["hit"] == "face" and
          any(h["hit"] == "plane" and h["hidden"] for h in lst), kinds(lst))
    d.delete("Under")

    # ---- Kept while nothing changes; the camera moving makes it again.
    x, y = at((0, -20, 10))
    a = cc.app.pick_list(x, y - 3)
    b = cc.app.pick_list(x, y - 3)
    check("the same answer twice", a == b)
    cc.app.view("top")
    c = cc.app.pick_list(x, y - 3)
    check("another view, another list", c != a, (a, c))

    # ---- The context: with the faces' filter only, the same spot gives the face (the first the context takes).
    cc.app.hide("sketch:" + s.id)
    cc.app.view("iso")
    x, y = at((0, -20, 10))
    cc.app.command("select_face_priority")
    cand = cc.app.pick_list(x, y - 3, "candidate")
    check("faces only: the face under it", cand and cand[0]["hit"] == "face" and cand[0]["kind"] == "face", cand)
    allowed = [h["hit"] for h in cc.app.pick_list(x, y - 3) if h["accepted"]]
    check("the list says what the context takes", "edge" not in allowed and "face" in allowed, allowed)
    cc.app.command("select_body_priority")
    cand = cc.app.pick_list(x, y - 3, "candidate")
    check("bodies only: the face stands for its body", cand and cand[0]["kind"] == "body", cand)


try:
    scenario()
except Exception:
    traceback.print_exc()
    checks.append(("scenario ran", False, "exception"))
bad = [c for c in checks if not c[1]]
print("RESULT " + json.dumps({"ok": not bad, "passed": len(checks) - len(bad), "failed": [c[0] for c in bad]}), flush=True)
cc.app.quit()

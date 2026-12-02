"""The Mate dialog when its first mates move the part: the part is picked where it's shown (the preview's place), and what
was behind where it stood can be picked too. (It stayed pickable where it was, unseen: it took the clicks meant for what was
behind it, and clicks on it where it was seen missed, so a second mate's faces couldn't be picked.)

    cleancad --no-recover --size 1400x900 --python tests/app/mate_moving_ui.py

Prints RESULT {..., "ok": true|false}."""
import json, os, traceback

import cleancad as cc

out = {}
checks = {}


def click_px(px, py):
    cc.app.mouse("move", px, py)
    cc.app.mouse("click", px, py)
    cc.app.wait(400)


def click(p):
    click_px(*cc.app.project(p))


def listed(prefix, n=3):
    return [cc.app.visible_widget("%s%d" % (prefix, i)) for i in range(n)]


try:
    d = cc.Design("Moving")
    s = d.sketch("plate", "XY")
    s.rect_center((0, 0), 60, 40)
    d.extrude("Plate", s, 5, op="component")
    plate = d.occurrences[0]["path"]
    d.ground(plate, True)
    k = d.sketch("block", "XY")
    k.rect((20, -20), (30, -10))
    d.extrude("Block", k, 10, op="component")
    block = [o["path"] for o in d.occurrences if o["path"] != plate][0]
    d.move_occurrence(block, x=-30, y=10, z=15)   # off to one side, up in the air
    plate_body, block_body = d.bodies[0]["id"], d.bodies[1]["id"]
    cc.app.view("iso")
    cc.app.fit()
    cc.app.wait(400)
    cc.app.command("mate")
    cc.app.wait(300)
    # 1. The block's front and the plate's front: the preview moves the block onto that plane.
    click((-5, -10, 20))
    click((0, -20, 2.5))
    cc.app.wait(1000)
    # Where the block is seen now: its faces under the mouse.
    w, h = cc.app.view_size()
    seen = {}
    for px in range(0, int(w), 8):
        for py in range(0, int(h), 8):
            hit = cc.app.pick(px, py)
            if hit and hit.get("body") == block_body and hit.get("kind") == "face":
                seen.setdefault(hit["topo"], (px, py))
    out["block_faces_seen"] = sorted(seen)
    x, y = cc.app.project((-15, 12, 5))
    hit = cc.app.pick(x, y)
    out["plate_top_pickable"] = bool(hit) and hit.get("body") == plate_body
    # 2. A face of the block where it's seen (not the front, mated already): the first pair goes in, this one starts the next.
    other = [t for t in seen if t != 3] or list(seen)
    click_px(*seen[other[0]])
    out["after_third"] = [listed("command:remove__entities_"), listed("command:remove_mate_")]
    # ... and the plate's top.
    click((-15, 12, 5))
    out["after_fourth"] = [listed("command:remove__entities_"), listed("command:remove_mate_")]
    cc.app.key("Escape")
    cc.app.wait(300)
except Exception:
    out["error"] = traceback.format_exc()

print("OUT", json.dumps(out, default=str))
checks["no error"] = "error" not in out
checks["the block picked where it's seen"] = len(out.get("block_faces_seen", [])) >= 2
checks["what was behind where it stood can be picked"] = out.get("plate_top_pickable") is True
checks["a face of it where it's seen starts the next pair"] = out.get("after_third") == [[True, False, False], [True, False, False]]
checks["and the plate's top completes it"] = out.get("after_fourth") == [[True, True, False], [True, False, False]]
for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT", json.dumps({"checks": checks, "ok": all(checks.values())}))
cc.app.quit()

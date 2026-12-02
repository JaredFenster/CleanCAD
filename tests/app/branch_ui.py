"""Branching timeline, as clicked: right-click a feature > Branch From Here, named; what's added then goes in the branch only
(its own row on the timeline, coming off that feature); its name on the timeline clicked builds it, "Main" the main one; the
marker steps through the branch's features; Delete Branch from a branch feature's menu.
"""
import json
import traceback

import cleancad as cc

failed = []
checks = 0


def check(name, ok, detail=""):
    global checks
    checks += 1
    if not ok:
        failed.append({"check": name, "detail": str(detail)[:400]})


try:
    d = cc.Design("Branchy")
    s = d.sketch("s", "XY"); s.rect_center((0, 0), 60, 30); d.extrude("Plate", s, 5)
    d.fillet("Round", d.edges().parallel("Z"), "3 mm")
    cc.app.view("iso"); cc.app.fit(); cc.app.wait(300)
    h0 = cc.app.widget_rect("timeline")[3]
    cc.app.next_answer("Ribbed")
    offered = [m["text"] for m in cc.app.context_menu("timeline", x=20 + 30 * 2, y=18, entry="Branch From Here...")]
    check("Branch From Here offered", "Branch From Here..." in offered, offered)
    check("the branch made, off Round", [(b["name"], b["after"]) for b in d.branches] == [("Ribbed", "Round")], d.branches)
    check("its configuration active", d.active_configuration == "Ribbed", d.active_configuration)
    k = d.sketch("rib", "XY"); k.rect_center((0, 0), 4, 30)
    d.extrude("Rib", k, 15, op="join")
    cc.app.wait(300)
    check("added to the branch", d.branches[0]["features"] == ["rib", "Rib"], d.branches)
    check("the timeline a row taller", cc.app.widget_rect("timeline")[3] > h0, (h0, cc.app.widget_rect("timeline")))
    ribbed = d.bodies[0]["volume"]
    # The main timeline: "Main" clicked (its name, at the end of the main row).
    d.activate_configuration("Default"); cc.app.wait(200)
    st = {t[0]: t[2] for t in d.timeline()}
    check("main: the rib not built", st["Rib"] == "other branch" and d.bodies[0]["volume"] < ribbed, st)
    d.activate_configuration("Ribbed"); cc.app.wait(200)
    # Stepping back in the branch: the rib rolled back, then on again.
    cc.app.key("Ctrl+Left"); cc.app.wait(200)
    st = {t[0]: t[2] for t in d.timeline()}
    check("stepped back in the branch", st["Rib"] == "rolled back" and st["rib"] == "ok", st)
    cc.app.key("Ctrl+Right"); cc.app.wait(200)
    check("and on to its end", {t[0]: t[2] for t in d.timeline()}["Rib"] == "ok", d.timeline())
    # Stepped back on the main timeline with the branch active: no two cells on top of each other (a cell the active
    # configuration doesn't build, past the marker, stayed put while the one before it moved over it), and the
    # branch's row still starts right after the cell it comes off.
    d.activate_configuration("Default"); cc.app.wait(100)
    d.rectangular_pattern("Pat", "X", 2, "80 mm", bodies=[d.bodies[0]["id"]])   # (main, after the branch point)
    d.activate_configuration("Ribbed"); cc.app.wait(100)
    for at in ("Plate", "Round"):
        d.rollback(at); cc.app.wait(200)
        tl = json.loads(cc.app.widget_text("timeline"))
        overlaps = [(a, b) for i, a in enumerate(tl["cells"]) for b in tl["cells"][i + 1:]
                    if a["y"] == b["y"] and abs(a["x"] - b["x"]) < 28]
        check("no cells overlap, stepped back to " + at, not overlaps, (overlaps, tl))
        rnd = [c for c in tl["cells"] if c["name"] == "Round"][0]
        first = min((c for c in tl["cells"] if c["row"] == 1), key=lambda c: c["x"])
        check("the branch row starts after its cell, stepped back to " + at, first["x"] > rnd["x"] and first["x"] - rnd["x"] <= 30 + 12, (rnd, first))
    d.rollback(None); cc.app.wait(200)
    d.delete("Pat"); cc.app.wait(200)
    # A branch from inside another: back to the main timeline first, then off it.
    d.activate_configuration("Ribbed"); cc.app.wait(100)
    cc.app.next_answer("Second")
    cc.app.context_menu("timeline", x=20 + 30 * 1, y=18, entry="Branch From Here...")
    cc.app.wait(200)
    check("a branch made while in another", [b["name"] for b in d.branches] == ["Ribbed", "Second"] and d.active_configuration == "Second",
          (d.branches, d.active_configuration))
    # Delete Branch from its swoop (the arrow down to its row), right-clicked.
    tl = json.loads(cc.app.widget_text("timeline"))
    sw = [b for b in tl["branches"] if b["name"] == "Second"][0]
    cc.app.next_answer("yes")
    offered = [m["text"] for m in cc.app.context_menu("timeline", x=sw["x"], y=sw["y"], entry="Delete Branch Second")]
    cc.app.wait(300)
    check("the swoop's menu deletes its branch", [b["name"] for b in d.branches] == ["Ribbed"], (offered, d.branches))
    d.activate_configuration("Ribbed"); cc.app.wait(200)
    # Delete Branch, from the branch feature's own menu (the rib's cell: in the second row).
    cc.app.next_answer("yes")
    cc.app.context_menu("timeline", x=20 + 30 * 3 + 6, y=18 + 36, entry="Delete Branch")
    cc.app.wait(300)
    check("the branch deleted", d.branches == [] and "Rib" not in [t[0] for t in d.timeline()], (d.branches, d.timeline()))
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
print("RESULT", json.dumps({"checks": checks, "failed": failed, "ok": not failed}))
cc.app.quit()

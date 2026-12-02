"""SolidWorks' Mate dialog, as clicked: the mate suggested from the picks, chosen by hand, aligned as the parts stand, and
opened again from the timeline as it was made. A plate with a hole (grounded) and a pin: Concentric (the pin's side, the hole's
wall), then Distance 3 mm between the pin's top and the plate's.
"""
import json, math, os, traceback

import cleancad as cc

SP = os.environ.get("CLEANCAD_SHOTS", ".")
out = {}
try:
    d = cc.Design("Mates")
    s = d.sketch("plate", "XY")
    s.rect_center((0, 0), 60, 40)
    s.circle((15, 0), d="8 mm")
    d.extrude("Plate", s, 5, op="component")
    plate = d.occurrences[0]["path"]
    d.ground(plate, True)
    k = d.sketch("pin", "XY")
    k.circle((0, 0), d="8 mm")
    d.extrude("Pin", k, 20, op="component")
    pin = [o["path"] for o in d.occurrences if o["path"] != plate][0]
    d.move_occurrence(pin, x=-15, y=35, z=12)
    cc.app.view("iso"); cc.app.fit(); cc.app.wait(300)
    plate_body = d.bodies[0]["id"]
    hole = d.faces(plate_body).type("cylinder").first["topo"]

    def click(p):
        x, y = cc.app.project(p)
        cc.app.mouse("move", x, y); cc.app.mouse("click", x, y); cc.app.wait(250)

    def find_hole_wall():
        for deg in range(0, 360, 15):
            a = math.radians(deg)
            p = (15 + 3.99 * math.cos(a), 3.99 * math.sin(a), 2.5)
            x, y = cc.app.project(p)
            h = cc.app.pick(x, y)
            if h and h.get("kind") == "face" and h.get("topo") == hole and h["body"].startswith(plate_body):
                return p
        return None

    def kind():
        return cc.app.widget_text("command:standard_mates")

    # 1. Concentric: the pin's round face, then the hole's wall (suggested from the picks).
    cc.app.command("mate"); cc.app.wait(300)
    click((-15 + 4 * 0.7071, 35 - 4 * 0.7071, 22))
    wall = find_hole_wall()
    out["wall"] = wall
    click(wall)
    out["concentric_suggested"] = kind()
    cc.app.wait(600)
    cc.app.screenshot(SP + "/jmate1.png", -1)
    cc.app.key("Return"); cc.app.wait(800)
    out["after_concentric"] = ([t[:3] for t in d.timeline()], d.errors)
    w = d.world(pin)
    out["pin_axis_xy"] = [round(w[3], 3), round(w[7], 3)]
    out["ui_after_ok"] = cc.app.ui_state().get("dialog")
    # 2. The pin's top face and the plate's top: Coincident suggested; Distance 3 mm chosen by hand.
    cc.app.command("mate"); cc.app.wait(300)
    out["ui_second"] = cc.app.ui_state().get("dialog")
    w = d.world(pin)
    click((w[3] + 1.5, w[7] + 1.5, w[11] + 20))
    click((-20, -10, 5))
    out["two_flat_suggested"] = kind()
    cc.app.mouse("click", 10, 10, widget="command:standard_mates:distance"); cc.app.wait(200)
    cc.app.set_widget("command:distance", "3 mm"); cc.app.wait(800)
    out["picked_by_hand"] = kind()
    cc.app.screenshot(SP + "/jmate2.png", -1)
    cc.app.key("Return"); cc.app.wait(800)
    out["status_distance"] = cc.app.widget_text("prompt:text")
    out["after_distance"] = ([t[:3] for t in d.timeline()], d.errors)
    w = d.world(pin)
    out["pin_z"] = round(w[11], 3)
    # 3. Edit it again: the same dialog, as it was.
    cc.app.mouse("double", 20 + 30 * 5, 18, widget="timeline"); cc.app.wait(600)
    out["edit_kind"] = kind()
    out["edit_distance"] = cc.app.widget_text("command:distance")
    cc.app.key("Escape"); cc.app.wait(300)
    cc.app.view("iso"); cc.app.fit(); cc.app.wait(300)
    cc.app.screenshot(SP + "/jmate3.png")
except Exception:
    out["error"] = traceback.format_exc()
failed = []


def check(name, ok):
    if not ok:
        failed.append({"check": name, "out": out})


check("no error", "error" not in out)
check("concentric suggested", out.get("concentric_suggested") == "Concentric")
check("the pin on the hole's axis", out.get("pin_axis_xy") == [15.0, 0.0] or out.get("pin_axis_xy") == [15.0, -0.0])
check("coincident suggested for two flat faces", out.get("two_flat_suggested") == "Coincident")
check("distance chosen by hand", out.get("picked_by_hand") == "Distance")
check("both mates on the timeline", len([t for t in out.get("after_distance", [[]])[0] if t[1] == "joint"]) == 2)
check("the pin's top 3 mm over the plate", out.get("pin_z") == -12.0)
check("opened again as made", out.get("edit_kind") == "Distance" and out.get("edit_distance") == "3 mm")
print("RESULT", json.dumps({"checks": 8, "failed": failed[:1], "ok": not failed}, default=str))
cc.app.quit()

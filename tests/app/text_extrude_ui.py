"""Sketch text picked in the Extrude dialog, as clicked: a click on one letter takes the whole text (Fusion's), each
letter a profile with its holes kept (O, A). On a body's face: Join raises the letters, Cut sinks them; on an origin plane
with a rectangle round the text: the letters, not the rectangle's region under them, make a new body. Clicked again, the
text goes out; edited from the timeline, the picks are listed and OK keeps them. Before, a click on a letter took the face
under it (its outline extruded), and on a plane the region round the text: the letters couldn't be picked at all.

    cleancad --no-recover --size 1400x900 --python tests/app/text_extrude_ui.py

Prints RESULT {..., "ok": true|false}."""
import json
import traceback

import cleancad as cc

checks = {}


def click_world(p):
    x, y = cc.app.project(tuple(p))
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(300)


def letters_of(s):
    return [p for p in s.profiles() if p.get("text")]


def extrude_data(d, name=None):
    ex = [f for f in json.loads(d._doc.definition_json())["features"] if f["type"] == "extrude"]
    if name:
        ex = [f for f in ex if f["name"] == name]
    return ex[-1]["data"] if ex else {}


def rows():
    # The Profiles field's picks: a row each, with its x (folded out of its compact field first).
    if cc.app.visible_widget("command:profiles_faces:list") and not cc.app.visible_widget("command:profiles_faces:rows"):
        cc.app.mouse("click", 5, 5, widget="command:profiles_faces:list")
    n = 0
    while cc.app.visible_widget("command:remove_profiles_%d" % n):
        n += 1
    return n


def volume(d):
    return sum(b["volume"] for b in d.bodies)


try:
    # A block, a sketch on its top face with text.
    d = cc.Design("TextExtrude")
    base = d.sketch("base", "XY")
    base.rect_center((0, 0), 60, 30)
    d.extrude("Block", base, 10)
    top = d.faces().normal("+Z").max("Z").first
    t = d.sketch("Letters", top)
    tid = t.text("OA", (-15, -6), height="12 mm")
    letters = letters_of(t)
    area = sum(p["area"] for p in letters)
    checks["the text's letters are profiles (%d, %.1f mm2)" % (len(letters), area)] = len(letters) >= 2 and area > 20
    v0 = volume(d)
    cc.app.view("top"); cc.app.fit(); cc.app.wait(300)

    # Join: one letter clicked, the whole text taken.
    cc.app.command("extrude"); cc.app.wait(500)
    click_world(letters[0]["world"])
    checks["one click took every letter (%d rows)" % rows()] = rows() == len(letters)
    cc.app.set_widget("command:distance", "5 mm"); cc.app.wait(800)
    cc.app.key("Return"); cc.app.wait(1000)
    data = extrude_data(d)
    regions = data.get("profiles", {}).get("regions", [])
    checks["committed as the letters (%d regions, each the text's)" % len(regions)] = (
        len(regions) == len(letters) and all(r.get("text") == tid for r in regions))
    checks["no face outline extruded"] = "faces" not in data.get("profiles", {})
    v1 = volume(d)
    checks["joined: the letters raised 5 mm (%.1f, wanted %.1f)" % (v1 - v0, area * 5)] = abs((v1 - v0) - area * 5) < 0.02 * area * 5
    checks["one body"] = len(d.bodies) == 1

    # Edited from the timeline: its picks are listed, OK untouched keeps them.
    names = [x[0] for x in d.timeline()]
    cc.app.mouse("double", 20 + 30 * (len(names) - 1), 18, widget="timeline"); cc.app.wait(800)
    checks["editing lists the letters (%d rows)" % rows()] = rows() == len(letters)
    cc.app.key("Return"); cc.app.wait(1000)
    checks["OK'd untouched: the same (%.1f)" % volume(d)] = abs(volume(d) - v1) < 1e-3 * v1 and len(
        extrude_data(d).get("profiles", {}).get("regions", [])) == len(letters)

    # Cut: the same text sunk 2 mm (the extrude going into the body turns to Cut).
    d.delete(d.timeline()[-1][0]); cc.app.wait(300)
    checks["the raised letters deleted: back to the block"] = abs(volume(d) - v0) < 1e-3 * v0
    cc.app.show("Letters"); cc.app.wait(300)
    cc.app.command("extrude"); cc.app.wait(500)
    click_world(letters[-1]["world"])
    cc.app.set_widget("command:distance", "-2 mm"); cc.app.wait(800)
    cc.app.key("Return"); cc.app.wait(1000)
    v2 = volume(d)
    checks["cut: the letters sunk 2 mm (%.1f, wanted %.1f)" % (v0 - v2, area * 2)] = abs((v0 - v2) - area * 2) < 0.02 * area * 2

    # On an origin plane, a rectangle round the text: a letter clicked is the letter, not the region under it.
    e = cc.Design("TextPlane")
    s = e.sketch("s", "XY")
    s.rect((0, 0), (80, 30))
    sid = s.text("AB", (10, 8), height="14 mm")
    letters = letters_of(s)
    area = sum(p["area"] for p in letters)
    cc.app.view("top"); cc.app.fit(); cc.app.wait(300)
    cc.app.command("extrude"); cc.app.wait(500)
    click_world(letters[0]["world"])
    checks["on a plane: the letters, not the rectangle (%d rows)" % rows()] = rows() == len(letters)
    # Clicked again: out together.
    click_world(letters[-1]["world"])
    checks["clicked again: the text goes out (%d rows)" % rows()] = rows() == 0
    click_world(letters[0]["world"])
    cc.app.set_widget("command:distance", "10 mm"); cc.app.wait(800)   # (the depth the next extrude starts with: the default)
    cc.app.key("Return"); cc.app.wait(1000)
    checks["committed as the letters"] = all(r.get("text") == sid for r in extrude_data(e).get("profiles", {}).get("regions", [{}]))
    checks["a new body of the letters (%.1f, wanted %.1f)" % (volume(e), area * 10)] = abs(volume(e) - area * 10) < 0.02 * area * 10
except Exception:
    traceback.print_exc()
    checks["no exception"] = False

for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT", json.dumps({"checks": checks, "ok": all(checks.values())}))
cc.app.quit()

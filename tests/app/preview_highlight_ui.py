"""Hovering and selecting faces while a feature's preview stands in for the body. The preview is a mesh of its own in the same
place as the body it replaces; a highlight on the body's faces used to tie with it in the depth test, so a hovered face came out
in stripes and patches, and showed the face as it was (over a fillet's new round). Now a face's highlight is drawn on the face it
became in the preview, the shape that's seen. Checked by pixels: every sample of a hovered face highlighted, none of a fillet's
new face. (A hovered face is its own colour lightened, SolidCraft's quiet hover, not blue: highlighted is lighter than the same
place unhovered.) cleancad --no-recover --size 1400x900 --python <this>"""
import json
import math
import os
import tempfile
import traceback

import cleancad as cc

SHOTS = os.environ.get("CLEANCAD_SHOTS") or tempfile.gettempdir()
checks = []


def check(name, ok, detail=""):
    checks.append({"name": name, "ok": bool(ok), "detail": str(detail)[:400]})
    print("PASS" if ok else "FAIL", name, "" if ok else str(detail)[:400], flush=True)


def shot(name):
    p = os.path.join(SHOTS, "preview_hl_%s.png" % name)
    cc.app.screenshot(p)
    return p


def colour(path, world):
    w, h = cc.app.view_size()
    x, y = cc.app.project(world)
    return cc.app.image_pixel(path, x / w, y / h)


def lum(rgb):
    return 0.299 * rgb[0] + 0.587 * rgb[1] + 0.114 * rgb[2]


def highlighted(rgb, base):
    # The hover lightens the face's own colour (+40 a channel, then lit): clearly lighter than unhovered, and not blue.
    return lum(rgb) > lum(base) + 12 and (rgb[2] - rgb[0]) - (base[2] - base[0]) < 15


def unhovered(name, points):
    cc.app.mouse("move", 3, 3)
    cc.app.wait(300)
    p = shot(name + "_base")
    return [colour(p, w) for w in points]


def grid(fn, us, vs):
    return [fn(u, v) for u in us for v in vs]


def hover(world):
    x, y = cc.app.project(world)
    cc.app.mouse("move", x, y)
    cc.app.wait(400)


def main():
    cc.app.command("snap_to_grid")
    d = cc.Design("Previews")
    s = d.sketch("sk", "XY")
    s.rect_center((0, 0), 60, 40)
    d.extrude("E", s, 20)
    cc.app.view("iso")
    cc.app.wait(400)

    # Fillet on the top front edge (radius 6): the faces either side of it hovered.
    cc.app.command("fillet")
    cc.app.wait(300)
    x, y = cc.app.project((0, -20, 20))
    cc.app.mouse("click", x, y)
    cc.app.wait(800)
    cc.app.set_widget("command:radius", "6 mm")
    cc.app.wait(1000)
    top = grid(lambda u, v: (u, v, 20), (-25, -10, 5, 20, 25), (-12, 0, 10, 18))
    # (On the round, 70 degrees down it: clear of the picked edge, drawn where it was, across its middle.)
    rounds = [(u, -14 - 6 * math.sin(math.radians(70)), 14 + 6 * math.cos(math.radians(70))) for u in (-20, 0, 20)]
    front = grid(lambda u, z: (u, -20, z), (-25, -10, 5, 20, 25), (1, 4, 8, 12))
    base = unhovered("fillet", top + rounds + front)
    hover((5, 0, 20))
    p = shot("fillet_top")
    got = [colour(p, w) for w in top]
    check("fillet: the hovered top face is highlighted all over", all(highlighted(c, b) for c, b in zip(got, base)), list(zip(top, got, base)))
    got = [colour(p, w) for w in rounds]
    check("fillet: the highlight stops where the round starts", not any(highlighted(c, b) for c, b in zip(got, base[len(top):])),
          list(zip(rounds, got)))
    hover((5, -20, 8))
    p = shot("fillet_front")
    got = [colour(p, w) for w in front]
    check("fillet: the hovered front face is highlighted all over, no stripes",
          all(highlighted(c, b) for c, b in zip(got, base[len(top) + len(rounds):])), list(zip(front, got)))
    cc.app.key("Escape")
    cc.app.wait(200)

    # Offset Face on the top face, pulled up: the front face hovered (it grows in the preview). (Press Pull on a flat face is
    # Extrude now, SolidCraft's, whose join previews its tool alone: Offset Face's preview stands in for the body.)
    cc.app.command("offset_face")
    cc.app.wait(300)
    x, y = cc.app.project((5, 0, 20))
    cc.app.mouse("click", x, y)
    cc.app.wait(800)
    cc.app.set_widget("command:distance", "10 mm")
    cc.app.wait(1000)
    front = grid(lambda u, z: (u, -20, z), (-25, -10, 5, 20, 25), (1, 8, 16, 26))
    base = unhovered("presspull", front)
    hover((5, -20, 8))
    p = shot("presspull_front")
    got = [colour(p, w) for w in front]
    check("press pull: the hovered front face is highlighted all over, as it will be",
          all(highlighted(c, b) for c, b in zip(got, base)), list(zip(front, got, base)))
    cc.app.key("Escape")
    cc.app.wait(200)

    # And no dialog open: a hovered face is as it always was.
    front = grid(lambda u, z: (u, -20, z), (-25, 5, 25), (2, 10, 18))
    base = unhovered("plain", front)
    hover((5, -20, 8))
    p = shot("plain_front")
    got = [colour(p, w) for w in front]
    check("no preview: the hovered face is highlighted", all(highlighted(c, b) for c, b in zip(got, base)), list(zip(front, got, base)))


ok = True
try:
    main()
except Exception:
    traceback.print_exc()
    ok = False
with open(os.path.join(SHOTS, "preview_highlight_ui.json"), "w", encoding="utf-8") as f:
    json.dump(checks, f, indent=1)
failed = [c for c in checks if not c["ok"]]
print("RESULT", json.dumps({"checks": len(checks), "failed": len(failed), "ok": ok and not failed}), flush=True)
cc.app.quit()

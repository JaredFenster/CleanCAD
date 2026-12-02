"""Canvas, Decal and the standard parts dialog, as clicked; pictures seen in the view.

cleancad --no-recover --size 1400x900 --python tests/app/picture_ui.py
"""
import json
import os
import struct
import tempfile
import traceback
import zlib

import cleancad as cc

checks = []


def check(name, ok, info=""):
    checks.append((name, bool(ok), info))
    print(("ok   " if ok else "FAILED ") + name + ("  " + str(info) if info and not ok else ""), flush=True)


def until(fn, ms=4000):
    for _ in range(ms // 50):
        if fn():
            return True
        cc.app.wait(50)
    return fn()


def click(p):
    cc.app.mouse("move", p[0], p[1])
    cc.app.wait(50)
    cc.app.mouse("click", p[0], p[1])
    cc.app.wait(100)


def png(path, rgba, w=16, h=8):
    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)
    rows = b"".join(b"\0" + bytes(rgba) * w for _ in range(h))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))
    return path


def scenario(folder):
    shots = os.environ.get("CLEANCAD_SHOTS", folder)
    red = png(os.path.join(folder, "red.png"), (230, 20, 20, 255))
    green = png(os.path.join(folder, "green.png"), (20, 210, 40, 255))

    # ---- A canvas on a plane, from its dialog.
    d = cc.Design("pictures")
    d.plane("P", base="XY", offset=0)
    d.datum_extent("P", [-60, 60, -60, 60])
    cc.app.show("P")
    cc.app.view("top")
    cc.app.wait(200)
    cc.app.next_file(red)
    cc.app.command("canvas")
    cc.app.wait(150)
    click(cc.app.project((55, 55, 0)))
    cc.app.set_widget("command:width", "80 mm")
    cc.app.set_widget("command:opacity", "1")
    cc.app.wait(200)
    cc.app.key("Return")
    check("a canvas", until(lambda: len(d.pictures) == 1), (d.pictures, d.errors))
    check("its size", abs(d.pictures[0]["height"] - 40) < 1e-6, d.pictures)
    cc.app.mouse("move", 3, 3)
    cc.app.wait(300)
    shot = os.path.join(shots, "picture_canvas.png")
    cc.app.screenshot(shot)
    r, g, b = cc.app.image_pixel(shot, 0.5, 0.5)
    check("it shows, in its colour", r > 180 and g < 90 and b < 90, (r, g, b))

    # Hidden in the browser, it's gone.
    cc.app.hide("Canvas1")
    cc.app.wait(200)
    cc.app.screenshot(shot)
    r2, g2, b2 = cc.app.image_pixel(shot, 0.5, 0.5)
    check("hidden, it's gone", not (r2 > 180 and g2 < 90), (r2, g2, b2))
    cc.app.show("Canvas1")

    # ---- A decal on a box's top: seen on the face, hidden from below.
    e = cc.Design("decal")
    e.box("B", 60, 60, 10)
    cc.app.view("top")
    cc.app.wait(200)
    cc.app.next_file(green)
    cc.app.command("decal")
    cc.app.wait(150)
    click(cc.app.project((0, 0, 10)))
    cc.app.set_widget("command:width", "30 mm")
    cc.app.wait(200)
    cc.app.key("Return")
    check("a decal", until(lambda: len(e.pictures) == 1), (e.pictures, e.errors))
    cc.app.mouse("move", 3, 3)
    cc.app.select([])
    cc.app.wait(300)
    shot2 = os.path.join(shots, "picture_decal.png")
    cc.app.screenshot(shot2)
    r, g, b = cc.app.image_pixel(shot2, 0.5, 0.5)
    check("it shows on the face", g > 150 and r < 90 and b < 110, (r, g, b))
    # Off the picture, the face's own colour.
    r0, g0, b0 = cc.app.image_pixel(shot2, 0.5, 0.2)
    check("not past its edge", not (g0 > 150 and r0 < 90), (r0, g0, b0))
    cc.app.view("bottom")
    cc.app.wait(300)
    cc.app.screenshot(shot2 + ".below.png")
    r, g, b = cc.app.image_pixel(shot2 + ".below.png", 0.5, 0.5)
    check("not through the part", not (g > 150 and r < 90), (r, g, b))

    # An edit keeps its own picture.
    cc.app.view("top")
    n = len(e.timeline())
    image_before = e._definition()["features"][-1]["data"]["image"]
    cc.app.mouse("double", 20 + 30 * (n - 1), 18, widget="timeline")
    cc.app.wait(200)
    cc.app.set_widget("command:width", "20 mm")
    cc.app.wait(200)
    cc.app.key("Return")
    check("edit takes", until(lambda: abs(e.pictures[0]["width"] - 20) < 1e-6), e.pictures)
    check("the same picture", e._definition()["features"][-1]["data"]["image"] == image_before)

    # A file that isn't a picture says so.
    bad = os.path.join(folder, "bad.png")
    with open(bad, "wb") as f:
        f.write(b"not a picture")
    cc.app.wait(200)
    cc.app.next_file(bad)
    cc.app.command("canvas")
    cc.app.wait(100)
    check("no dialog for a file that isn't a picture", not cc.app.visible_widget("command:width"))

    # ---- A standard part from the dialog, as a component.
    k = cc.Design("parts")
    cc.app.command("insert_standard_part")
    cc.app.wait(150)
    cc.app.set_widget("command:family", "Hex Bolt")
    cc.app.wait(100)
    cc.app.set_widget("command:size", "M8")
    cc.app.set_widget("command:length", "30 mm")
    cc.app.wait(200)
    cc.app.key("Return")
    check("a bolt", until(lambda: k.bodies and k.bodies[0]["bbox"][0][2] < -29), (k.bodies, k.errors))
    check("in a component of its own", until(lambda: any(c["id"] for c in k.components)), k.components)
    cc.app.wait(200)
    cc.app.command("insert_standard_part")
    cc.app.wait(150)
    cc.app.set_widget("command:family", "Ball Bearing")
    cc.app.wait(100)
    cc.app.set_widget("command:bearing_number", "608")
    cc.app.wait(200)
    cc.app.key("Return")
    check("a bearing", until(lambda: len(k.bodies) == 2), (k.bodies, k.errors))
    check("no errors", not k.errors, k.errors)
    print("still pending: " + ", ".join(cc.app.pending_commands()), flush=True)


folder = tempfile.mkdtemp(prefix="cc_picture_")
try:
    scenario(folder)
except Exception:
    traceback.print_exc()
    checks.append(("scenario ran", False, "exception"))
bad = [c for c in checks if not c[1]]
print("RESULT " + json.dumps({"ok": not bad, "passed": len(checks) - len(bad), "failed": [c[0] for c in bad]}), flush=True)
cc.app.quit()

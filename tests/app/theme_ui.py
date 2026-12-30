# Preferences' Theme tab, driven as a user would, and what a theme reaches: run with
#   cleancad --no-recover --size 1400x900 --python tests/app/theme_ui.py
# Prints RESULT {..., "ok": ...}; pictures go to CLEANCAD_SHOTS if it's set.
import json
import os
import traceback

import cleancad as cc

checks = {}
shots = os.environ.get("CLEANCAD_SHOTS", "")


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def click(name):
    cc.app.mouse("click", 5, 5, widget=name)
    cc.app.wait(20)


def pixel(path, x, y):
    # A PNG's pixel, by Qt through the app's own Python: read with the standard library only.
    import struct
    import zlib

    data = open(path, "rb").read()
    pos, idat, w, h, bpp = 8, b"", 0, 0, 4
    while pos < len(data):
        n = struct.unpack(">I", data[pos:pos + 4])[0]
        tag = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + n]
        if tag == b"IHDR":
            w, h, depth, ctype = struct.unpack(">IIBB", body[:10])
            bpp = {2: 3, 6: 4}[ctype]
        elif tag == b"IDAT":
            idat += body
        pos += 12 + n
    raw = zlib.decompress(idat)
    stride = w * bpp
    rows, prev = [], bytearray(stride)
    i = 0
    for _ in range(h):
        f = raw[i]
        line = bytearray(raw[i + 1:i + 1 + stride])
        i += 1 + stride
        for k in range(stride):
            a = line[k - bpp] if k >= bpp else 0
            b = prev[k]
            c = prev[k - bpp] if k >= bpp else 0
            if f == 1:
                line[k] = (line[k] + a) & 255
            elif f == 2:
                line[k] = (line[k] + b) & 255
            elif f == 3:
                line[k] = (line[k] + (a + b) // 2) & 255
            elif f == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pr = a if pa <= pb and pa <= pc else b if pb <= pc else c
                line[k] = (line[k] + pr) & 255
        rows.append(line)
        prev = line
    p = rows[y][x * bpp:x * bpp + 3]
    return tuple(p)


def png_size(path):
    import struct

    return struct.unpack(">II", open(path, "rb").read()[16:24])


def run():
    d = cc.Design("theme")
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), "40 mm", "30 mm")
    d.extrude("plate", s, "12 mm")
    d.errors
    cc.app.view("home")
    cc.app.wait(50)

    start = cc.app.theme(body="steel", accent="blue", usage="one")
    cc.app.theme("dark")
    check("starts where the test puts it", cc.app.theme() == "dark", start)

    cc.app.preferences("theme")
    cc.app.wait(50)
    check("Preferences opens at Theme", cc.app.visible_widget("theme:summary"))
    check("cream by default", "Dark" in cc.app.widget_text("theme:summary") and "Cream" in cc.app.widget_text("theme:summary")
          and cc.app.widget_text("theme:part_hex") == "#F2E5CB", cc.app.widget_text("theme:summary"))

    def sample():
        path = os.path.join(shots or os.environ.get("TEMP", "/tmp"), "theme_default_part.png")
        cc.app.wait(80)
        cc.app.screenshot(path)
        w, h = png_size(path)
        return pixel(path, w // 2, h // 2)

    def part_colour(value):
        cc.app.set_widget("theme:part_hex", value)
        cc.app.key("Return", widget="theme:part_hex")
        cc.app.wait(150)

    cream = sample()
    check("cream part in viewport", cream[0] > cream[1] > cream[2], cream)
    part_colour("70A4CD")
    blue = sample()
    check("hex changes unpainted part", blue[2] > blue[0] + 30, blue)
    part_colour("#xxbad")
    check("invalid hex reverts", cc.app.widget_text("theme:part_hex") == "#70A4CD" and sample() == blue)
    click("theme:part_reset")
    check("cream restored", sample() == cream)


    check("custom colours start collapsed", not cc.app.visible_widget("theme:custom"))
    click("theme:custom_toggle")

    # Every swatch there, each doing what it says.
    bodies = ["steel", "graphite", "stone", "slate", "brass", "copper", "teal", "sage"]
    accents = ["blue", "teal", "green", "citron", "amber", "orange", "coral", "magenta", "violet"]
    for b in bodies:
        click("theme:body:" + b)
        check("body " + b, cc.app.theme(accent="blue")["body"] == b)
    for a in accents:
        click("theme:accent:" + a)
        got = cc.app.theme(body="steel")
        check("accent " + a, got["accent"] == a and got["usage"] == "one", got)
    for u in ["kind", "does", "one"]:
        click("theme:usage:" + u)
        check("usage " + u, cc.app.theme(body="steel")["usage"] == u)
    for i in range(4):
        check("preset %d there" % i, cc.app.visible_widget("theme:preset:%d" % i))

    # The whole window really changes: the view's background and the bodies' colour with it.
    click("theme:body:copper")
    click("theme:accent:teal")
    got = cc.app.theme(usage="one")
    check("custom colours set both", got["body"] == "copper" and got["accent"] == "teal", got)
    check("the summary follows", "Copper" in cc.app.widget_text("theme:summary") and "Teal" in cc.app.widget_text("theme:summary"),
          cc.app.widget_text("theme:summary"))
    cc.app.wait(50)
    tmp = os.environ.get("TEMP", "/tmp")
    a_path = os.path.join(shots or tmp, "theme_copper.png")
    cc.app.screenshot(a_path)
    if shots:
        cc.app.grab_widget("preferences:tabs", os.path.join(shots, "theme_prefs_copper_dark.png"))
        cc.app.screenshot(os.path.join(shots, "theme_window_copper_dark.png"), -1)
    # (Where the body's top is, as a share of the view: a screenshot is in device pixels, project in logical.)
    size = png_size(a_path)
    top = cc.app.project((0, 0, 12))
    at = (size[0] // 2, size[1] // 2)
    print("TOP", top, size, flush=True)
    copper_bg, copper_body = pixel(a_path, 8, 8), pixel(a_path, *at)

    click("theme:mode:light")
    check("light from the tab", cc.app.theme() == "light")
    click("theme:preset:0")  # Steel and blue
    cc.app.wait(50)
    b_path = os.path.join(shots or tmp, "theme_steel.png")
    cc.app.screenshot(b_path)
    if shots:
        cc.app.grab_widget("preferences:tabs", os.path.join(shots, "theme_prefs_steel_light.png"))
        cc.app.screenshot(os.path.join(shots, "theme_window_steel_light.png"), -1)
    steel_bg, steel_body = pixel(b_path, 8, 8), pixel(b_path, *at)
    check("the view's background follows the mode", copper_bg != steel_bg, (copper_bg, steel_bg))
    check("the body's colour follows", copper_body != steel_body and copper_body[0] > copper_body[2] + 15, (copper_body, steel_body))
    # The body colour is the model's alone: the window round it (view background, toolbar) stays as it was.
    rib_steel = os.path.join(shots or tmp, "theme_ribbon_steel.png")
    cc.app.grab_panel("ribbon", rib_steel)
    cc.app.theme(body="copper")
    cc.app.wait(50)
    c_path = os.path.join(shots or tmp, "theme_copper_light.png")
    cc.app.screenshot(c_path)
    rib_copper = os.path.join(shots or tmp, "theme_ribbon_copper.png")
    cc.app.grab_panel("ribbon", rib_copper)
    light_copper_bg, light_copper_body = pixel(c_path, 8, 8), pixel(c_path, *at)
    check("the body colour leaves the view's background alone", light_copper_bg == steel_bg, (light_copper_bg, steel_bg))
    check("the body colour leaves the toolbar alone", pixel(rib_copper, 3, 3) == pixel(rib_steel, 3, 3), (pixel(rib_copper, 3, 3), pixel(rib_steel, 3, 3)))
    check("and still colours the body", light_copper_body != steel_body, (light_copper_body, steel_body))
    cc.app.theme(body="steel")
    cc.app.wait(50)

    # An appearance of its own stays what it is under any theme.
    d.appearance(d.bodies[0]["name"], "#3060c0")
    cc.app.wait(30)
    c_path = os.path.join(shots or tmp, "theme_own.png")
    cc.app.screenshot(c_path)
    own_a = pixel(c_path, *at)
    cc.app.theme(body="copper", accent="teal")
    part_colour("#AABB44")
    cc.app.wait(30)
    cc.app.screenshot(c_path)
    own_b = pixel(c_path, *at)
    check("a body's own colour isn't the theme's", own_a == own_b and own_a[2] > own_a[0], (own_a, own_b))

    # A sketch and a command in another theme: nothing falls over, and it survives a design change.
    cc.app.theme("dark", body="brass", accent="violet", usage="kind")
    cc.app.edit_sketch(s)
    cc.app.wait(50)
    if shots:
        cc.app.screenshot(os.path.join(shots, "theme_window_brass_sketch.png"), -1)
    cc.app.finish_sketch()
    cc.app.command("extrude")
    cc.app.wait(50)
    cc.app.key("Escape")
    cc.app.wait(20)
    check("regenerates and draws in it", not d.errors)

    # The choice is remembered for next time: the Python answer is the saved one.
    now = cc.app.theme(body="brass")
    check("named as set", now == {"mode": "dark", "body": "brass", "accent": "violet", "usage": "kind"}, now)
    click("theme:preset:0")
    cc.app.theme("light", body="steel", accent="blue", usage="one")


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

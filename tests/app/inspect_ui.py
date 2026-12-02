# The surface analyses, Curvature Comb, Center of Mass, Physical Material and Component Colors, by hand: run with
#   cleancad --no-recover --size 1400x900 --python tests/app/inspect_ui.py
# Prints RESULT {..., "ok": ...}. Pictures go to CLEANCAD_SHOTS if it's set.
import json
import os
import struct
import tempfile
import traceback
import zlib

import cleancad as cc

checks = {}
shots = os.environ.get("CLEANCAD_SHOTS", "")
T = tempfile.mkdtemp(prefix="cc_inspect_")


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def png(path):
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
    rows, prev, i = [], bytearray(stride), 0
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
                line[k] = (line[k] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(line)
        prev = line
    return w, h, bpp, rows


def shot(name):
    p = os.path.join(shots or T, name + ".png")
    cc.app.screenshot(p)
    return p


def colours(path, point=None):
    """The pixel at the view's middle, and how many distinct broad colours are on the body's part of the picture."""
    w, h, bpp, rows = png(path)
    seen = set()
    for y in range(h // 4, 3 * h // 4, 6):
        for x in range(w // 4, 3 * w // 4, 6):
            p = rows[y][x * bpp:x * bpp + 3]
            seen.add((p[0] // 40, p[1] // 40, p[2] // 40))
    mid = tuple(rows[h // 2][(w // 2) * bpp:(w // 2) * bpp + 3])
    return mid, seen


def part():
    d = cc.Design("Inspect")
    d.box("B", 60, 40, 30)
    d.fillet("F", d.edges().parallel("Z"), "8 mm")
    s = d.sketch("t", d.faces().normal("+Z").max("Z").first)
    s.circle((0, 0), d="20 mm")
    d.extrude("Boss", s, "10 mm", op="join")
    d.errors
    cc.app.view("home")
    cc.app.wait(150)
    return d


def click(p):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(20)


def run():
    d = part()
    plain_mid, plain_colours = colours(shot("plain"))

    # Each analysis changes the picture while it's open, and gives it back when it closes.
    for cmd, name in [("zebra_analysis", "zebra"), ("draft_analysis", "draft"), ("curvature_map_analysis", "curvature"),
                      ("accessibility_analysis", "accessibility"), ("minimum_radius_analysis", "radius")]:
        cc.app.command(cmd)
        cc.app.wait(100)
        check(name + " opens", cc.app.visible_widget("analysis:panel"))
        mid, seen = colours(shot(name))
        check(name + " changes the picture", seen != plain_colours or mid != plain_mid, (mid, plain_mid, len(seen)))
        cc.app.mouse("click", 5, 5, widget="analysis:close")
        cc.app.wait(80)
        check(name + " closes", not cc.app.visible_widget("analysis:panel"))
        after, _ = colours(shot("after_" + name))
        check(name + " gives the picture back", after == plain_mid, (after, plain_mid))
        check(name + " changes nothing in the design", not d.errors and len(d.timeline()) == 4)

    # Draft and accessibility: the direction decides the colour, and a click on a flat face sets it.
    cc.app.command("accessibility_analysis")
    cc.app.wait(80)
    top = colours(shot("acc_up"))[0]
    cc.app.set_widget("analysis:direction", "-Z")
    cc.app.wait(60)
    bottom = colours(shot("acc_down"))[0]
    check("accessibility follows its direction", top != bottom, (top, bottom))
    click((-25, 0, 30))  # the top face
    cc.app.mouse("move", 3, 3)  # (off the model: what's under the mouse is highlighted)
    cc.app.wait(60)
    check("a click on a flat face takes its normal", cc.app.widget_text("analysis:direction") == "Picked Face", cc.app.widget_text("analysis:direction"))
    mid = colours(shot("acc_picked"))[0]
    check("and the top reads as reachable again", mid == top, (mid, top))
    # A mistyped value doesn't take it off.
    cc.app.mouse("click", 5, 5, widget="analysis:close")
    cc.app.wait(50)

    cc.app.command("draft_analysis")
    cc.app.wait(80)
    a = colours(shot("draft_a"))[0]
    cc.app.set_widget("analysis:value", "abc")
    cc.app.wait(40)
    b = colours(shot("draft_b"))[0]
    check("a mistyped value leaves it as it was", a == b, (a, b))
    cc.app.set_widget("analysis:value", "3")
    # Keep Showing: it stays after closing, until opened and unticked.
    cc.app.set_widget("analysis:keep", True)
    cc.app.mouse("click", 5, 5, widget="analysis:close")
    cc.app.wait(80)
    kept = colours(shot("draft_kept"))[0]
    check("Keep Showing keeps it", kept == a, (kept, a))
    cc.app.command("draft_analysis")
    cc.app.wait(60)
    cc.app.set_widget("analysis:keep", False)
    cc.app.mouse("click", 5, 5, widget="analysis:close")
    cc.app.wait(80)
    check("unticked, it's gone", colours(shot("draft_off"))[0] == plain_mid)

    # Curvature comb: clicks on a round edge, teeth, and the tightest radius said.
    cc.app.command("curvature_comb_analysis")
    cc.app.wait(80)
    check("the comb asks for edges", "curved" in cc.app.widget_text("comb:readout"), cc.app.widget_text("comb:readout"))
    e = d.edges().type("circle").first
    x0 = d.measure(e)
    # The boss's rim: a circle of radius 10 at the top.
    click((10, 0, 40))
    cc.app.wait(80)
    txt = cc.app.widget_text("comb:readout")
    print("comb says", ascii(txt), flush=True)
    check("the comb says the radius", "10.000" in txt, txt)
    if shots:
        cc.app.screenshot(os.path.join(shots, "comb.png"))
    cc.app.mouse("click", 5, 5, widget="comb:close")
    cc.app.wait(50)

    # Physical Material: pick, choose, apply: the body takes its colour and its mass follows.
    cc.app.command("physical_material")
    cc.app.wait(80)
    click((-25, 0, 30))
    cc.app.wait(30)
    row = None
    for i, line in enumerate(cc.app.widget_text("material:list").splitlines()):
        if "Brass" in line:
            row = i
    check("the library is listed", row is not None)
    cc.app.set_widget("material:list", row)
    cc.app.mouse("click", 5, 5, widget="material:apply")
    cc.app.wait(150)
    check("the material is on the body", d.bodies[0]["material"] == "Brass", d.bodies[0]["material"])
    check("and it takes the colour", d.bodies[0]["display_color"] == "#c9a44c", d.bodies[0]["display_color"])
    # Your own material.
    cc.app.set_widget("material:new_name", "Foam")
    cc.app.set_widget("material:new_density", "0.05")
    cc.app.set_widget("material:new_color", "#ffee88")
    cc.app.mouse("click", 5, 5, widget="material:new_add")
    cc.app.wait(60)
    check("a material of your own", "Foam" in [x["name"] for x in d.materials] and "Foam" in cc.app.widget_text("material:list"))
    # A bad one is refused with a reason, and nothing changes.
    cc.app.set_widget("material:new_name", "Bad")
    cc.app.set_widget("material:new_density", "-1")
    cc.app.mouse("click", 5, 5, widget="material:new_add")
    cc.app.wait(40)
    check("a bad one refused", "Bad" not in [x["name"] for x in d.materials] and "density" in cc.app.widget_text("material:message"), cc.app.widget_text("material:message"))
    # Remove from the body.
    cc.app.mouse("click", 5, 5, widget="material:clear")
    cc.app.wait(80)
    check("taken off again", d.bodies[0]["material"] is None)
    d.undo()
    cc.app.wait(80)
    check("undo puts it back", d.bodies[0]["material"] == "Brass")
    cc.app.mouse("click", 5, 5, widget="material:close")
    cc.app.mouse("move", 3, 3)
    cc.app.wait(80)
    w, h, bpp, rows = png(shot("brass"))
    m = rows[h // 2][(w // 2) * bpp:(w // 2) * bpp + 3]
    check("in the view too", m[0] > m[2] + 20, tuple(m))

    # Center of Mass: says the mass and the centre, in step with Python.
    cc.app.command("center_of_mass")
    cc.app.wait(100)
    txt = cc.app.widget_text("mass:readout")
    m = d.mass_properties(fallback=1.0)
    print("mass says", ascii(txt), flush=True)
    check("Center of Mass says the mass", "%.3f" % m["mass"] in txt, (txt, m["mass"]))
    check("and the centre", "%.3f" % m["center"][2] in txt, (txt, m["center"]))
    if shots:
        cc.app.screenshot(os.path.join(shots, "mass.png"))
    cc.app.mouse("click", 5, 5, widget="mass:close")
    cc.app.wait(50)

    # Component Colors: on, then off.
    a = cc.Design("Colors")
    p1 = a.component("One")
    a.box("A", 20, 20, 20)
    a.activate()
    p2 = a.component("Two", transform=(40, 0, 0))
    a.box("B", 20, 20, 20)
    a.activate()
    cc.app.view("home")
    cc.app.wait(150)
    before = colours(shot("comp_off"))[1]
    cc.app.command("display_component_colors")
    cc.app.wait(150)
    on = colours(shot("comp_on"))[1]
    check("component colors show", on != before, (len(on), len(before)))
    cc.app.command("display_component_colors")
    cc.app.wait(150)
    check("and go off", colours(shot("comp_off2"))[1] == before)


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

"""What snapping looks like, Fusion's way (not SolidCraft's chips and green ring): a small marker on what the click lands on
(a square on a point or a crossing, a triangle on a midpoint, a ring on a curve), inference lines dotted and thin, and by the
cursor the glyph of each constraint the click will make, drawn as the sketch draws that constraint's mark once it's made. A
line drawn level or plumb has the Horizontal / Vertical glyph by its middle. Light and dark themes, screenshots of each.

    cleancad --no-recover --size 1400x900 --python tests/app/sketch_snap_look_ui.py

Screenshots go to $CLEANCAD_SHOTS (else the temp folder): sketch_snap_look_<case>_<theme>.png; info["cursor"] has where the
cursor was in each (logical px), for a close look. Prints RESULT {..., "ok": true|false}."""
import json
import math
import os
import tempfile

import cleancad as cc

checks = {}
shots = os.environ.get("CLEANCAD_SHOTS", tempfile.gettempdir())
info = {"cursor": {}}


def at(u, v):
    return cc.app.project((u, v, 0.0))


def move(u, v, mods=""):
    x, y = at(u, v)
    cc.app.mouse("move", x, y, modifiers=mods)
    cc.app.wait(80)
    return cc.app.ui_state().get("sketch_editor", {})


def click(u, v):
    x, y = at(u, v)
    cc.app.mouse("move", x, y)
    cc.app.wait(60)
    cc.app.mouse("click", x, y)
    cc.app.wait(150)


def shot(name, theme, u, v):
    path = os.path.join(shots, "sketch_snap_look_%s_%s.png" % (name, theme))
    cc.app.screenshot(path)
    info["cursor"][name + "_" + theme] = at(u, v)
    return path


def inked(path, x, y, w, h, want, tol=60):
    """Whether a pixel near the colour `want` is in the box (logical px) of the picture."""
    vw, vh = cc.app.view_size()
    for j in range(h):
        for i in range(w):
            r, g, b = cc.app.image_pixel(path, (x + i) / vw, (y + j) / vh)[:3]
            if abs(r - want[0]) + abs(g - want[1]) + abs(b - want[2]) < tol:
                return True
    return False


try:
    d = cc.Design("snap_look")
    s = d.sketch("s", "XY")
    L1 = s.line((-40, 20), (0, 20))       # its middle at (-20, 20)
    L2 = s.line((-40, -30), (-10, -10))   # slanted
    C = s.circle((30, -20), r=10)
    for dim in s.dimensions:
        s.delete(dim["id"])
    P = s.point((40, 30))
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.command("snap_to_grid")        # grid snap off (as UI tests have it)
    cc.app.wait(250)
    x0, _ = at(0, 0)
    x1, _ = at(10, 0)
    ppm = abs(x1 - x0) / 10.0
    info["px_per_mm"] = ppm
    # The theme's tokens (round 4, docs/solidcraft/theme.md 4.4 and 6): where the click lands in the snap colour (the selection's
    # cyan), the constraint glyphs by the cursor in the guides' grey-blue on their chips.
    ink = {"light": (2, 132, 199), "dark": (56, 208, 255)}
    glyph_ink = {"light": (111, 135, 156), "dark": (128, 147, 164)}

    for theme in ("light", "dark"):
        cc.app.theme(theme)
        cc.app.wait(200)
        # A point: a square round it, the coincident glyph.
        cc.app.sketch_tool("point")
        st = move(40 + 3 / ppm, 30 - 2 / ppm)
        path = shot("point", theme, 40 + 3 / ppm, 30 - 2 / ppm)
        checks[theme + " point: the coincident glyph by the cursor"] = st.get("glyphs_shown") == ["coincident"]
        cx, cy = at(40 + 3 / ppm, 30 - 2 / ppm)
        checks[theme + " point: the glyph is drawn there, in the guide ink"] = inked(path, cx + 14, cy - 26, 18, 16, glyph_ink[theme])
        px_, py_ = at(40, 30)
        checks[theme + " point: a marker on the point"] = inked(path, px_ - 7, py_ - 7, 14, 14, ink[theme])
        # A midpoint: a triangle, the midpoint glyph.
        st = move(-20 + 3 / ppm, 20 + 2 / ppm)
        path = shot("midpoint", theme, -20 + 3 / ppm, 20 + 2 / ppm)
        mx, my = at(-20, 20)
        checks[theme + " midpoint: a triangle on the line's middle"] = inked(path, mx + 4, my + 3, 5, 4, ink[theme])
        checks[theme + " midpoint: the midpoint glyph"] = st.get("glyphs_shown") == ["midpoint"] and st.get("label_shown") == "Mid"
        # On a curve: a ring, the coincident glyph.
        u, v = -40 + 30 * 0.7, -30 + 20 * 0.7
        st = move(u + 1 / ppm, v - 1.5 / ppm)
        shot("on_curve", theme, u + 1 / ppm, v - 1.5 / ppm)
        checks[theme + " on a curve: the coincident glyph"] = st.get("glyphs_shown") == ["coincident"] and st.get("label_shown") == "On"
        cc.app.key("Escape")
        # The line tool: level with the start, the horizontal glyph by the cursor and by the line.
        cc.app.sketch_tool("line")
        click(-60, 50)
        st = move(-20, 50 + 3 / ppm)
        path = shot("horizontal", theme, -20, 50 + 3 / ppm)
        checks[theme + " horizontal: the glyph by the cursor and by the line"] = \
            st.get("glyphs_shown") == ["horizontal"] and st.get("line_glyph") == "H"
        mx, my = at(-40, 50)
        checks[theme + " horizontal: the line's glyph is drawn by its middle"] = inked(path, mx - 9, my - 26, 18, 18, glyph_ink[theme])
        cc.app.key("Escape")
        # Tangent to the circle from (60, 0): a ring on the tangent point, its dotted line, coincident + tangent glyphs.
        click(60, 0)
        dx, dy = 60 - 30, 0 + 20
        dd = math.hypot(dx, dy)
        base, alpha = math.atan2(dy, dx), math.acos(10 / dd)
        tu, tv = 30 + 10 * math.cos(base + alpha), -20 + 10 * math.sin(base + alpha)
        st = move(tu + 2 / ppm, tv + 2 / ppm)
        shot("tangent", theme, tu + 2 / ppm, tv + 2 / ppm)
        checks[theme + " tangent: coincident and tangent glyphs"] = st.get("glyphs_shown") == ["coincident", "tangent"]
        cc.app.key("Escape")
        # Perpendicular to L2 from (70, -50): its dotted line and the perpendicular glyph.
        click(70, -50)
        ux, uy = 30 / math.hypot(30, 20), 20 / math.hypot(30, 20)
        pu, pv = 70 - 25 * uy + 2 / ppm * ux, -50 + 25 * ux + 2 / ppm * uy
        st = move(pu, pv)
        path = shot("perpendicular", theme, pu, pv)
        checks[theme + " perpendicular: the glyph"] = st.get("glyphs_shown") == ["perpendicular"] and st.get("label_shown") == "⊥"
        # The dotted line runs back past the start: some of it inked, some of it not (dots, not a solid line).
        sx, sy = at(70, -50)
        tx, ty = at(70 + 6 * uy, -50 - 6 * ux)   # 6 mm back along the guide, past the start
        hits = 0
        for k in range(24):
            f = k / 24.0
            r, g, b = cc.app.image_pixel(path, (sx + (tx - sx) * f) / cc.app.view_size()[0], (sy + (ty - sy) * f) / cc.app.view_size()[1])[:3]
            hits += abs(r - glyph_ink[theme][0]) + abs(g - glyph_ink[theme][1]) + abs(b - glyph_ink[theme][2]) < 140   # (guides: the guide ink)
        info["perp_dots_" + theme] = hits
        checks[theme + " perpendicular: its line dotted (inked in places, not all along)"] = 0 < hits < 24
        cc.app.key("Escape")
        cc.app.key("Escape")
        # Tracking: past L1's middle and away level with it: a dotted guide, a small ring on the reference.
        cc.app.sketch_tool("select")
        move(-20, 20)
        st = move(20, 20 + 2 / ppm)
        shot("tracking", theme, 20, 20 + 2 / ppm)
        checks[theme + " tracking: a guide"] = st.get("guides", 0) >= 1
    cc.app.theme("light")
    checks["the sketch still solves"] = s.status()["solved"]
    cc.app.finish_sketch()
except Exception:
    import traceback
    traceback.print_exc()
    checks["no exception"] = False

ok = bool(checks) and all(checks.values())
print("RESULT " + json.dumps({"checks": checks, "info": info, "ok": ok}, default=str))
cc.app.quit()

"""The solid commands' dialogs, driven by hand in the window: Extrude (its lone profile taken,
the distance typed, OK), Fillet (an edge clicked, the radius), editing the extrude from the
timeline (its dialog with its values), Shell (a face clicked), Offset Plane (on a face) and
Hole at a sketch point. Each step checks the model it leaves; the previews are checked too
(what the view shows while the dialog is open).

    cleancad --no-recover --size 1400x900 --python tests/app/solid_ui.py

Screenshots go to the temp folder (solid_1..4.png); prints RESULT {..., "ok": true|false}."""
import json


def pytest_approx(v, tol=1e-3):
    class _A:
        def __eq__(self, o):
            return abs(o - v) < tol
    return _A()

import os
import tempfile

import cleancad as cc

S = tempfile.gettempdir()


class Checks(dict):
    def __setitem__(self, k, v):
        super().__setitem__(k, v)
        print("CHECK %s %s" % (k, v), flush=True)


checks = Checks()


def click(p):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)


def vol():
    return round(sum(b["volume"] for b in d.bodies), 1)


def types():
    return [t[1] for t in d.timeline()]


d = cc.Design("solid")
s = d.sketch("base", "XY")
s.rect((0, 0), (40, 30))
cc.app.view("home")

# Extrude from the sketch (started while editing it): its profile is taken; type the distance;
# the preview shows; Return.
cc.app.edit_sketch(s)
cc.app.command("extrude")
cc.app.set_widget("command:distance", "15")
cc.app.screenshot(os.path.join(S, "solid_1.png"))
checks["extrude_preview_no_commit"] = types() == ["sketch"]
cc.app.key("Return")
checks["extrude"] = types() == ["sketch", "extrude"] and vol() == 18000.0

# Fillet: click the top front edge, set the radius, OK.
cc.app.view("home")
cc.app.command("fillet")
click((20, 0, 15))
cc.app.set_widget("command:radius", "3")
cc.app.screenshot(os.path.join(S, "solid_2.png"))
cc.app.key("Return")
r = 3.0
fillet_vol = 18000 - (r * r - 3.14159265 * r * r / 4) * 40
checks["fillet"] = types()[-1] == "fillet" and abs(vol() - fillet_vol) < 1.0 and not d.errors

# Edit the extrude from the timeline (double-click it): its dialog shows 15; make it 20.
cell = [c for c in json.loads(cc.app.widget_text("timeline"))["cells"] if c["name"] == "blk"]
cx, cy = (cell[0]["x"], cell[0]["y"]) if cell else (20 + 30 * 1, 18)
cc.app.mouse("double", cx, cy, widget="timeline")
cc.app.set_widget("command:distance", "20")
cc.app.key("Return")
checks["edit_extrude"] = abs(vol() - (24000 - (r * r - 3.14159265 * r * r / 4) * 40)) < 1.0 and len(types()) == 3

# Shell: the top face out, 2 mm walls.
cc.app.view("home")
cc.app.command("shell")
click((20, 15, 20))
cc.app.set_widget("command:inside_thickness", "2")
cc.app.screenshot(os.path.join(S, "solid_3.png"))
cc.app.key("Return")
checks["shell"] = types()[-1] == "shell" and 7000 < vol() < 7300 and not d.errors   # a 2 mm wall

# Offset plane from the right side face (x = 40), 10 mm out.
cc.app.command("offset_plane")
click((40, 15, 10))
cc.app.set_widget("command:distance", "10")
cc.app.key("Return")
pl = [t for t in d.timeline() if t[1] == "plane"]
checks["offset_plane"] = len(pl) == 1 and pl[0][2] == "ok"

# Hole at a sketch point on the shell's floor (z = 2): the point clicked, 6 mm through all.
hs = d.sketch("holes", d.plane("floor", "XY", offset="2 mm"))
hs.point((20, 15))
cc.app.show("holes")
cc.app.view("top")
cc.app.command("hole")
click((20, 15, 2))
cc.app.set_widget("command:extents", "All")
cc.app.screenshot(os.path.join(S, "solid_4.png"))
before = vol()
cc.app.key("Return")
checks["hole"] = types()[-1] == "hole" and vol() < before - 30 and not d.errors

# Cancel leaves nothing behind.
n = len(types())
cc.app.command("chamfer")
cc.app.key("Escape")
checks["cancel"] = len(types()) == n

# As by hand: two profiles drawn in sketch mode, E (from sketch mode), the plate clicked.
d = cc.Design("byhand")
s = d.sketch("sk", "XY")
cc.app.edit_sketch(s)
cc.app.view("top")
cc.app.command("snap_to_grid")
cc.app.sketch_tool("rectangle")
click((0, 0, 0)); click((40, 30, 0))
cc.app.sketch_tool("circle")
click((28, 15, 0)); click((34, 15, 0))
cc.app.sketch_tool("select")
cc.app.view("home")
cc.app.key("E")                          # from sketch mode: its regions taken (the circle a hole)
cc.app.set_widget("command:distance", "10")
cc.app.key("Return")
plate = 40 * 30 * 10 - 3.14159265 * 36 * 10
checks["e_key_click_profile"] = types() == ["sketch", "extrude"] and abs(vol() - plate) < 2

# Selected first, then E: the circle's profile.
cc.app.show("sk")
cc.app.view("top")   # (from above: down the hole to it)
click((28, 19, 0))   # (not its centre: that's the centre point)
cc.app.key("E")
cc.app.set_widget("command:distance", "4")
cc.app.set_widget("command:operation", "New Body")
cc.app.key("Return")
checks["preselect_then_e"] = types()[-1] == "extrude" and abs(vol() - plate - 3.14159265 * 36 * 4) < 2
before = vol()

# A profile sketched on the body's top face is picked, not the hidden sketch under it.
top = d.faces().normal("+Z").max("Z").first
fs = d.sketch("onface", top)
cc.app.edit_sketch(fs)
cc.app.view("top")
cc.app.sketch_tool("rectangle")
click((2, 2, 10)); click((12, 12, 10))
cc.app.sketch_tool("select")
cc.app.view("home")
cc.app.key("E")                          # from the face's sketch: its rectangle taken
cc.app.set_widget("command:distance", "5")
cc.app.key("Return")
checks["on_face_profile"] = abs(vol() - (before + 500)) < 2   # 10 x 10 x 5 on the top

# A face extruded by dragging its arrow (Fusion's): up, then down into the block, where the
# operation turns to Cut by itself; the preview shows the tool see-through (SolidWorks').
d = cc.Design("drag")
b = d.sketch("b", "XY")
b.rect((0, 0), (40, 30))
d.extrude("blk", b, 10)
cc.app.view("home")
cc.app.command("extrude")
click((20, 15, 10))                       # the block's top face
cc.app.set_widget("command:value_box", "10")
cc.app.screenshot(os.path.join(S, "solid_5.png"))
x0, y0 = cc.app.project((20, 15, 20))
x1, y1 = cc.app.project((20, 15, 25))
n = ((x1 - x0) ** 2 + (y1 - y0) ** 2) ** 0.5
ux, uy = (x1 - x0) / n, (y1 - y0) / n
gx, gy = x0 + ux * 30, y0 + uy * 30      # on the arrow's shaft
tx, ty = cc.app.project((20, 15, 6))
tx, ty = tx + ux * 30, ty + uy * 30       # the grab point, 4 mm into the block
cc.app.mouse("move", gx, gy)
cc.app.mouse("press", gx, gy)
for i in range(1, 13):
    cc.app.mouse("drag", gx + (tx - gx) * i / 12, gy + (ty - gy) * i / 12)
cc.app.screenshot(os.path.join(S, "solid_6.png"))
cc.app.mouse("release", tx, ty)
cc.app.key("Return")
checks["drag_into_cuts"] = types() == ["sketch", "extrude", "extrude"] and abs(vol() - 40 * 30 * 6) < 130

# The value box: typed, Return commits.
cc.app.command("extrude")
click((20, 15, 6 if vol() < 12000 else 10))
cc.app.set_widget("command:value_box", "5")
cc.app.set_widget("command:operation", "Join")
cc.app.key("Return")
checks["value_box"] = abs(vol() - 40 * 30 * 11) < 130

# Typed straight away (no click in the box), as a dimension: the lone profile taken, "25".
d = cc.Design("typed")
s = d.sketch("s", "XY")
s.rect((0, 0), (20, 10))
cc.app.view("home")
cc.app.edit_sketch(s)
cc.app.command("extrude")
cc.app.type("2")
cc.app.type("5")
cc.app.key("Return")
checks["typed_distance"] = types() == ["sketch", "extrude"] and abs(vol() - 20 * 10 * 25) < 1

# A profile in the open extruded up into a block above it: Cut by itself; short of it, New Body.
d = cc.Design("auto")
blk = d.sketch("blk_sk", d.plane("p20", "XY", offset="20 mm"))
blk.rect((-10, -10), (30, 30))
d.extrude("blk", blk, 10)                 # z 20..30
s = d.sketch("s", "XY")
s.circle((10, 10), r=3)
cc.app.show("s")
cc.app.view("home")
cc.app.edit_sketch(s)
cc.app.command("extrude")
cc.app.set_widget("command:value_box", "25")   # into the block
cc.app.key("Return")
hole = 3.14159265 * 9 * 5
checks["auto_cut_into_body"] = abs(vol() - (40 * 40 * 10 - hole)) < 2 and len(d.bodies) == 1
cc.app.show("s")
cc.app.edit_sketch(s)
cc.app.command("extrude")
cc.app.set_widget("command:value_box", "25")
cc.app.set_widget("command:value_box", "8")    # back out of it: a new body
cc.app.key("Return")
checks["auto_new_when_clear"] = len(d.bodies) == 2 and abs(vol() - (40 * 40 * 10 - hole + 3.14159265 * 9 * 8)) < 2

# Flip Direction (a button): the block's top face pushed 4 mm in instead of out, so Cut by itself.
d = cc.Design("flip")
b = d.sketch("b", "XY")
b.rect((0, 0), (40, 30))
d.extrude("blk", b, 10)
cc.app.view("home")
cc.app.command("extrude")
click((20, 15, 10))
cc.app.set_widget("command:value_box", "4")
cc.app.set_widget("command:flip", "1")
cc.app.screenshot(os.path.join(S, "solid_7.png"))
cc.app.key("Return")
checks["flip_button_cuts"] = abs(vol() - 40 * 30 * 6) < 1

# Emptied value box: 0.00, the arrow still there (no preview, no error); then typed over.
cc.app.command("extrude")
click((20, 15, 6))
cc.app.set_widget("command:value_box", "")
cc.app.type("3")
cc.app.key("Return")
checks["empty_then_typed"] = abs(vol() - 40 * 30 * 9) < 1

# From the model (not a sketch): a sketch of two profiles, nothing is taken till one is picked. (A lone profile of the
# last sketch nothing uses is taken: SolidCraft's default, tests/app/extrude_smart_ui.py.)
d = cc.Design("nopick")
s = d.sketch("s", "XY")
s.rect((0, 0), (20, 10))
s.rect((30, 0), (50, 10))
cc.app.view("home")
cc.app.command("extrude")
cc.app.key("Return")                      # nothing picked: stays open, nothing made
checks["no_pick_outside_sketch"] = types() == ["sketch"]
cc.app.key("Escape")

# A face of block A extruded up into block B beside it (B overhangs part of A). SolidCraft's latch: going up off A it joins,
# and a join reaching another body stays a join (Fusion's rule made it a Cut): A, the boss and B one body.
d = cc.Design("ab")
a = d.sketch("a", "XY")
a.rect((0, 0), (40, 30))
d.extrude("A", a, 10)
b = d.sketch("b", d.plane("p20", "XY", offset="20 mm"))
b.rect((30, -10), (90, 40))
d.extrude("B", b, 10, op="new")
cc.app.command("extrude")
cc.app.view("top")
click((10, 15, 10))                       # A's top face (B covers only x > 30 of it)
cc.app.view("home", zoom=0.6)
cc.app.set_widget("command:value_box", "15")
cc.app.key("Return")
checks["face_into_other_body_joins"] = len(d.bodies) == 1 and abs(vol() - (40 * 30 * 10 + 60 * 50 * 10 + 40 * 30 * 15 - 10 * 30 * 5)) < 1

# Two Sides: an arrow and a value box each (side 2's "command:value_box_2").
d = cc.Design("two")
s = d.sketch("s", "XY")
s.rect((0, 0), (20, 10))
cc.app.view("home")
cc.app.edit_sketch(s)
cc.app.command("extrude")
cc.app.set_widget("command:direction", "Two Sides")
cc.app.set_widget("command:value_box", "6")
cc.app.set_widget("command:value_box_2", "4")
cc.app.screenshot(os.path.join(S, "solid_8.png"))
cc.app.key("Return")
checks["two_sides_two_boxes"] = abs(vol() - 200 * 10) < 1 and d.bodies[0]["bbox"][0][2] == pytest_approx(-4)

# The picks listed with an x each: one taken out, the other extruded.
d = cc.Design("list")
s = d.sketch("s", "XY")
s.rect((0, 0), (10, 10))
s.rect((20, 0), (30, 20))
cc.app.view("home")
cc.app.edit_sketch(s)
cc.app.command("extrude")                 # both profiles taken
cc.app.set_widget("command:value_box", "5")
cc.app.screenshot(os.path.join(S, "solid_9.png"))
if not cc.app.visible_widget("command:remove_profiles_0"):
    cc.app.mouse("click", 5, 5, widget="command:profiles_faces:list")   # (its compact field's picks folded out)
cc.app.mouse("click", 9, 9, widget="command:remove_profiles_0")
cc.app.key("Return")
checks["list_x_removes"] = len(d.bodies) == 1 and round(vol()) in (500, 1000)

# A picked profile clicked again: out; again: in.
d = cc.Design("toggle")
s = d.sketch("s", "XY")
s.rect((0, 0), (20, 10))
cc.app.view("home")
cc.app.edit_sketch(s)
cc.app.command("extrude")                 # taken
click((3, 3, 0))                          # out
cc.app.key("Return")
out_ok = types() == ["sketch"]
click((3, 3, 0))                          # in again
cc.app.set_widget("command:value_box", "2")
cc.app.key("Return")
checks["click_again_toggles"] = out_ok and types() == ["sketch", "extrude"] and abs(vol() - 400) < 1

# Profiles on one plane: a face on another plane clicked sets the distance to it instead.
d = cc.Design("plane")
bb = d.sketch("bb", "XY")
bb.rect((20, 0), (40, 30))
d.extrude("B", bb, 10)                    # a block beside, its top at z = 10
a = d.sketch("a", "XY")
a.rect((0, 0), (10, 10))
cc.app.view("home")
cc.app.edit_sketch(a)
cc.app.command("extrude")                 # a's square taken
cc.app.view("home")
click((30, 15, 10))                       # B's top face: 10 mm up, along the extrude
cc.app.key("Return")
checks["other_plane_sets_distance"] = abs(vol() - (6000 + 100 * 10)) < 1 and len(d.bodies) == 2

# Secondary profiles: a circle on a plane 20 mm up, extruded with the square.
d = cc.Design("secondary")
a = d.sketch("a", "XY")
a.rect((0, 0), (10, 10))
c = d.sketch("c", d.plane("p20", "XY", offset="20 mm"))
c.circle((30, 5), r=3)
cc.app.show("c")
cc.app.view("home")
cc.app.edit_sketch(a)
cc.app.command("extrude")
cc.app.view("home")
folded = not cc.app.visible_widget("command:secondary_profiles")
if folded:   # (under Advanced: opened, and shut again after, as the user had it)
    cc.app.mouse("click", 5, 5, widget="command:section")
cc.app.mouse("click", 5, 5, widget="command:secondary_profiles")
click((31, 5, 20))
cc.app.set_widget("command:value_box", "5")
cc.app.screenshot(os.path.join(S, "solid_10.png"))
if folded:
    cc.app.mouse("click", 5, 5, widget="command:section")
cc.app.key("Return")
checks["secondary_profiles"] = abs(vol() - (100 * 5 + 3.14159265 * 9 * 5)) < 1 and len(d.bodies) == 2

# The other tools as the extrude: an arrow, a value box typed into straight away.
def block(name):
    d = cc.Design(name)
    sk = d.sketch("b", "XY")
    sk.rect((0, 0), (40, 30))
    d.extrude("blk", sk, 10)
    cc.app.view("home")
    return d


d = block("fillet")
cc.app.command("fillet")
click((20, 0, 10))                        # the top front edge (40 long)
cc.app.type("2")                          # typed in the view: the radius
cc.app.screenshot(os.path.join(S, "solid_11.png"))
cc.app.key("Return")
r = 2.0
checks["fillet_typed"] = abs(vol() - (12000 - (r * r - 3.14159265 * r * r / 4) * 40)) < 1

# Select Similar (Tab): the edges like it (40 long, convex, square): all four of them.
d = block("similar")
cc.app.command("fillet")
click((20, 0, 10))
cc.app.key("Tab")
cc.app.set_widget("command:value_box", "1")
cc.app.screenshot(os.path.join(S, "solid_12.png"))
cc.app.key("Return")
checks["fillet_similar"] = abs(vol() - (12000 - 4 * (1 - 3.14159265 / 4) * 40)) < 1

# The last radius comes back (SolidWorks): 1 mm, as used just now.
d = block("again")
cc.app.command("fillet")
click((20, 0, 10))
cc.app.key("Return")
checks["fillet_remembers"] = abs(vol() - (12000 - (1 - 3.14159265 / 4) * 40)) < 1

d = block("shellbox")
cc.app.command("shell")
click((20, 15, 10))
cc.app.set_widget("command:value_box", "2")
cc.app.key("Return")
checks["shell_value_box"] = abs(vol() - (12000 - 36 * 26 * 8)) < 1

d = block("pp")
cc.app.command("press_pull")
click((20, 15, 10))
cc.app.set_widget("command:value_box", "3")
cc.app.key("Return")
checks["press_pull_value_box"] = abs(vol() - 40 * 30 * 13) < 1

# Angles have Fusion's dial. Revolve a quarter turn by its value box.
d = cc.Design("rev")
s = d.sketch("s", "XZ")
s.rect((5, 0), (10, 10))
ax = s.line((0, 0), (0, 20))
s.construction(ax)
cc.app.view("home")
cc.app.edit_sketch(s)
cc.app.command("revolve")                 # the rectangle taken; the axis next
cc.app.view("home")
click((0, 0, 12))                         # the construction line: the axis
cc.app.set_widget("command:type", "Angle")
cc.app.set_widget("command:value_box", "90")
cc.app.screenshot(os.path.join(S, "solid_13.png"))
cc.app.key("Return")
checks["revolve_dial_value"] = abs(vol() - 3.14159265 * (100 - 25) * 10 / 4) < 1

# Plane at angle by dragging its dial's handle from 30 to 60 degrees.
d = cc.Design("pangle")
s = d.sketch("s", "XY")
s.line((0, 0), (20, 0))
cc.app.view("home")
cc.app.command("plane_at_angle")
click((10, 0, 0))                         # the line: the axis (X); zero along Y, turning to Z
cc.app.set_widget("command:value_box", "30")
c0 = cc.app.project((10, 0, 0))
cy = cc.app.project((10, 1, 0))
cz = cc.app.project((10, 0, 1))
sc = max(((cy[0] - c0[0]) ** 2 + (cy[1] - c0[1]) ** 2) ** 0.5, ((cz[0] - c0[0]) ** 2 + (cz[1] - c0[1]) ** 2) ** 0.5)
R = 72 / sc
import math as _m
h30 = cc.app.project((10, R * _m.cos(_m.radians(30)), R * _m.sin(_m.radians(30))))
cc.app.mouse("move", *h30)
cc.app.mouse("press", *h30)
for k in range(1, 13):
    ang = _m.radians(30 + 30 * k / 12)
    cc.app.mouse("drag", *cc.app.project((10, R * _m.cos(ang), R * _m.sin(ang))))
cc.app.screenshot(os.path.join(S, "solid_14.png"))
cc.app.mouse("release", *cc.app.project((10, R * _m.cos(_m.radians(60)), R * _m.sin(_m.radians(60)))))
cc.app.key("Return")
angles = [v for v in d.params.values() if isinstance(v, float)]
checks["plane_dial_drag"] = types() == ["sketch", "plane"] and not d.errors and any(abs(v - _m.radians(60)) < _m.radians(1.5) for v in angles)

# Select Similar hovered: shown and previewed, not kept unless clicked.
d = block("hoversim")
cc.app.command("fillet")
click((20, 0, 10))
cc.app.set_widget("command:value_box", "1")
cc.app.mouse("enter", 10, 8, widget="command:similar_edges")   # hovered: the 4 shown, previewed
shown = len([x for x in cc.app.selection() if x.get("kind") == "edge"])
cc.app.mouse("leave", 10, 8, widget="command:similar_edges")   # left: back to the one
cc.app.key("Return")
checks["similar_hover_not_kept"] = shown == 4 and abs(vol() - (12000 - (1 - 3.14159265 / 4) * 40)) < 1

# Draft edited from the timeline: its dial and value box are back.
d = cc.Design("dredit")
s = d.sketch("b", "XY")
s.rect((0, 0), (40, 30))
d.extrude("blk", s, "10 mm")
d.draft("DR", d.faces().normal("-Y"), d.faces().normal("+Z").max("Z").first, "4 deg")
cc.app.view("home")
cc.app.mouse("double", 20 + 30 * 2, 18, widget="timeline")
checks["draft_edit_dial"] = cc.app.visible_widget("command:value_box")
cc.app.key("Escape")

# Tab: the next selection. Draft: Pull Direction first; Tab, the front face into Faces; Tab
# again (round to Pull Direction), the top face.
d = cc.Design("dtab")
s = d.sketch("b", "XY")
s.rect((0, 0), (40, 30))
d.extrude("blk", s, "10 mm")
front = d.faces().normal("-Y").first["topo"]
top = d.faces().normal("+Z").max("Z").first["topo"]
cc.app.view("home")
cc.app.command("draft")
cc.app.key("Tab")
click((20, 0, 5))
cc.app.key("Tab")
click((20, 15, 10))
cc.app.set_widget("command:value_box", "3")
cc.app.key("Return")
got = {(r.get("field"), tuple(r.get("topo") or [])) for r in d.refs(d.timeline()[-1][0])}
checks["tab_next_selection"] = d.timeline()[-1][1] == "draft" and ("faces", (front,)) in got and ("plane", (top,)) in got

# The timeline's selection shows on the model: an extrude's faces.
d = cc.Design("tlsel")
s = d.sketch("b", "XY")
s.rect((0, 0), (40, 30))
d.extrude("blk", s, "10 mm")
cc.app.view("home")
cc.app.mouse("click", 20 + 30 * 1, 18, widget="timeline")
picked = [x for x in cc.app.selection() if x.get("kind") == "face"]
cc.app.screenshot(os.path.join(S, "solid_tl.png"))
checks["timeline_highlights_faces"] = len(picked) == 6
cc.app.key("Escape", widget="timeline")

# Offset plane: previewed while its dialog is up.
d = cc.Design("opv")
s = d.sketch("b", "XY")
s.rect((0, 0), (40, 30))
d.extrude("blk", s, "10 mm")
cc.app.view("home")
cc.app.command("offset_plane")
click((20, 15, 10))
cc.app.set_widget("command:value_box", "15")
cc.app.screenshot(os.path.join(S, "solid_offset_plane.png"))
cc.app.key("Return")
checks["offset_plane_value"] = d.timeline()[-1][1] == "plane" and not d.errors

# The draft dial turns the way the face goes: the front face (-Y) with the pull up (+Z) leans
# in (+Y) going up. Its handle dragged from 10 to 25 deg that way: 25, the bottom out by 10 tan 25.
d = cc.Design("ddir")
s = d.sketch("b", "XY")
s.rect((0, 0), (40, 30))
d.extrude("blk", s, "10 mm")
cc.app.view("home")
cc.app.command("draft")
click((20, 15, 10))                       # Pull Direction: the top
click((20, 0, 5))                         # Faces: the front
cc.app.set_widget("command:value_box", "10")
c0 = cc.app.project((20, 0, 5))
cy = cc.app.project((20, 1, 5))
cz = cc.app.project((20, 0, 6))
sc = max(((cy[0] - c0[0]) ** 2 + (cy[1] - c0[1]) ** 2) ** 0.5, ((cz[0] - c0[0]) ** 2 + (cz[1] - c0[1]) ** 2) ** 0.5)
R = 72 / sc
hp = lambda deg: cc.app.project((20, R * _m.sin(_m.radians(deg)), 5 + R * _m.cos(_m.radians(deg))))
cc.app.mouse("move", *hp(10))
cc.app.mouse("press", *hp(10))
for k in range(1, 11):
    cc.app.mouse("move", *hp(10 + 15 * k / 10))
cc.app.mouse("release", *hp(25))
cc.app.key("Return")
ymin = d.bodies[0]["bbox"][0][1] if d.bodies else 0
checks["draft_dial_direction"] = d.timeline()[-1][1] == "draft" and abs(ymin + 10 * _m.tan(_m.radians(25))) < 0.3

# The timeline's selection stays while the camera moves (a middle-button drag); a click ends it.
d = cc.Design("tlcam")
s = d.sketch("b", "XY")
s.rect((0, 0), (40, 30))
d.extrude("blk", s, "10 mm")
cc.app.view("home")
cc.app.mouse("click", 20 + 30 * 1, 18, widget="timeline")
cc.app.mouse("press", 200, 200, button="middle")
cc.app.mouse("move", 260, 230, button="middle")
cc.app.mouse("release", 260, 230, button="middle")
kept = len([x for x in cc.app.selection() if x.get("kind") == "face"])
cc.app.mouse("click", 60, 60)
gone = len([x for x in cc.app.selection() if x.get("kind") == "face"])
checks["timeline_selection_survives_camera"] = kept == 6 and gone == 0

out = {"timeline": d.timeline(), "volume": vol(), "errors": d.errors}
out["ok"] = all(checks.values())
out["checks"] = checks
print("RESULT " + json.dumps(out, default=str))
cc.app.quit()

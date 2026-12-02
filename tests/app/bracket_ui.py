"""Phase 3's test: a bracket outline with tangent arcs, a slot and a hole, drawn by hand in the
sketch UI (mouse and keyboard events), and the same sketch built through the API. Both must
match the exact volume.

    cleancad --no-recover --size 1400x900 --python tests/app/bracket_ui.py

Screenshots go to the temp folder (bracket_1..3.png); prints RESULT {..., "ok": true|false}."""
import json
import math
import os

import cleancad as cc

import sys
import tempfile

S = tempfile.gettempdir()
out = {}


def px(u, v):
    return cc.app.project((u, v, 0))


def click(u, v):
    x, y = px(u, v)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)


def drag(u0, v0, u1, v1, steps=8):
    x, y = px(u0, v0)
    cc.app.mouse("move", x, y)
    cc.app.mouse("press", x, y)
    for k in range(1, steps + 1):
        t = k / steps
        x, y = px(u0 + (u1 - u0) * t, v0 + (v1 - v0) * t)
        cc.app.mouse("drag", x, y)
    cc.app.mouse("release", x, y)


def value(text):
    cc.app.type(text)
    cc.app.key("Return")


# ---- By hand ---------------------------------------------------------------------------
d = cc.Design("bracket by hand")
s = d.sketch("outline", "XY")
s.point((40, 0))                      # something to frame: the editor fits the sketch
s.point((-20, 20))
s.point((80, -20))
cc.app.edit_sketch(s)
cc.app.command("snap_to_grid")  # grid snap off: the clicks land where they are aimed
s.delete(*[p for p in s.points if p != "O"])             # (the framing points go again)

# The outline: a line, a tangent arc dragged off its end, a line back, a tangent arc home.
cc.app.sketch_tool("line")
click(0, -15)
click(60, -15)
drag(60, -15, 60, 15)
click(0, 15)
drag(0, 15, 0, -15)
cc.app.key("Escape")
cc.app.key("Escape")
cc.app.screenshot(os.path.join(S, "bracket_1.png"))

# A slot, and a hole on the right arc's centre.
cc.app.sketch_tool("slot")
click(15, 0)
click(32, 0)
click(32, 3)
cc.app.sketch_tool("circle")
click(60, 0)
click(64, 0)
cc.app.key("Escape")

# Dimensions, typed in place.
cc.app.sketch_tool("dimension")
click(30, -15)                        # the bottom line
click(30, -24)
value("60 mm")
click(74.9, -2.0)                     # the right arc: a radius
click(85, 10)                         # where it goes (as Fusion: placed, then typed)
value("15 mm")
click(60, 4)                          # the hole: a diameter
click(66, 9)
value("10 mm")
click(24, -3)                         # the slot's two sides: the distance between them
click(24, 3)
click(24, 10)
value("6 mm")
cc.app.key("Escape")
cc.app.screenshot(os.path.join(S, "bracket_2.png"))
out["hand_status"] = s.status()
out["hand_dims"] = sorted(round(x["value"], 6) for x in s.dimensions)
d.extrude("plate", s, "5 mm")
cc.app.finish_sketch()
out["hand_volume"] = d.volume()
out["hand_errors"] = d.errors
cc.app.view("iso")
cc.app.screenshot(os.path.join(S, "bracket_3.png"))

# ---- By an agent -------------------------------------------------------------------------
e = cc.Design("bracket by agent", show=False)
t = e.sketch("outline", "XY")
bottom = t.line((0, -15), (60, -15))
t.horizontal(bottom)
right = t.tangent_arc(bottom, (60, 15))
arcs = {c["id"]: c for c in t.curves}
top = t.line(arcs[right]["end"], (0, 15))
t.horizontal(top)
t.tangent_arc(top, bottom.p0)
slot = t.slot((15, 0), (32, 0), width="6 mm")
t.circle(arcs[right]["center"], d="10 mm")
t.distance(bottom, value="60 mm")
t.radius(right, "15 mm")
e.extrude("plate", t, "5 mm")
out["agent_volume"] = e.volume()
out["agent_status"] = t.status()

# Exact: a 60 x 30 stadium less a 17 mm slot 6 wide and a 10 mm hole, 5 thick.
out["expected"] = (60 * 30 + math.pi * 15 ** 2 - (17 * 6 + math.pi * 9) - math.pi * 25) * 5
ok = (abs(out["hand_volume"] - out["expected"]) < 1e-4 * out["expected"] and
      abs(out["agent_volume"] - out["expected"]) < 1e-6 * out["expected"] and
      not out["hand_errors"] and sorted(out["hand_dims"]) == [6.0, 10.0, 15.0, 60.0])
out["ok"] = ok
print("RESULT " + json.dumps(out))
sys.stdout.flush()
cc.app.quit()

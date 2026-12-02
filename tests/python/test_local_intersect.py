# An intersect of a small body with a far bigger one is done on the big one cut to a box round the small one first

# (CLEANCAD_LOCAL_INTERSECT=0), names and all, so what refers to its faces finds them.
import json
import os
import subprocess
import sys

import cleancad as cc

SCRIPT = r'''
import json, sys
import cleancad as cc
d = cc.Design("li", show=False)
a = d.sketch("a", "XY"); c1 = a.spline((0, 0), (40, 10), (80, -8), (120, 6))
p = d.plane("p", base="XY", offset=80)
b = d.sketch("b", "p"); c2 = b.spline((0, 0), (40, -9), (80, 11), (120, -4))
d.surface_loft("L", [[a.ref(c1)], [b.ref(c2)]])
d.thicken("Shell", [d.faces().first], "3 mm")
s = d.sketch("cut", "XZ")
s.rect_center((60, 40), 14, 10)
d.extrude("Cutter", s, 60, direction="symmetric", op="new")
bodies = d.bodies
shell = [x for x in bodies if x["name"] != bodies[-1]["name"]][-1]["name"]
d.combine("Mount", bodies[-1]["name"], [shell], op="intersect", keep_tools=True)
m = [x for x in d.bodies if x["name"] == bodies[-1]["name"]][0]
d.fillet("Soft", d.edges(m["id"]).type("bspline").first, "0.4 mm")
m = [x for x in d.bodies if x["name"] == bodies[-1]["name"]][0]
print(json.dumps({"errors": d.errors, "volume": d.measure(m["id"])["volume"], "faces": m["faces"]}))
'''


def run(local):
    env = dict(os.environ, CLEANCAD_LOCAL_INTERSECT="1" if local else "0")
    out = subprocess.run([sys.executable, "-c", SCRIPT], env=env, capture_output=True, text=True, timeout=600)
    line = [l for l in out.stdout.splitlines() if l.startswith("{")]
    assert line, out.stdout[-2000:] + out.stderr[-2000:]
    return json.loads(line[-1])


THIN = r'''
import json
import cleancad as cc
d = cc.Design("thin", show=False)
s = d.sketch("big", "XY"); s.rect_center((0, 0), 100, 100)
d.extrude("Block", s, 100, op="new")
t = d.sketch("sliver", "XY"); t.rect_center((0, 0), 2, 1)
d.extrude("Sliver", t, 0.05, op="new")
names = [b["name"] for b in d.bodies]
d.combine("Keep", names[1], [names[0]], op="intersect", keep_tools=True)
print(json.dumps({"errors": d.errors, "volumes": sorted(b["volume"] for b in d.bodies)}))
'''


def test_a_thin_body_intersected_with_a_big_one_does_not_recurse():
    # Its box enlarged was still more than 20 times its own, so the piece cut to it counted as "far bigger" again and
    
    out = subprocess.run([sys.executable, "-c", THIN], capture_output=True, text=True, timeout=300)
    line = [l for l in out.stdout.splitlines() if l.startswith("{")]
    assert out.returncode == 0 and line, (out.returncode, out.stdout[-2000:], out.stderr[-2000:])
    r = json.loads(line[-1])
    assert not r["errors"], r
    assert abs(r["volumes"][0] - 0.1) < 1e-6 and abs(r["volumes"][1] - 1e6) < 1e-3, r


def test_the_local_intersect_gives_what_the_whole_one_does():
    whole, local = run(False), run(True)
    assert not whole["errors"] and not local["errors"], (whole, local)
    assert abs(whole["volume"] - local["volume"]) / whole["volume"] < 1e-5, (whole, local)
    assert whole["faces"] == local["faces"], (whole, local)

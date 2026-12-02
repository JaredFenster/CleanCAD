"""Mirrored parts in the window: Insert > Insert Mirrored into Current Design (the file, then the plane: "insert:mirror_yz" ...;
cc.app.next_answer("YZ")) brings the part's mirror image as a component of its own, "<part> (Mirror)"; Insert Derive's Mirror
("derive:mirror": None / Across YZ / Across XZ / Across XY) brings the bodies mirrored. Both the same volume as the part, its
box mirrored, and both follow the part after it changes (Update).
cleancad --no-recover --size 1400x900 --python <this>
"""
import json
import os
import tempfile
import traceback

import cleancad as cc

SHOTS = os.environ.get("CLEANCAD_SHOTS") or os.path.join(tempfile.gettempdir(), "cleancad_mirror_part_ui")
os.makedirs(SHOTS, exist_ok=True)
checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if ok or detail is None else ascii(detail)[:500], flush=True)


def wait_for(fn, ms=15000):
    for _ in range(ms // 100):
        try:
            if fn():
                return True
        except Exception:
            pass
        cc.app.wait(100)
    return False


def bracket(path, w=60):
    d = cc.Design("bracket", show=False)
    d.param("w", "%g mm" % w)
    s = d.sketch("sk", "XY")
    s.polyline((0, 0), ("w", 0), ("w", 15), (20, 15), (20, 40), (0, 40), closed=True)
    s.circle((8, 30), d=5)
    d.extrude("Plate", s, 6)
    d.bodies
    d.save(path)
    return d


def run():
    folder = tempfile.mkdtemp()
    path = os.path.join(folder, "bracket.ccd")
    src = bracket(path)
    vol = src.measure(src.bodies[0]["id"])["volume"]
    box = src.bodies[0]["bbox"]

    # ---- Insert Mirrored, in an assembly.
    a = cc.Design("asm", kind="assembly")
    cc.app.wait(300)
    specs = [r for r in cc.app.command_specs() if r.get("id") == "insert_mirrored_into_current_design"]
    check("the command is there and enabled in an assembly", specs and specs[0].get("enabled", True), specs)
    cc.app.next_file(path)
    cc.app.next_answer("YZ")
    cc.app.command("insert_mirrored_into_current_design")
    check("it comes in", wait_for(lambda: len(a.bodies) == 1), a.bodies)
    comps = [c["name"] for c in a.components if c["id"]]
    check("a component of its own, named for its mirror", comps == ["bracket (Mirror)"], comps)
    feats = [f for f in a._definition()["features"] if f["type"] == "external_design"]
    check("the insert is mirrored across YZ", feats and feats[0]["data"].get("mirror") == "YZ", feats and feats[0]["data"].get("mirror"))
    if a.bodies:
        b = a.bodies[0]
        check("the same volume", abs(a.measure(b["id"])["volume"] - vol) < 1e-6 * vol, a.measure(b["id"])["volume"])
        (x0, y0, z0), (x1, y1, z1) = box
        bb = b["bbox"]
        check("its box mirrored in its own coordinates", abs(bb[0][0] + x1) < 1e-6 and abs(bb[1][0] + x0) < 1e-6 and
              abs(bb[0][1] - y0) < 1e-6, bb)
    cc.app.fit()
    cc.app.wait(400)
    cc.app.screenshot(os.path.join(SHOTS, "insert_mirrored.png"))
    # Cancelled at the plane: nothing.
    cc.app.next_file(path)
    cc.app.next_answer("cancel")
    cc.app.command("insert_mirrored_into_current_design")
    cc.app.wait(1500)
    check("cancelled at the plane, nothing comes in", len(a.bodies) == 1, len(a.bodies))

    # ---- Insert Derive with Mirror, in a part.
    p = cc.Design("part")
    cc.app.wait(300)
    cc.app.next_file(path)
    cc.app.command("insert_derive")
    cc.app.wait(800)
    check("the Derive panel has Mirror", cc.app.visible_widget("derive:mirror"))
    cc.app.set_widget("derive:mirror", "Across XZ")
    cc.app.mouse("click", 5, 5, widget="derive:ok")
    check("derived", wait_for(lambda: len(p.bodies) == 1), p.bodies)
    der = [f for f in p._definition()["features"] if f["type"] == "derive"]
    check("the derive mirrored across XZ, named Mirror bracket",
          der and der[0]["data"].get("derive", {}).get("mirror") == "XZ" and der[0]["name"] == "Mirror bracket",
          der and (der[0]["name"], der[0]["data"].get("derive")))
    if p.bodies:
        b = p.bodies[0]
        check("derived: the same volume, y the other way", abs(p.measure(b["id"])["volume"] - vol) < 1e-6 * vol and
              abs(b["bbox"][0][1] + box[1][1]) < 1e-6 and abs(b["bbox"][1][1] + box[0][1]) < 1e-6, b["bbox"])

    # ---- The part changes: both follow, mirrored.
    e = cc.open(path, show=False)
    e.set(w="80 mm")
    e.bodies
    e.save(path)
    st = os.stat(path)
    os.utime(path, (st.st_atime, st.st_mtime + 2))
    p.update_references()
    a.update_references()
    check("the derive follows, mirrored", p.bodies and abs(p.bodies[0]["bbox"][1][0] - 80) < 1e-6 and
          abs(p.bodies[0]["bbox"][0][1] + 40) < 1e-6, p.bodies and p.bodies[0]["bbox"])
    check("the insert follows, mirrored", a.bodies and abs(a.bodies[0]["bbox"][0][0] + 80) < 1e-6, a.bodies and a.bodies[0]["bbox"])
    check("nothing red", not p.errors and not a.errors, (p.errors, a.errors))


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

"""Threads in the window: a plain face drawn as threaded only where the thread is, its preview in the dialog, a modelled one through the dialog. cleancad --no-recover --size 1400x900 --python <this>"""
import json
import os
import traceback

import cleancad as cc

results = []
SHOTS = os.environ.get("CLEANCAD_SHOTS") or os.environ.get("TEMP") or "/tmp"


def check(name, ok, detail=""):
    results.append((name, bool(ok), str(detail)))
    if not ok:
        print("FAILED", name, detail, flush=True)


def along_the_rod(d, name, x, z0, z1, n=120):
    """The brightness down the middle of a rod in the front view, from z0 to z1."""
    path = os.path.join(SHOTS, name + ".png")
    cc.app.screenshot(path)
    w, h = cc.app.view_size()
    out = []
    for i in range(n):
        z = z0 + (z1 - z0) * i / (n - 1)
        px, py = cc.app.project((x, -4, z))
        out.append(sum(cc.app.image_pixel(path, px / w, py / h)[:3]) / 3)
    return out


def ripple(values):
    """How much neighbouring samples differ: a thread's bands, or a plain surface's nothing."""
    return sum(abs(a - b) for a, b in zip(values, values[1:])) / max(1, len(values) - 1)


def main():
    d = cc.Design("threads")
    s = d.sketch("c", "XY")
    s.circle((0, 0), d="8 mm")
    d.extrude("rod", s, "20 mm")
    volume = d.volume()
    cc.app.view("front", zoom=1.0)
    cc.app.wait(300)
    plain = ripple(along_the_rod(d, "thread_plain", 0, 1, 19))
    check("a plain rod has no bands", plain < 1.0, plain)

    # Through the dialog, not modelled: nothing moves, and the preview already shows it.
    cc.app.command("thread")
    cc.app.wait(150)
    x, y = cc.app.project((0, -4, 10))
    cc.app.mouse("move", x, y)
    cc.app.wait(40)
    cc.app.mouse("click", x, y)
    cc.app.wait(600)
    check("the dialog's open", cc.app.visible_widget("command:size"))
    preview = ripple(along_the_rod(d, "thread_preview", 0, 1, 19))
    check("its preview draws the thread", preview > 3 * max(plain, 0.5), (preview, plain))
    cc.app.key("Return")
    cc.app.wait(500)
    check("it's made", [t[1] for t in d.timeline()][-1] == "thread", d.timeline())
    check("no geometry changed", d.volume() == volume and d.bodies[0]["faces"] == 3, d.bodies[0])
    drawn = ripple(along_the_rod(d, "thread_drawn", 0, 1, 19))
    check("the face is drawn threaded", drawn > 3 * max(plain, 0.5), (drawn, plain))

    # Only where the thread is.
    d.edit(d.timeline()[-1][0], length="8 mm", offset="0 mm")
    cc.app.wait(500)
    t = d.info()["threads"][0]["drawn"][0]
    a = t["origin"][2] + t["direction"][2] * t["start"]
    b = t["origin"][2] + t["direction"][2] * t["end"]
    lo, hi = sorted([a, b])
    inside = ripple(along_the_rod(d, "thread_part", 0, lo + 0.5, hi - 0.5))
    rest = (1, lo - 1) if lo > 2 else (hi + 1, 19)
    outside = ripple(along_the_rod(d, "thread_part", 0, *rest))
    check("banded where the thread is", inside > 3 * max(outside, 0.5), (inside, outside))
    check("plain past its end", outside < 1.0, outside)

    # A hidden body takes its thread with it.
    cc.app.hide(d.bodies[0]["id"])
    cc.app.wait(200)
    hidden = ripple(along_the_rod(d, "thread_hidden", 0, lo + 0.5, hi - 0.5))
    check("hidden, nothing's left of it", hidden < 1.0, hidden)
    cc.app.show(d.bodies[0]["id"])
    cc.app.wait(200)

    # An analysis paints the model: the thread stands aside.
    d.opacity(d.bodies[0]["id"], 0.4)
    cc.app.wait(200)
    faint = ripple(along_the_rod(d, "thread_faint", 0, lo + 0.5, hi - 0.5))
    check("see-through, it isn't drawn opaque over the body", faint < inside, (faint, inside))
    d.opacity(d.bodies[0]["id"], 1.0)
    cc.app.wait(200)

    # Moved in an assembly: it goes with the occurrence.
    a = cc.Design("assy")
    q = a.component("Stud", transform=(40, 0, 0))
    k = a.sketch("c", "XY")
    k.circle((0, 0), d="8 mm")
    a.extrude("rod", k, "20 mm")
    a.thread("T", a.faces().type("cylinder"))
    a.activate()
    cc.app.view("front", zoom=1.0)
    cc.app.wait(400)
    moved = ripple(along_the_rod(a, "thread_moved", 40, 1, 19))
    check("on a moved occurrence, where it's shown", moved > 3 * max(plain, 0.5), moved)
    a.move_occurrence(q, x=60)
    cc.app.wait(300)
    cc.app.view("front", zoom=1.0)
    cc.app.wait(300)
    again = ripple(along_the_rod(a, "thread_moved2", 60, 1, 19))
    check("and it follows when moved", again > 3 * max(plain, 0.5), again)

    # Modelled, through the dialog.
    m = cc.Design("modelled")
    k = m.sketch("c", "XY")
    k.circle((0, 0), d="8 mm")
    m.extrude("rod", k, "20 mm")
    before = m.volume()
    cc.app.view("front", zoom=1.0)
    cc.app.wait(300)
    cc.app.command("thread")
    cc.app.wait(150)
    x, y = cc.app.project((0, -4, 10))
    cc.app.mouse("move", x, y)
    cc.app.wait(40)
    cc.app.mouse("click", x, y)
    cc.app.wait(400)
    cc.app.set_widget("command:modeled", True)
    cc.app.wait(1200)
    cc.app.key("Return")
    cc.app.wait(1500)
    check("modelled it cuts", m.volume() < before * 0.95, m.volume())
    check("with no errors", m.errors == {}, m.errors)
    check("and nothing's left to draw on top", m.info()["threads"] == [], m.info()["threads"])


try:
    main()
except Exception:
    traceback.print_exc()
    check("ran through", False, traceback.format_exc()[-500:])
ok = all(r[1] for r in results)
print("RESULT", json.dumps({"passed": sum(1 for r in results if r[1]), "total": len(results), "ok": ok}), flush=True)
cc.app.quit()

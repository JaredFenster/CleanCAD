# The extrude, pushed as hard as a person pushes it: on a heavy part, dragged fast and back, resting on the
# boundary between Join and Cut, flipped, mistyped, cancelled, undone and edited. It mustn't stall, flicker or
# leave anything behind. Run with
#   cleancad --no-recover --size 1400x900 --python tests/app/extrude_stress_ui.py
# Prints RESULT {..., "ok": ...}.
import json
import time
import traceback

import cleancad as cc

checks = {}


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def click(p):
    x, y = cc.app.project(p)
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)


def op():
    return cc.app.widget_text("command:operation")


def vol(d):
    return sum(b["volume"] for b in d.bodies)


def settle(ms=400):
    cc.app.wait(ms)


def heavy_plate():
    # A plate with a grid of holes: the booleans a drag would wait for are real work.
    d = cc.Design("heavy")
    s = d.sketch("b", "XY")
    s.rect((-60, -60), (60, 60))
    for i in range(-5, 6):
        for j in range(-5, 6):
            s.circle((i * 10, j * 10), d="5 mm")
    d.extrude("plate", s, "10 mm", profiles="auto")
    return d


class Arrow:
    """The extrude's arrow on screen, from a point it stands on (along +Z)."""

    def __init__(self, base, length):
        x0, y0 = cc.app.project((base[0], base[1], base[2] + length))
        x1, y1 = cc.app.project((base[0], base[1], base[2] + length + 5))
        n = ((x1 - x0) ** 2 + (y1 - y0) ** 2) ** 0.5
        self.ux, self.uy = (x1 - x0) / n, (y1 - y0) / n
        self.grab = (x0 + self.ux * 30, y0 + self.uy * 30)
        self.base = base

    def at(self, height):
        x, y = cc.app.project((self.base[0], self.base[1], self.base[2] + height))
        return x + self.ux * 30, y + self.uy * 30


def run():
    # ---- 1. A fast drag on a heavy part: every mouse move comes back at once.
    d = heavy_plate()
    check("the heavy part built", not d.errors and len(d.bodies) == 1, d.errors)
    cc.app.view("home")
    settle()
    cc.app.command("extrude")
    settle(50)
    click((5, 5, 10))  # the top face, between the holes
    cc.app.set_widget("command:value_box", "10")
    settle()
    arrow = Arrow((0, 0, 10), 10)
    # (The face's own centre: the arrow stands on its centre of area, the middle of the plate.)
    cc.app.mouse("move", *arrow.grab)
    cc.app.mouse("press", *arrow.grab)
    worst, moves = 0.0, 0
    for pass_ in range(3):
        for i in list(range(0, 21)) + list(range(20, -1, -1)):
            target = arrow.at(-6 + i * 1.6)  # from into the plate to well above it
            t0 = time.perf_counter()
            cc.app.mouse("drag", *target)
            worst = max(worst, time.perf_counter() - t0)
            moves += 1
    print("TIMING heavy drag: %d moves, worst %.1f ms" % (moves, worst * 1000), flush=True)
    check("a drag never waits on the kernel", worst < 0.15, "%.0f ms" % (worst * 1000))
    cc.app.mouse("release", *arrow.at(-4))
    # How long the operation takes to catch up after a heavy drag: said, not hidden by a long wait.
    t0 = time.perf_counter()
    while op() != "Cut" and time.perf_counter() - t0 < 20:
        cc.app.wait(25)
    print("TIMING operation settled %.0f ms after the drag" % ((time.perf_counter() - t0) * 1000), flush=True)
    check("going in cuts", op() == "Cut", op())
    check("and it catches up quickly", time.perf_counter() - t0 < 3, "%.0f ms" % ((time.perf_counter() - t0) * 1000))
    v0 = vol(d)
    cc.app.key("Return")
    settle()
    check("commits what it showed", vol(d) < v0 and not d.errors, (v0, vol(d), d.errors))
    d.undo()
    settle()
    check("one undo takes it back", abs(vol(d) - v0) < 1e-6 and len(d.timeline()) == 2)

    # ---- 2. Resting on the boundary: Join and Cut mustn't flicker.
    d = cc.Design("boundary")
    s = d.sketch("b", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("blk", s, "10 mm")
    t = d.sketch("t", d.faces().normal("+Z").max("Z").first)
    t.rect((10, 10), (20, 20))
    cc.app.view("home")
    settle()
    cc.app.command("extrude")
    settle(50)
    click((15, 15, 10))
    settle()
    cc.app.set_widget("command:value_box", "5")
    settle()
    arrow = Arrow((15, 15, 10), 5)
    cc.app.mouse("move", *arrow.grab)
    cc.app.mouse("press", *arrow.grab)
    seen = []
    # Sitting on zero, the numbers wobbling either side of it by less than the tolerance.
    for i in range(40):
        cc.app.mouse("drag", *arrow.at(0.002 if i % 2 else -0.002))
        cc.app.wait(15)
        now = op()
        if not seen or seen[-1] != now:
            seen.append(now)
    cc.app.mouse("drag", *arrow.at(5))
    settle(600)
    print("OPS at the boundary:", seen, flush=True)
    check("no flicker at the boundary", len(seen) <= 3, seen)
    check("out of the body, it joins", op() == "Join", op())
    # Slowly through it, both ways: one change each way.
    seen = []
    for i in range(30):
        cc.app.mouse("drag", *arrow.at(5 - i * 0.5))
        settle(60)
        now = op()
        if not seen or seen[-1] != now:
            seen.append(now)
    check("down through the face: Join then Cut", seen == ["Join", "Cut"], seen)
    seen = []
    for i in range(30):
        cc.app.mouse("drag", *arrow.at(-9.5 + i * 0.5))
        settle(60)
        now = op()
        if not seen or seen[-1] != now:
            seen.append(now)
    check("and back up: Cut then Join", seen == ["Cut", "Join"], seen)
    cc.app.mouse("release", *arrow.at(5))
    settle()
    check("the arrow lets go", cc.app.visible_widget("command:value_box"))

    # ---- 3. Mistyping: nothing is lost, the box stays in the view, and the last good one comes back.
    box = "command:value_box"
    for bad in ["5-", "-", "abc", "1/0", "(", "5 +", "1e9999", "--", "5 5"]:
        cc.app.set_widget(box, bad)
        settle(120)
        check("typed %r: still open, nothing committed" % bad, cc.app.visible_widget(box) and len(d.timeline()) == 3, cc.app.widget_text(box))
        rx, ry, rw, rh = cc.app.widget_rect(box)
        check("typed %r: the box is in the view" % bad, rx >= 0 and ry >= 0, (rx, ry))
    cc.app.set_widget(box, "6")
    settle()
    check("a good value after them works", cc.app.widget_text(box) == "6" and op() == "Join", (cc.app.widget_text(box), op()))

    # Huge and tiny: the box stays in reach.
    for v in ["100000", "-100000", "0.0001", "0"]:
        cc.app.set_widget(box, v)
        settle(200)
        rx, ry, rw, rh = cc.app.widget_rect(box)
        check("value %s: the box is in the view" % v, rx >= 0 and ry >= 0 and rx + rw < 1500 and ry + rh < 1000, (rx, ry))
    cc.app.set_widget(box, "6")
    settle()

    # ---- 4. Flipping, by the dialog: Cut when it's now going in, back when it isn't.
    flip = "command:flip"
    cc.app.set_widget(flip, True)
    settle(500)
    check("flipped into the part, it cuts", op() == "Cut", op())
    cc.app.set_widget(flip, False)
    settle(500)
    check("flipped back, it joins", op() == "Join", op())

    # ---- 5. Chosen by hand: kept whatever the drag does.
    cc.app.set_widget("command:operation", "New Body")
    settle(200)
    cc.app.set_widget(box, "-4")
    settle(500)
    check("an operation chosen by hand stays", op() == "New Body", op())

    # ---- 6. Cancel leaves the model exactly as it was.
    before = (vol(d), len(d.timeline()), d.info()["timeline"] if "timeline" in d.info() else None)
    cc.app.key("Escape")
    settle()
    check("Escape leaves nothing", (vol(d), len(d.timeline())) == before[:2], before[:2])
    check("Escape closes it", not cc.app.visible_widget(box))

    # ---- 7. Round and round: open, drag, OK, undo, many times, never drifting.
    d = cc.Design("rounds")
    s = d.sketch("b", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("blk", s, "10 mm")
    cc.app.view("home")
    settle()
    v0 = vol(d)
    good = True
    for k in range(8):
        cc.app.command("extrude")
        settle(30)
        click((20, 15, 10))
        cc.app.set_widget(box, str(2 + k))
        settle(150)
        cc.app.key("Return")
        settle(100)
        good = good and abs(vol(d) - (v0 + 40 * 30 * (2 + k))) < 1
        d.undo()
        settle(60)
        good = good and abs(vol(d) - v0) < 1
    check("eight rounds of extrude and undo, exactly", good)
    check("and the timeline is back to where it was", len(d.timeline()) == 2)

    # ---- 8. Editing from the timeline, into a cut and back; a feature after it follows.
    d = cc.Design("edits")
    s = d.sketch("b", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("blk", s, "10 mm")
    t = d.sketch("t", d.faces().normal("+Z").max("Z").first)
    t.rect((10, 10), (20, 20))
    d.extrude("boss", t, "5 mm")
    d.fillet("F", d.edges().parallel("Z").max("X"), "1 mm")
    cc.app.view("home")
    settle()
    cc.app.mouse("double", 20 + 30 * 3, 18, widget="timeline")
    settle(300)
    check("opens with its value", cc.app.widget_text(box).startswith("5"), cc.app.widget_text(box))
    cc.app.set_widget(box, "8")
    settle(300)
    cc.app.key("Return")
    settle(300)
    check("edited: the boss is taller and the fillet survived", abs(vol(d) - (40 * 30 * 10 + 800)) < 40 and not d.errors, (vol(d), d.errors))

    # ---- 9. Up To Next on something far off: its arrow's box stays reachable and it commits.
    d = cc.Design("far")
    s = d.sketch("b", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("blk", s, "10 mm")
    top = d.plane("high", base="XY", offset="4000 mm")
    h = d.sketch("h", "high")
    h.rect((0, 0), (40, 30))
    d.extrude("far", h, "10 mm", op="new")
    t = d.sketch("t", d.faces("Body1").normal("+Z").max("Z").first)
    t.rect((10, 10), (20, 20))
    cc.app.view("home")
    settle()
    cc.app.command("extrude")
    settle(50)
    click((15, 15, 10))
    settle(100)
    cc.app.set_widget("command:extent_type", "Up To Next")
    settle(800)
    check("the dialog stays with it, with no error", cc.app.visible_widget("command:extent_type") and not d.errors, d.errors)
    cc.app.key("Return")
    settle(800)
    check("committed", d.timeline()[-1][2] in ("ok", "warning"), d.timeline()[-1])


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()

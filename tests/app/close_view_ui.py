'CleanCAD regression coverage.'
import json, math, os, shutil, tempfile, traceback

import cleancad as cc

checks = []
failed = []
D = tempfile.mkdtemp(prefix="ccclose")


os.environ["CLEANCAD_TEST_BATCH_BUDGET"] = str(64 * 1024)


def check(name, ok, detail=""):
    checks.append(name)
    print("CHECK", name, "ok" if ok else "FAILED", ascii(detail) if not ok else "", flush=True)
    if not ok:
        failed.append({"check": name, "detail": str(detail)[:600]})


def stats():
    return cc.app.ui_state().get("frame_stats", {})


def drawn(limit=30):
    """A frame drawn with everything streamed in."""
    for _ in range(limit * 10):
        cc.app.screenshot(os.path.join(D, "frame.png"))
        if stats().get("streaming", 1) == 0:
            break
        cc.app.wait(100)
    return stats()


def eye():
    c = cc.app.ui_state()["camera"]
    y, p = math.radians(c["yaw"]), math.radians(c["pitch"])
    to_eye = (math.cos(p) * math.cos(y), math.cos(p) * math.sin(y), math.sin(p))
    return [t + e * c["distance"] for t, e in zip(c["target"], to_eye)], c["distance"]


def pixels(path, n=24, m=16):
    w, h = cc.app.view_size()
    return [cc.app.image_pixel(path, (i + 0.5) / n, (j + 0.5) / m) for i in range(n) for j in range(m)]


def differ(a, b):
    return sum(1 for p, q in zip(a, b) if max(abs(p[k] - q[k]) for k in range(3)) > 40)


def navigate(label, x, y, uploads):
    """Pan (Ctrl + middle) then orbit (middle) from (x, y), every step's frame read: nothing sent to the GPU again, nothing
    waiting to be (bodies not drawn), every body there drawn (as many as once it has settled at the same camera), the draw
    calls flat and the frame's recording bounded."""
    rows = []
    for mods, (dx, dy), what in (("ctrl", (8, 3), "pan"), ("", (7, 3), "orbit"), ("", (-6, -4), "orbit back")):
        name = "%s %s" % (label, what)
        cc.app.mouse("move", x, y)
        cc.app.mouse("press", x, y, button="middle", modifiers=mods)
        for k in range(1, 16):
            cc.app.mouse("drag", x + dx * k, y + dy * k, button="middle", modifiers=mods)
            st = stats()
            rows.append({key: st.get(key) for key in ("draw_calls", "objects", "streaming", "batch_uploads", "own_draws",
                                                      "cpu_ms", "triangles")})
        cc.app.mouse("release", x + dx * 15, y + dy * 15, button="middle", modifiers=mods)
        mid = pixels(cc.app.screenshot(os.path.join(D, "mid.png")))
        last = stats()   # (the frame just drawn there, before anything has had time to settle)
        rows.append({key: last.get(key) for key in rows[-1]})
        cc.app.wait(1500)
        settled_stats = drawn()
        settled = pixels(cc.app.screenshot(os.path.join(D, "settled.png")))
        check("%s: the frame mid-way is the settled one" % name, differ(mid, settled) <= 4, differ(mid, settled))
        check("%s: every body there drawn mid-way" % name, last["objects"] == settled_stats.get("objects"),
              (last, settled_stats))
    check("%s: nothing waiting to be sent, in any frame" % label, all(r["streaming"] == 0 for r in rows)
          and stats().get("streaming_frames") == streamed, (streamed, stats().get("streaming_frames"), rows))
    check("%s: no batch sent again" % label,
          all(r["batch_uploads"] == uploads for r in rows) and stats().get("batch_uploads") == uploads,
          (uploads, [r["batch_uploads"] for r in rows]))
    calls = [r["draw_calls"] for r in rows]
    check("%s: the draw calls stay flat" % label, max(calls) <= min(calls) + 2 * max(r["own_draws"] for r in rows) + 8, calls)
    check("%s: each frame's recording bounded" % label, max(r["cpu_ms"] for r in rows) < 250, [r["cpu_ms"] for r in rows])
    print("ROWS", label, json.dumps(rows[::5]), flush=True)


try:
    # A part of 72 pegs (9 x 8), round so a close-up meshes them finer, placed twice: two batches.
    p = cc.Design("pegs", show=False)
    s = p.sketch("s", "XY")
    s.circle((0, 0), d="6 mm")
    p.extrude("Peg", s, 8)
    p.rectangular_pattern("Grid", "X", 9, "10 mm", direction2="Y", count2=8, spacing2="10 mm", bodies=[p.bodies[0]["id"]])
    _ = p.bodies
    p.save(D + "/pegs.ccd")
    a = cc.Design("rack", kind="assembly")
    a.insert_design(D + "/pegs.ccd", grounded=True)
    a.insert_design(D + "/pegs.ccd", transform=(0, 100, 0), grounded=True)
    _ = a.bodies
    cc.app.hide("origin")
    was = cc.app.projection()
    cc.app.projection("perspective")   # (where the eye can come close to, and through, what it looks at)
    cc.app.view("iso")
    cc.app.fit()
    st0 = drawn()
    check("batched: two batches, every body in them", st0.get("batches") == 2 and st0.get("batched_objects") == 144, st0)
    uploads = st0.get("batch_uploads")
    streamed = st0.get("streaming_frames")   # (frames with bodies undrawn so far: opening, 64 KB a frame; none from here on)

    # The top of a peg near the middle of the first placement, under the cursor.
    W, H = cc.app.view_size()
    top = (40, 30, 8)
    x, y = cc.app.project(top)
    hit = cc.app.pick(x, y)
    check("a peg's top under the cursor", hit and abs(hit["point"][2] - 8) < 0.05, hit)

    # Zoomed in at it, notch by notch: towards that top, never through it.
    dists, tops = [], []
    for i in range(40):
        cc.app.mouse("wheel", x, y)
        e, dist = eye()
        h = cc.app.pick(x, y)
        dists.append(dist)
        tops.append(h["point"][2] if h else None)
        if h is None or abs(h["point"][2] - 8) > 0.05 or e[2] <= 8:
            break
    check("zoom: the peg's top stays under the cursor, the eye above it", all(t is not None and abs(t - 8) < 0.05 for t in tops)
          and len(tops) == 40 and eye()[0][2] > 8, (tops[-3:], eye()))
    check("zoom: right up to it (under a millimetre away)", dists[-1] < 1.0 and all(b < a for a, b in zip(dists, dists[1:])), dists[-5:])
    # Back out a little: a close-up a few millimetres off, several pegs in view.
    for _ in range(14):
        cc.app.mouse("wheel", x, y, delta=-120)
    # The finer meshes come in: every frame meanwhile has every body in view drawn (the same shape placed twice is refined
    # for both placements at once: main's batching sent both batches again, the second's 72 bodies undrawn a frame).
    landing = []
    for _ in range(30):
        cc.app.screenshot(os.path.join(D, "landing.png"))
        st = stats()
        landing.append((st.get("streaming"), st.get("objects"), st.get("batch_uploads")))
        cc.app.wait(50)
    cc.app.wait(1000)
    st1 = drawn()
    check("close: every frame while the finer meshes land has every body drawn",
          all(s == 0 and o == st1.get("objects") for s, o, _ in landing) and st1.get("streaming_frames") == streamed,
          (streamed, st1.get("streaming_frames"), landing))
    shot = cc.app.screenshot(os.path.join(D, "close.png"))
    px = cc.app.image_pixel(shot, x / W, y / H)
    bg = cc.app.image_pixel(shot, 0.5 / W, 0.5 / H)
    check("close: the peg drawn under the cursor (not cut by the near plane)", max(abs(px[k] - bg[k]) for k in range(3)) > 20, (px, bg))
    check("close: the finer meshes drawn on their own, the batches kept",
          st1.get("own_draws", 0) >= 1 and st1.get("batches", 0) >= 1 and st1.get("batch_uploads") == uploads, (st0, st1))
    check("close: nothing waiting to be sent", st1.get("streaming") == 0, st1)

    navigate("perspective", x, y, uploads)

    # Orthographic (the default camera): zoomed in close at the same top. Its depth doesn't thin out what's seen, so every
    # body in the column under the view asks for a finer mesh: the batches must hold through that too, and the finer meshes
    # stay within their budget (ViewWindow::requestRefinements: a body's 1.5 M triangles, all of them 12 M).
    cc.app.projection("orthographic")
    cc.app.view("iso")
    cc.app.fit()
    drawn()
    x, y = cc.app.project(top)
    for _ in range(26):
        cc.app.mouse("wheel", x, y)
    cc.app.wait(1500)
    st2 = drawn()
    check("ortho close: nothing waiting, no batch sent again", st2.get("streaming") == 0 and st2.get("batch_uploads") == uploads, st2)
    check("ortho close: the finer meshes within their budget", st2.get("triangles", 0) < 14e6, st2)
    navigate("orthographic", x, y, uploads)
    cc.app.projection(was)
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
    traceback.print_exc()
shutil.rmtree(D, ignore_errors=True)
print("RESULT", json.dumps({"checks": len(checks), "failed": failed, "ok": not failed}))
cc.app.quit()

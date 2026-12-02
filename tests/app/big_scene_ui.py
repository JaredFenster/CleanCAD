"""A big scene drawn in batches (render ViewWindow's batches: an occurrence's bodies, a buffer for their faces, one for their edges,
their silhouettes one draw), opened from its file with its meshes in one pack, and a design no window shows never meshed for display.
Picking, hover, highlights, hide / show, a body's colour and a body selected as a body keep working on batched bodies.
cleancad --no-recover --size 1400x900 --python <this>
"""
import glob, json, os, shutil, tempfile, time, traceback

import cleancad as cc

checks = []
failed = []
D = tempfile.mkdtemp(prefix="ccbigscene")


def check(name, ok, detail=""):
    checks.append(name)
    print("CHECK", name, "ok" if ok else "FAILED", ascii(detail) if not ok else "", flush=True)
    if not ok:
        failed.append({"check": name, "detail": str(detail)[:400]})


def stats():
    return cc.app.ui_state().get("frame_stats", {})


def drawn(limit=30):
    """A frame drawn with everything streamed in."""
    t0 = time.time()
    while time.time() - t0 < limit:
        cc.app.screenshot(os.path.join(D, "frame.png"))
        if stats().get("streaming", 1) == 0:
            break
    return stats()


def meshed():
    return cc._native.meshes_made_ever()


try:
    # A part of 72 bodies (a peg patterned 9 x 8), placed twice in an assembly: 144 bodies, two placements.
    p = cc.Design("pegs", show=False)
    s = p.sketch("s", "XY")
    s.circle((0, 0), d="6 mm")
    p.extrude("Peg", s, 8)
    p.rectangular_pattern("Grid", "X", 9, "10 mm", direction2="Y", count2=8, spacing2="10 mm", bodies=[p.bodies[0]["id"]])
    _ = p.bodies
    check("the part has 72 bodies", len(p.bodies) == 72, len(p.bodies))
    p.save(D + "/pegs.ccd")
    a = cc.Design("rack", kind="assembly")
    q1 = a.insert_design(D + "/pegs.ccd", grounded=True)
    q2 = a.insert_design(D + "/pegs.ccd", transform=(0, 100, 0), grounded=True)
    _ = a.bodies
    cc.app.view("iso")
    cc.app.fit()
    st = drawn()
    check("batched: two batches, one a placement", st.get("batches") == 2, st)
    check("batched: every body drawn", st.get("objects") == 144 and st.get("batched_objects") == 144, st)
    check("batched: a few draws, not three a body", 0 < st.get("draw_calls", 0) < 20, st)

    # Picking and hover on a batched body: the scene's, as ever.
    body = [b for b in a.bodies][5]
    box = body["bbox"]
    centre = [(box[0][k] + box[1][k]) / 2 for k in range(3)]
    top = (centre[0], centre[1], box[1][2])
    xy = None
    for b in a.bodies:   # (a peg of the first placement whose top centre is in view)
        bb = b["bbox"]
        pt = ((bb[0][0] + bb[1][0]) / 2, (bb[0][1] + bb[1][1]) / 2, bb[1][2])
        xy = cc.app.project(pt)
        if xy:
            hit = cc.app.pick(*xy)
            if hit:
                break
    check("pick: a batched body under the cursor", hit and hit.get("kind") in ("face", "edge", "vertex", "body"), hit)
    cc.app.mouse("move", xy[0], xy[1])
    cc.app.wait(50)
    hov = cc.app.hover()
    check("hover: shown", hov.get("model") is not None, hov)
    cc.app.mouse("click", xy[0], xy[1])
    cc.app.wait(50)
    sel = cc.app.selection()
    check("click: selected", len(sel) == 1, sel)
    st_sel = drawn()
    check("click: its highlight drawn over the batch", st_sel.get("draw_calls", 0) > st.get("draw_calls", 0) and st_sel.get("batches") == 2, (st, st_sel))
    cc.app.select([])

    # A body selected as a body: its batch still drawn whole, the body's index range a second time in the selection's tint
    # (ViewWindow's partial batches; it had broken the batch up, every member drawn by itself).
    picked = sel[0]
    whole = {"kind": "body", "body": picked["body"]}
    if picked.get("occurrence"):
        whole["occurrence"] = picked["occurrence"]
    cc.app.mouse("move", 3, 3)   # (not hovered: a hovered one is drawn by itself)
    cc.app.wait(50)
    cc.app.select([whole])
    st_body = drawn()
    check("body selected: its batch still whole, the body tinted in it", st_body.get("batches") == 2 and st_body.get("objects") == 144
          and st_body.get("batched_objects") == 144 and st_body.get("draw_calls", 0) > st.get("draw_calls", 0), (st, st_body))
    cc.app.select([])

    # Hidden: out of the picture, the rest batched again.
    key = "body:" + picked["body"] + ("@" + picked["occurrence"] if picked.get("occurrence") else "")
    cc.app.hide(key)
    st_hide = drawn()
    check("hidden: one fewer drawn", st_hide.get("objects") == 143, st_hide)
    cc.app.show(key)
    st_show = drawn()
    check("shown again: all batched", st_show.get("objects") == 144 and st_show.get("batched_objects") == 144, st_show)

    # A colour: in the batch's vertices.
    bodies = a.bodies
    target = next(b for b in bodies if b["id"].split("@")[0] == picked["body"])
    a.appearance(target["id"], "#d02020")
    _ = a.bodies
    st_col = drawn()
    shot = cc.app.screenshot(os.path.join(D, "colour.png"))
    w, h = cc.app.view_size()
    px = cc.app.image_pixel(shot, xy[0] / w, xy[1] / h)
    reds = [b for b in a.bodies if (b.get("color") or "").lower() == "#d02020"]
    check("colour: the body's new colour drawn", px[0] > 150 and px[1] < 110 and px[2] < 110, (px, len(reds)))
    check("colour: still batched", st_col.get("batches") == 2, st_col)

    # Saved, opened from its file twice: the second time its meshes come from one pack, nothing meshed body by body.
    a.save(D + "/rack.cca")
    cc.app.close(a, answer="discard")
    m0 = meshed()
    b1 = cc.open(D + "/rack.cca")
    _ = b1.bodies
    drawn()
    m1 = meshed()
    packs = []
    t0 = time.time()
    while not packs and time.time() - t0 < 20:
        cache = os.environ.get("CLEANCAD_MESH_CACHE_DIR") or os.path.join(os.environ.get("CLEANCAD_STATE_DIR", ""), "cache", "meshes")
        packs = glob.glob(os.path.join(cache, "*.pack"))
        cc.app.wait(100)
    check("opened: its meshes gathered body by body, a pack written", m1 - m0 > 0 and packs, (m1 - m0, packs))
    cc.app.close(b1, answer="discard")
    b2 = cc.open(D + "/rack.cca")
    _ = b2.bodies
    st2 = drawn()
    check("opened again: from the pack, nothing meshed", meshed() == m1, meshed() - m1)
    check("opened again: drawn whole", st2.get("objects") == 144, st2)
    cc.app.close(b2, answer="discard")

    # A design no window shows: nothing meshed for display.
    m2 = meshed()
    h = cc.open(D + "/rack.cca", show=False)
    h.info()
    _ = h.bodies
    check("headless: nothing meshed", meshed() == m2, meshed() - m2)
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
    traceback.print_exc()
shutil.rmtree(D, ignore_errors=True)
print("RESULT", json.dumps({"checks": len(checks), "failed": failed, "ok": not failed}))
cc.app.quit()

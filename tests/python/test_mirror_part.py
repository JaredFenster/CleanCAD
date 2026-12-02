"""Mirrored parts (SolidWorks' Mirror Part, Fusion's assembly Mirror): d.derive(path, mirror=...), d.insert_design(path,
mirror=...) and d.mirror_component(occurrence, plane). The source's bodies are kept as they are and mirrored when built
(features/BaseFeature.cpp), so an Update follows the source, the solid stays right side out, faces keep their names and what's
built on them (a fillet, a joint) holds through it."""

import math
import os

import pytest

import cleancad as cc


def touch_later(path):
    st = os.stat(path)
    os.utime(path, (st.st_atime, st.st_mtime + 2))


def bracket(path, w=60):
    """An L-shaped plate off to +x with a hole near one end: anything but symmetric."""
    d = cc.Design("bracket", show=False)
    d.param("w", "%g mm" % w)
    s = d.sketch("sk", "XY")
    s.polyline((0, 0), ("w", 0), ("w", 15), (20, 15), (20, 40), (0, 40), closed=True)
    s.circle((8, 30), d=5)
    d.extrude("Plate", s, 6)
    assert not d.errors, d.errors
    d.bodies   # (built before it's saved: the file keeps what it built)
    d.save(str(path))
    return d


def edit_source(path, **params):
    d = cc.open(str(path), show=False)
    d.set(**params)
    d.bodies
    d.save(str(path))
    touch_later(path)


def mirrored_box(bb, plane="YZ"):
    (x0, y0, z0), (x1, y1, z1) = bb
    if plane == "YZ":
        return [[-x1, y0, z0], [-x0, y1, z1]]
    if plane == "XZ":
        return [[x0, -y1, z0], [x1, -y0, z1]]
    return [[x0, y0, -z1], [x1, y1, -z0]]


def close_box(a, b, tol=1e-6):
    return all(abs(a[i][j] - b[i][j]) <= tol for i in range(2) for j in range(3))


@pytest.mark.parametrize("plane", ["YZ", "XZ", "XY"])
def test_derived_mirror_is_the_mirror_image(tmp_path, plane):
    src = bracket(tmp_path / "bracket.ccd")
    s_body = src.bodies[0]
    d = cc.Design("d", show=False)
    r = d.derive(tmp_path / "bracket.ccd", mirror=plane)
    assert not d.errors, d.errors
    b = d.bodies[0]
    # The same volume, right side out (measured exactly: an inside-out solid integrates negative), the box mirrored.
    assert d.measure(b["id"])["volume"] == pytest.approx(src.measure(s_body["id"])["volume"], rel=1e-9)
    assert d.measure(b["id"])["volume"] > 0
    assert close_box(b["bbox"], mirrored_box(s_body["bbox"], plane))
    # The hole is where the mirror puts it: material beside it, none in it.
    hole = {"YZ": (-8, 30, 3), "XZ": (8, -30, 3), "XY": (8, 30, -3)}[plane]
    side = {"YZ": (-40, 7, 3), "XZ": (40, -7, 3), "XY": (40, 7, -3)}[plane]
    assert not d.inside(b["id"], hole) and d.inside(b["id"], side)
    # Outward normals: a point just off a face along its normal is outside.
    top = d.faces(b["id"]).normal({"XY": "-Z"}.get(plane, "+Z")).first
    c = top.c
    n = {"XY": (0, 0, -1)}.get(plane, (0, 0, 1))
    assert not d.inside(b["id"], (c[0] + n[0] * 0.01, c[1] + n[1] * 0.01, c[2] + n[2] * 0.01))
    # Its faces carry the source's names, under the derive's id.
    fid = r["feature"]
    names = [f["names"][0] for f in d.topology(b["id"])["faces"]]
    src_names = sorted(f["names"][0] for f in src.topology(s_body["id"])["faces"])
    assert sorted(n.split("/", 1)[1] for n in names) == src_names and all(n.startswith(fid + "/") for n in names)


def test_mirror_follows_the_source_and_what_is_built_on_it_holds(tmp_path):
    path = tmp_path / "bracket.ccd"
    bracket(path)
    d = cc.Design("d", show=False)
    d.derive(path, mirror="YZ")
    b = d.bodies[0]["id"]
    # A fillet on the mirrored plate's outer vertical edge at the far end (-w, 0), and a hole through its top face.
    edge = d.edges(b).parallel("Z").min("X").min("Y").first
    d.fillet("F", [edge], 3)
    top = d.faces(b).normal("+Z").max("Z").first
    s = d.sketch("holes", top)
    s.point(s.to_sketch((-40, 7, 6)))
    d.hole("H", s, diameter=4, extent="all")
    assert not d.errors, d.errors
    v_before = d.bodies[0]["volume"]
    assert d.references[0]["state"] == "current"
    edit_source(path, w="80 mm")
    assert d.references[0]["state"] == "out_of_date"
    d.update_references()
    assert not d.errors, d.errors
    bb = d.bodies[0]["bbox"]
    assert bb[0][0] == pytest.approx(-80, abs=1e-6) and bb[1][0] == pytest.approx(0, abs=1e-6)
    # Mirrored still, and the fillet and hole found their faces by name.
    assert d.bodies[0]["volume"] == pytest.approx(v_before + 20 * 15 * 6, rel=1e-6)
    for f in ("F", "H"):
        assert all(r.get("how") == "name" for r in d.refs(f)), (f, d.refs(f))
    assert d.edges(d.bodies[0]["id"]).type("circle").radius(3).first is not None   # (the fillet's round edge moved out with it)


def test_insert_mirrored_in_an_assembly_with_a_joint(tmp_path):
    path = tmp_path / "bracket.ccd"
    bracket(path)
    a = cc.Design("asm", kind="assembly", show=False)
    left = a.insert_design(path, grounded=True)
    right = a.insert_design(path, mirror="YZ", transform=(-10, 0, 0))
    assert right.component != left.component
    assert [c["name"] for c in a.components if c["id"] == right.component] == ["bracket (Mirror)"]
    bodies = {b["owner"]: b for b in a.bodies}
    vl, vr = bodies[left.component], bodies[right.component]
    assert a.measure(vr["id"])["volume"] == pytest.approx(a.measure(vl["id"])["volume"], rel=1e-9)
    # Placed again: one more occurrence of the mirrored component, not of the plain one.
    again = a.insert_design(path, mirror="YZ", transform=(-200, 0, 0))
    assert again.component == right.component
    plain = a.insert_design(path, transform=(200, 0, 0))
    assert plain.component == left.component
    # A revolute joint on the mirrored part's hole, to the ground.
    hole = a.faces(vr["id"], occurrence=right).type("cylinder").first
    a.joint("J", "revolute", a=a.origin(point=(-18, 30, 0)), b=hole)
    assert not a.errors, a.errors
    edit_source(path, w="75 mm")
    a.update_references()
    assert not a.errors, a.errors
    assert all(r.get("how") == "name" for r in a.refs("J")), a.refs("J")
    bodies = {b["owner"]: b for b in a.bodies}
    assert a.measure(bodies[right.component]["id"])["volume"] == pytest.approx(a.measure(bodies[left.component]["id"])["volume"], rel=1e-9)
    # Still a mirror image: its bounding box in its own coordinates is the plain one's, mirrored.
    assert close_box(bodies[right.component]["bbox"], mirrored_box(bodies[left.component]["bbox"]))


def test_mirror_component_across_an_assembly_plane(tmp_path):
    path = tmp_path / "bracket.ccd"
    bracket(path)
    a = cc.Design("asm", kind="assembly", show=False)
    q = a.insert_design(path, transform={"x": 30, "y": 5, "rz": 20})
    m = a.mirror_component(q, plane={"plane": "XZ", "offset": -10})
    # World points of the original, mirrored across y = -10, are points of the mirror (and its hole the original's).
    import math
    c, s = math.cos(math.radians(20)), math.sin(math.radians(20))
    to_world = lambda p: (30 + c * p[0] - s * p[1], 5 + s * p[0] + c * p[1], p[2])
    mirror = lambda p: (p[0], -20 - p[1], p[2])
    bm = [b for b in a.bodies if b["owner"] == m.component][0]["id"] + "@" + m
    bq = [b for b in a.bodies if b["owner"] == q.component][0]["id"] + "@" + q
    for p in [(40, 7, 3), (10, 35, 3), (55, 10, 1)]:
        assert a.inside(bq, to_world(p)) and a.inside(bm, mirror(to_world(p))), p
    assert not a.inside(bm, mirror(to_world((8, 30, 3))))
    # Mirrored again: the plain part, one more occurrence of the first component.
    back = a.mirror_component(m, plane={"plane": "XZ", "offset": -10})
    assert back.component == q.component
    w = [o for o in a.occurrences if o["path"] == back][0]["transform"]
    w0 = [o for o in a.occurrences if o["path"] == q][0]["transform"]
    assert all(abs(x - y) < 1e-9 for x, y in zip(w, w0))


def test_flat_pattern_of_a_mirrored_sheet_part_is_mirrored(tmp_path):
    src = cc.Design("sheet", show=False)
    src.sheet_rule("Rule", thickness=2, bend_radius=3, k_factor=0.44)
    s = src.sketch("sk", "XY")
    s.polyline((0, 0), (90, 0), (90, 30), (40, 30), (40, 50), (0, 50), closed=True)
    src.flange("Base", s)
    src.flange("F", edges=src.edges("Body1").parallel("Y").max("Z").max("X").first, height=25)
    assert not src.errors, src.errors
    src.bodies
    path = tmp_path / "sheet.ccd"
    src.save(str(path))
    src.flat_pattern("Flat")
    flat = src.bodies[1]
    d = cc.Design("d", show=False)
    d.derive(path, mirror="YZ")
    d.flat_pattern("Flat", bodies=[d.bodies[0]["name"]])
    assert not d.errors, d.errors
    mflat = d.bodies[1]
    assert mflat["volume"] == pytest.approx(flat["volume"], rel=1e-6)
    assert close_box(mflat["bbox"], mirrored_box(flat["bbox"]), tol=1e-4)
    info = d.sheet_info(mflat["name"])
    assert info["pattern"] and len(info["bends"]) == 1


def test_insert_many_takes_mirror(tmp_path):
    path = tmp_path / "bracket.ccd"
    bracket(path)
    a = cc.Design("asm", kind="assembly", show=False)
    placed = a.insert_many([{"path": path}, {"path": path, "mirror": "YZ", "transform": (-10, 0, 0)},
                            {"path": path, "mirror": "YZ", "transform": (-100, 0, 0)}, {"path": path, "transform": (100, 0, 0)}])
    assert not a.errors, a.errors
    plain, mirrored = placed[0].component, placed[1].component
    assert mirrored != plain and placed[2].component == mirrored and placed[3].component == plain
    comps = {c["id"]: c["name"] for c in a.components}
    assert comps[mirrored] == "bracket (Mirror)"
    bodies = {b["owner"]: b for b in a.bodies}
    assert close_box(bodies[mirrored]["bbox"], mirrored_box(bodies[plain]["bbox"]))
    # One more of each later, from insert_design and insert_many alike: no new component.
    assert a.insert_design(path, mirror="YZ").component == mirrored
    assert a.insert_many([{"path": path, "mirror": "YZ"}])[0].component == mirrored
    with pytest.raises(Exception, match="flexible"):
        a.insert_many([{"path": path, "mirror": "YZ", "flexible": True}])


def _old_style_file(src, dst, break_names=False):
    """The file as a build from before the mirrored-normal fix wrote it: a reference on a flat face of a Mirror copy kept the
    face's normal reversed in its signature (faceSig read the left-handed plane's axis as its normal). break_names: its names
    no longer there either, so it's found by its signature alone."""
    import json
    import zipfile
    with zipfile.ZipFile(src) as zin:
        entries = {n: zin.read(n) for n in zin.namelist()}
    design = json.loads(entries["design.json"])
    flipped = 0
    for f in design["features"]:
        ref = f.get("data", {}).get("plane")
        if f["type"] == "sketch" and isinstance(ref, dict) and "face" in ref:
            sig = ref["face"]["sig"]
            sig["dir"] = [-v for v in sig["dir"]]
            sig.pop("n", None)   # (written before the marker)
            flipped += 1
            if break_names:
                ref["face"]["names"] = ["f99:gone"]
    assert flipped == 1
    entries["design.json"] = json.dumps(design).encode()
    # (its built state left out: opened, it's built, the reference resolved as an older file's would be)
    with zipfile.ZipFile(dst, "w") as zout:
        for n, data in entries.items():
            if n not in ("state.json", "state.bin", "built.json"):
                zout.writestr(n, data)


@pytest.mark.parametrize("break_names", [False, True])
def test_old_reference_on_a_mirror_copys_face_still_finds_it(tmp_path, break_names):
    d = cc.Design("m", show=False)
    d.param("h", "10 mm")
    s = d.sketch("sk", "XY")
    s.rect((10, 0), (50, 20))
    d.extrude("Box", s, "h")
    d.mirror("M", "YZ", bodies=["Body1"], op="new")
    copy = [b for b in d.bodies if b["createdBy"] == "M"][0]["id"]
    top = d.faces(copy).normal("+Z").first
    assert top.c[2] == pytest.approx(10)
    k = d.sketch("on_copy", top)
    k.circle(k.to_sketch((-30, 10, 10)), d=6)
    d.extrude("Cut", k, 3, op="cut", toward="-Z", bodies=[copy])
    assert not d.errors, d.errors
    v0 = d.measure(copy)["volume"]
    assert v0 == pytest.approx(40 * 20 * 10 - math.pi * 9 * 3, rel=1e-9)
    d.bodies
    src, old = tmp_path / "m.ccd", tmp_path / "old.ccd"
    d.save(str(src))
    _old_style_file(src, old, break_names)
    e = cc.open(str(old), show=False)
    e.set(h="12 mm")   # (everything built again from the box: the sketch's face found afresh)
    assert not [n for n, msgs in e.errors.items() if any("gone" in m for m in msgs)], e.errors
    copy = [b for b in e.bodies if b["createdBy"] == "M"][0]["id"]
    # The hole is still cut down from the top (now at z = 12), not up from the bottom.
    assert e.measure(copy)["volume"] == pytest.approx(40 * 20 * 12 - math.pi * 9 * 3, rel=1e-9)
    assert not e.inside(copy, (-30, 10, 11)) and e.inside(copy, (-30, 10, 1))
    assert e.refs("on_copy")[0]["how"] == ("geometry" if break_names else "name")

# Putting an assembly together from a script: each insert is a handful of ops, whatever the part holds. Inserting a part named
# and coloured its bodies an op each (a body.rename and an appearance.set, the latter waiting for a rebuild of the whole design

# Assem (5,150 bodies) 87 minutes. A second insert of the same file is one more occurrence, the file not read again.
import os
import shutil

import cleancad as cc


def many_bodies(tmp_path, n=24):
    """A part of n separate coloured, named bodies, saved."""
    p = cc.Design("Board", show=False)
    s = p.sketch("s", "XY")
    for i in range(n):
        s.rect((i * 10, 0), (i * 10 + 6, 6))
    p.extrude("E", s, 2)
    bodies = p.bodies
    assert len(bodies) == n, len(bodies)
    with p.transaction("looks"):
        for i, b in enumerate(bodies):
            p.appearance(b["id"], "#%02x8040" % (i * 8))
    path = str(tmp_path / "Board.ccd")
    p.save(path)
    return path, n


def test_inserting_a_part_of_many_coloured_bodies_is_three_ops(tmp_path):
    path, n = many_bodies(tmp_path)
    a = cc.Design("A", kind="assembly", show=False)
    g0 = a._doc.generation
    a.insert_design(path, transform=(0, 50, 0), name="Board:1", grounded=True)
    # component.create (grounded with it), feature.add (the bodies named and coloured in it), component.activate
    assert a._doc.generation - g0 <= 3, a._doc.generation - g0
    bodies = a.bodies
    assert len(bodies) == n
    colors = sorted(b.get("color") for b in bodies)
    assert colors == sorted("#%02x8040" % (i * 8) for i in range(n)), colors
    occ = [o for o in a.occurrences if o["name"] == "Board:1"][0]
    assert occ["grounded"]
    assert abs(occ["transform"][7] - 50) < 1e-9


def test_names_and_colours_come_from_the_file(tmp_path):
    p = cc.Design("Named", show=False)
    s = p.sketch("s", "XY")
    s.rect((0, 0), (10, 10))
    s.rect((20, 0), (30, 10))
    p.extrude("E", s, 3)
    b0, b1 = [b["id"] for b in p.bodies]
    p.rename_body(b0, "Left")
    p.appearance(b1, "#123456")
    path = str(tmp_path / "Named.ccd")
    _ = p.bodies
    p.save(path)
    a = cc.Design("A3", kind="assembly", show=False)
    a.insert_design(path)
    a.insert_design(path)   # (the second: an occurrence, its names and colours the same bodies')
    got = {b["name"]: b.get("color") for b in a.bodies}
    want = {b["name"]: b.get("color") for b in p.bodies}
    assert got == want, (got, want)


def test_a_second_insert_of_a_file_does_not_read_it_again(tmp_path):
    path, n = many_bodies(tmp_path, 3)
    a = cc.Design("A2", kind="assembly", show=False)
    first = a.insert_design(path, name="Board:1")
    # Gone from disk: the second insert must place the first's component again, not read (or build) the file.
    moved = str(tmp_path / "elsewhere.ccd")
    shutil.move(path, moved)
    try:
        g0 = a._doc.generation
        second = a.insert_design(path, transform=(100, 0, 0), name="Board:2", grounded=True)
        assert a._doc.generation - g0 == 1   # one occurrence.add
    finally:
        shutil.move(moved, path)
    assert second.component == first.component
    occ = {o["name"]: o for o in a.occurrences}
    assert occ["Board:2"]["grounded"] and abs(occ["Board:2"]["transform"][3] - 100) < 1e-9
    # Two placements of the one component's bodies.
    assert len([b for b in a.bodies]) == n


def test_an_import_of_many_coloured_bodies_is_one_op(tmp_path):
    path, n = many_bodies(tmp_path, 12)
    src = cc.open(path)
    step = str(tmp_path / "board.step")
    src.export(step)
    d = cc.Design("Imp", show=False)
    g0 = d._doc.generation
    r = d.import_file(step)
    assert d._doc.generation - g0 == 1, d._doc.generation - g0
    assert len(r["bodies"]) == n
    assert len({b.get("color") for b in d.bodies}) == n

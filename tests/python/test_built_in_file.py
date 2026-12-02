# A saved design keeps what it built ("built.json" beside design.json, when the save's rebuild was current): inserting it,
# deriving from it or updating a reference to it reads that instead of building the whole design again (minutes for a big

# built, or saved mid-rebuild, is built as before.
import os
import time
import zipfile

import cleancad as cc


def part(tmp_path, name="P", w=40):
    p = cc.Design(name, show=False)
    p.param("w", "%d mm" % w)
    s = p.sketch("s", "XY")
    s.rect((0, 0), ("w", 20))
    p.extrude("E", s, 10)
    t = p.sketch("t", "XY")
    t.circle((10, 10), r=3)
    assert not p.errors
    path = str(tmp_path / (name + ".ccd"))
    p.save(path)
    return p, path


def slow(ms):
    os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = str(ms)


def test_a_saved_part_keeps_its_bodies_and_inserting_it_builds_nothing(tmp_path):
    p, path = part(tmp_path)
    with zipfile.ZipFile(path) as z:
        assert "built.json" in z.namelist()
    a = cc.Design("A", kind="assembly", show=False)
    slow(3000)   # (were it built, each feature would take 3 s)
    try:
        t0 = time.perf_counter()
        a.insert_design(path)
        took = time.perf_counter() - t0
    finally:
        slow(0)
    assert took < 2.0, took
    assert abs(sum(b["volume"] for b in a.bodies) - 40 * 20 * 10) < 1e-6


def test_a_part_changed_since_it_was_built_is_built_again(tmp_path):
    p, path = part(tmp_path)
    a = cc.Design("A2", kind="assembly", show=False)
    a.insert_design(path)
    # Changed and saved before its rebuild came in: no built bodies kept, so the update builds it.
    p.set(w="60 mm")
    p._doc.save(path)   # (not d.save: that waits for the rebuild first)
    a.update_references()
    assert abs(sum(b["volume"] for b in a.bodies) - 60 * 20 * 10) < 1e-6


def test_derive_reads_the_kept_bodies_sketches_and_params(tmp_path):
    p, path = part(tmp_path, "Q", 30)
    d = cc.Design("D", show=False)
    slow(3000)
    try:
        t0 = time.perf_counter()
        d.derive(path, bodies=["Body1"], params=["w"], sketches=["t"])
        took = time.perf_counter() - t0
    finally:
        slow(0)
    assert took < 2.0, took
    assert abs(d.params["w"] - 30) < 1e-9
    assert abs(sum(b["volume"] for b in d.bodies) - 30 * 20 * 10) < 1e-6
    assert d.sketch_of("t") is not None
    assert cc.describe_design(path)["bodies"] == ["Body1"]

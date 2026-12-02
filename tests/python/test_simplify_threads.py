"""simplify= fills modelled threads: a run of narrow faces winding round one axis becomes a plain cylinder (a screw's at its
major diameter, a nut's at its minor), one valid solid, counted in "simplified"'s "removed": {"threads": n}."""
import math
import time

import cleancad as cc
import pytest

THREADS_ONLY = {"hidden": False, "fillet_max": 0, "face_area": 0, "threads": True}


def light(path, options=THREADS_ONLY):
    d = cc.Design("light", show=False)
    t0 = time.time()
    r = d.import_file(str(path), simplify=options)
    return d, r["simplified"], time.time() - t0


def test_a_modelled_bolt_thread_becomes_its_major_cylinder(tmp_path):
    d = cc.Design("bolt", show=False)
    d.cylinder("Shank", 6, 16)
    d.cylinder("Head", 10, 4, plane=d.plane("top", base="XY", offset=16), op="join")
    side = d.faces().type("cylinder").radius(3).first
    d.thread("T", [side], size="M6", length=10, modeled=True)
    assert not d.errors, d.errors
    faces_threaded = d.bodies[0]["faces"]
    assert faces_threaded > 6
    path = tmp_path / "bolt.step"
    d.export(str(path))
    e, s, secs = light(path)
    print("bolt: faces %d -> %d, %.2f s, %s" % (faces_threaded, e.bodies[0]["faces"], secs, s))
    assert s["removed"]["threads"] >= 3, s
    b = e.bodies[0]
    assert b["solids"] == 1
    assert b["faces"] <= 6, b   # head top, head side, head underside, shank side, shank end (+ a seam split)
    plain = math.pi * 3 ** 2 * 16 + math.pi * 5 ** 2 * 4
    # (A hair past the crests: 2% of the thread's depth.)
    assert e.measure(b["id"])["volume"] == pytest.approx(plain, rel=5e-3)
    assert s["faces_out"] < s["faces_in"]


def test_a_modelled_tapped_hole_becomes_its_minor_bore(tmp_path):
    d = cc.Design("nut", show=False)
    d.box("Block", 20, 20, 8)
    top = d.faces().normal("+Z").max("Z").first
    d.hole("H", face=top, at=[(0, 0, 8)], size="M6", tap="tapped", extent="all", modeled=True)
    assert not d.errors, d.errors
    faces_threaded = d.bodies[0]["faces"]
    path = tmp_path / "nut.step"
    d.export(str(path))
    e, s, secs = light(path)
    print("tapped hole: faces %d -> %d, %.2f s, %s" % (faces_threaded, e.bodies[0]["faces"], secs, s))
    assert s["removed"]["threads"] >= 3, s
    b = e.bodies[0]
    assert b["solids"] == 1 and b["faces"] <= 8, b
    # The tap drill's bore (M6: 5.0) through the block: the thread's crests, its minor diameter.
    assert e.measure(b["id"])["volume"] == pytest.approx(20 * 20 * 8 - math.pi * 2.5 ** 2 * 8, rel=2e-3)


def test_threads_off_leaves_them(tmp_path):
    d = cc.Design("bolt", show=False)
    d.cylinder("Shank", 6, 12)
    d.thread("T", [d.faces().type("cylinder").first], size="M6", modeled=True)
    path = tmp_path / "bolt.step"
    d.export(str(path))
    n = d.bodies[0]["faces"]
    e, s, _ = light(path, dict(THREADS_ONLY, threads=False))
    assert s["removed"]["threads"] == 0
    assert e.bodies[0]["faces"] == n


def test_a_plain_turned_part_is_left_alone(tmp_path):
    d = cc.Design("pin", show=False)
    d.cylinder("A", 6, 10)
    d.cylinder("B", 4, 5, plane=d.plane("top", base="XY", offset=10), op="join")
    path = tmp_path / "pin.step"
    d.export(str(path))
    e, s, _ = light(path)
    assert s["removed"]["threads"] == 0
    assert e.bodies[0]["volume"] == pytest.approx(d.bodies[0]["volume"], rel=1e-9)


def bolt_step(tmp_path):
    d = cc.Design("bolt", show=False)
    d.cylinder("Shank", 6, 16)
    d.cylinder("Head", 10, 4, plane=d.plane("top", base="XY", offset=16), op="join")
    d.thread("T", [d.faces().type("cylinder").radius(3).first], size="M6", length=10, modeled=True)
    path = tmp_path / "bolt.step"
    d.export(str(path))
    return path


def test_the_fill_leaves_no_slivers(tmp_path):
    # The run's ends snapped onto the flat faces square to its axis (the bolt's end): no face of no area left between.
    e, s, _ = light(bolt_step(tmp_path))
    areas = [e.measure(f)["area"] for f in e.faces(e.bodies[0]["id"])]
    assert min(areas) > 1e-3, areas


def test_thread_volume_max_refuses_a_runaway_fill(tmp_path):
    # Filling the bolt's grooves adds ~7 % of it: held to 1 %, refused (the thread kept); the default 15 % lets it.
    path = bolt_step(tmp_path)
    e, s, _ = light(path, dict(THREADS_ONLY, thread_volume_max=0.01))
    assert s["removed"]["threads"] == 0 and s["groups_failed"] >= 1, s
    e2, s2, _ = light(path, dict(THREADS_ONLY, max_volume_change=0.001))
    assert s2["removed"]["threads"] > 0, s2   # (max_volume_change doesn't hold threads)
    with pytest.raises(cc.OpError):
        light(path, dict(THREADS_ONLY, thread_volume_max=-1))

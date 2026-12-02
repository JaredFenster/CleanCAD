"""Real geometry, checkpoint, rollback and saved-state regressions for design-wide batching."""
import json
import os
import threading
import zipfile

import pytest

import cleancad as cc


def block():
    d = cc.Design("batch", show=False)
    d.box("Block", length=40, width=20, height=5)
    return d


def test_adds_once_with_lazy_summaries_and_one_undo():
    d = block()
    depth = d._doc.undo_depth
    before = d.build_stats()
    with d.batch("Ten pegs") as b:
        summaries = [d.cylinder("Peg%d" % i, diameter=2, height=3, center=(i * 4, 30, 0)) for i in range(10)]
        assert all(s.pending and s.id and isinstance(s, str) for s in summaries)
        assert d.build_stats() == before, "no regeneration while adding geometry-independent features"
    assert b.report["rebuilds"] == 1
    assert b.report["features_built"] == 10
    assert b.report["ops"] == 10 and not b.report["aborted"]
    assert b.report["features_ms"] > 0 and b.report["slow_features"]
    assert all(s.status == "ok" and not s.pending and not s.measured for s in summaries)
    assert len(d.bodies) == 11 and len(b.changes.added) == 10
    assert d._doc.undo_depth == depth + 1 and d._doc.undo_label == "Ten pegs"
    d.undo()
    assert len(d.bodies) == 1
    d.redo()
    assert len(d.bodies) == 11


def test_edits_skip_intermediate_rebuilds_and_report_net_volume():
    d = block()
    old_volume = d.volume()
    with d.batch() as b:
        for h in range(6, 16):
            result = d.edit("Block", height=h)
    assert result.status == "ok"
    assert d.volume() == pytest.approx(40 * 20 * 15)
    assert b.changes.volume == pytest.approx(d.volume() - old_volume)
    assert b.report["features_built"] == 1 and b.report["rebuilds"] == 1


def test_reading_a_summary_or_geometry_is_a_checkpoint():
    d = block()
    with d.batch() as b:
        first = d.edit("Block", height=8)
        assert first.status == "ok" and not first.pending
        assert d.volume() == pytest.approx(6400)
        d.edit("Block", height=10)
        edges = d.edges().parallel("Z")  # builds the 10 mm block before selecting its edges
        rounded = d.fillet("Round", edges, "1 mm")
    assert rounded.status == "ok" and d.volume() < 8000
    assert b.report["rebuilds"] == 3
    assert b.report["features_built"] == 3


def test_profiles_freeze_at_their_checkpoint():
    d = cc.Design("profiles", show=False)
    with d.batch() as b:
        s = d.sketch("S", "XY")
        with s.batch():
            s.rect((0, 0), (10, 10))
        d.extrude("E", s, 2)
        s.circle((20, 0), r=2)  # must not become another extruded profile
    assert not d.errors and len(d.bodies) == 1
    assert d.volume() == pytest.approx(200)
    assert b.report["rebuilds"] >= 2


def test_projection_and_raw_face_picks_use_the_current_model():
    d = block()
    with d.batch(strict=True):
        d.edit("Block", height=8)
        face = d.faces().normal("+Z").max("Z").first
        s = d.sketch("On top", face)
        s.project(d.bodies[0]["id"], face=face["topo"])
        d.extrude("Boss", s, 2, op="join")
    assert not d.errors
    assert d.volume() == pytest.approx(8000)


@pytest.mark.parametrize("native", [False, True])
def test_save_inside_batch_keeps_built_geometry(tmp_path, native):
    d = block()
    path = tmp_path / "part.ccd"
    with d.batch():
        d.edit("Block", height=12)
        if native:
            d._doc.save(str(path))
        else:
            d.save(path)
    with zipfile.ZipFile(path) as z:
        assert {"built.json", "state.json", "state.bin"} <= set(z.namelist())
    again = cc.open(path, show=False)
    assert again.info()["built"] == 0
    assert again.volume() == pytest.approx(9600)
    a = cc.Design("Assembly", kind="assembly", show=False)
    a.insert_many([path, path])
    assert len(a.bodies) == 1 and len(a.occurrences) == 2 and not a.errors


@pytest.mark.parametrize("strict", [False, True, "warnings"])
def test_python_exception_restores_document_and_releases_hold(strict):
    d = block()
    depth = d._doc.undo_depth
    with pytest.raises(RuntimeError, match="stop"):
        with d.batch(strict=strict) as b:
            pending = d.edit("Block", height=10)
            raise RuntimeError("stop")
    assert b.report["aborted"] and pending.status == "aborted"
    assert d.volume() == pytest.approx(4000) and d._doc.undo_depth == depth
    assert d.edit("Block", height=6).status == "ok"
    assert d.volume() == pytest.approx(4800)


def test_strict_failure_rolls_back_batch_and_new_downstream_errors():
    d = block()
    d.fillet("Round", d.edges().perpendicular("Z").max("Z"), "2 mm")
    was = d.volume()
    depth = d._doc.undo_depth
    with pytest.raises(cc.FeatureFailed, match="Round") as error:
        with d.batch(strict=True) as b:
            d.edit("Block", height=1)
    assert error.value.taken_back == "batch undone"
    assert b.report["aborted"] and not d.errors
    assert d.volume() == pytest.approx(was) and d._doc.undo_depth == depth


def test_explicit_strict_checkpoint_cannot_be_caught_and_committed():
    d = block()
    with pytest.raises(cc.OpError, match="earlier error"):
        with d.batch(strict=True) as b:
            bad = d.fillet("Bad", [], 1)
            with pytest.raises(cc.FeatureFailed):
                b.flush()
    assert "Bad" not in [t[0] for t in d.timeline()]
    assert not d.errors


def test_nested_batch_and_transaction_share_one_undo():
    d = block()
    depth = d._doc.undo_depth
    with d.transaction("Outer"):
        with d.batch() as b:
            d.edit("Block", height=8)
            with d.batch() as inner:
                assert inner is b
                d.edit("Block", width=30)
    assert b.report["rebuilds"] == 1 and d._doc.undo_depth == depth + 1
    assert d.volume() == pytest.approx(9600)
    d.undo()
    assert d.volume() == pytest.approx(4000)


def test_caught_nested_exception_still_aborts_outer_batch():
    d = block()
    with pytest.raises(cc.OpError, match="earlier error"):
        with d.batch():
            d.edit("Block", height=8)
            with pytest.raises(ValueError, match="bad input"):
                with d.batch():
                    raise ValueError("bad input")
    assert d.volume() == pytest.approx(4000)


def test_caught_parameter_transaction_failure_cannot_escape_a_batch():
    d = block()
    d.param("width", "40 mm")
    before = d._definition()
    depth = d._doc.undo_depth
    with pytest.raises(cc.OpError, match="aborted"):
        with d.batch() as batch:
            pending = d.edit("Block", height=9)
            try:
                d.set(width="missing_parameter")
            except cc.OpError:
                pass
            # The native nested transaction has rolled the group back. This must not become a separate committed edit.
            with pytest.raises(cc.OpError, match="aborted"):
                d.edit("Block", height=11)
    assert batch.report["aborted"] and pending.status == "aborted"
    assert d._definition() == before and d._doc.undo_depth == depth
    assert d.volume() == pytest.approx(4000)
    with d.batch():
        d.edit("Block", height=7)
    assert d.volume() == pytest.approx(5600)


def test_caught_plain_transaction_failure_cannot_escape_a_batch():
    d = block()
    with pytest.raises(cc.OpError, match="aborted"):
        with d.batch():
            try:
                with d.transaction("Nested"):
                    d.edit("Block", height=9)
                    raise RuntimeError("original failure")
            except RuntimeError:
                pass
            with pytest.raises(cc.OpError, match="aborted"):
                d.cylinder("Escaped", diameter=3, height=5)
    assert len(d.bodies) == 1 and d.volume() == pytest.approx(4000)


def test_failed_batch_inside_transaction_preserves_the_original_error():
    d = block()
    with pytest.raises(cc.FeatureFailed, match="Bad"):
        with d.transaction("Outer"):
            with d.batch(strict=True):
                d.edit("Block", height=8)
                d.fillet("Bad", [], 1)
    assert d.volume() == pytest.approx(4000) and not d.errors


def test_non_strict_failure_is_reported_and_summary_keeps_normal_behavior_outside_batch():
    d = block()
    with d.batch(strict=False) as b:
        bad = d.fillet("Bad", [], 1)
    assert bad.status == "error" and "no edges" in bad.messages[0]
    assert b.changes.status == "error" and "Bad" in b.changes.messages[0]
    assert d.edit("Block", height=8).measured
    json.dumps(d.build_stats())


def test_strict_save_refuses_failed_geometry_before_writing(tmp_path):
    d = block()
    path = tmp_path / "bad.ccd"
    with pytest.raises(cc.FeatureFailed):
        with d.batch(strict=True):
            d.fillet("Bad", [], 1)
            d.save(path)
    assert not path.exists() and not d.errors


@pytest.mark.skipif(os.name != "nt", reason="Windows file sharing")
@pytest.mark.parametrize("temporary", [True, False])
def test_windows_save_retries_a_temporary_reader_but_preserves_a_locked_file(tmp_path, temporary):
    import ctypes
    from ctypes import wintypes

    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
                                  wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
    kernel.CreateFileW.restype = wintypes.HANDLE
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    kernel.CloseHandle.restype = wintypes.BOOL
    path = tmp_path / "locked.ccd"
    d = block()
    d.save(path)
    d.edit("Block", height=10)
    handle = kernel.CreateFileW(str(path), 0x80000000, 3, None, 3, 0, None)  # read/write sharing, no delete sharing
    assert handle != ctypes.c_void_p(-1).value
    released = threading.Event()

    def close():
        kernel.CloseHandle(handle)
        released.set()

    timer = threading.Timer(0.06, close) if temporary else None
    try:
        if timer:
            timer.start()
            d.save(path)
        else:
            with pytest.raises(cc.OpError, match="can't replace"):
                d.save(path)
    finally:
        if timer:
            timer.join()
        if not released.is_set():
            close()
    again = cc.open(path, show=False)
    assert again.volume() == pytest.approx(8000 if temporary else 4000)

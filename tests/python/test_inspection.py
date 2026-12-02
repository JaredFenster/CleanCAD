"""Frozen inspection shares geometry, never ownership or writable document state."""
import contextlib
import gc
import pytest
import cleancad as cc
from cleancad import _native as native


@contextlib.contextmanager
def entry(owner):
    native.agent_begin(owner, owner)
    try:
        yield
    finally:
        native.agent_end()


@pytest.fixture(autouse=True)
def cleanup():
    yield
    for owner in ('builder', 'reader', 'reader2'):
        native.agent_disconnect(owner)


def part(name='Plate'):
    d = cc.Design(name, show=False)
    with d.batch('plate', strict=True):
        d.param('width', '40 mm')
        s = d.sketch('Outline', 'XY')
        s.rect_center((0, 0), 'width', 20)
        d.extrude('Plate', s, 5)
    assert not d.errors
    return d


def volume(d):
    return sum(b['volume'] for b in d.bodies)


def test_readers_do_not_claim_an_owned_file(tmp_path):
    d = part()
    path = tmp_path / 'Plate.ccd'
    d.save(path)
    with entry('builder'):
        cc.app.reserve(d)
    for owner in ('reader', 'reader2'):
        with entry(owner):
            s = d.snapshot()
            assert s.read_only and not d.read_only and d.snapshot_info is None
            assert s.snapshot_info['source_uuid'] == d._definition()['uuid']
            assert s.snapshot_info['path'] == str(path)
            assert volume(s) == pytest.approx(4000)
            assert s.faces().first
            assert s.measure(s.bodies[0])
            assert s.params['width'] == 40
            assert cc.app.agent()['documents'] == []
            with pytest.raises(cc.OpError, match='reserved by builder'):
                volume(d)
            with pytest.raises(cc.OpError, match='read-only'):
                cc.app.reserve(s)


def test_snapshot_is_frozen_and_survives_source_destruction():
    d = part()
    s = d.snapshot()
    old = s.snapshot_info['generation']
    d.set(width=70)
    assert volume(d) == pytest.approx(7000)
    assert volume(s) == pytest.approx(4000)
    new = d.snapshot()
    assert new.snapshot_info['generation'] > old
    assert volume(new) == pytest.approx(7000)
    del d
    gc.collect()
    assert volume(s.snapshot()) == pytest.approx(4000)


def test_inspection_does_not_flush_another_agents_held_batch():
    d = part()
    before = d.snapshot().snapshot_info['generation']
    with entry('builder'):
        d._doc.hold_regen()
        d.set(width=80)
    try:
        with entry('reader'):
            s = d.snapshot()
            info = s.snapshot_info
            assert info['generation'] == before
            assert info['source_generation'] > before and info['pending_rebuild']
            assert volume(s) == pytest.approx(4000)
            assert cc.app.agent()['documents'] == []
    finally:
        with entry('builder'):
            d._doc.release_regen()
            assert volume(d) == pytest.approx(8000)
            assert not d.snapshot().snapshot_info['pending_rebuild']


def test_mutations_and_file_writers_fail_before_side_effects(tmp_path):
    d = part()
    original = tmp_path / 'original.ccd'
    d.save(original)
    before = original.read_bytes()
    s = d.snapshot()
    calls = [lambda: s.set(width=90), lambda: s.undo(), lambda: s.redo(),
             lambda: s._doc.apply('param.set', '{"name":"width","expression":"90 mm"}'),
             lambda: s._doc.begin('bad'), lambda: s._doc.hold_regen(),
             lambda: s._doc.set_tessellate(True), lambda: s.save(original),
             lambda: s.save(tmp_path / 'copy.ccd'), lambda: s.update_references(),
             lambda: s._doc.save_to_project(str(tmp_path / 'project'), 'Bad', ''),
             lambda: s._doc.import_assembly('absent.step', '{}'),
             lambda: s.capture_position(), lambda: s.revert_position(), lambda: s._doc.fork()]
    for call in calls:
        with pytest.raises(cc.OpError, match='read-only'):
            call()
    with pytest.raises(cc.OpError, match='read-only'):
        with s.batch('bad'):
            s.set(width=90)
    assert original.read_bytes() == before
    assert sorted(p.name for p in tmp_path.iterdir()) == ['original.ccd']
    assert volume(d) == volume(s) == pytest.approx(4000)


def test_releasing_snapshot_does_not_release_original_by_path(tmp_path):
    d = part()
    d.save(tmp_path / 'original.ccd')
    s = d.snapshot()
    with entry('builder'):
        cc.app.reserve(d)
        cc.app.release(s)
        assert [x['name'] for x in cc.app.agent()['documents']] == ['Plate']
    with entry('reader'):
        with pytest.raises(cc.OpError, match='reserved by builder'):
            cc.app.reserve(d)


def test_assembly_reads_captured_pose_and_refuses_drives(tmp_path):
    p = part()
    p.save(tmp_path / 'Plate.ccd')
    d = cc.Design('Assembly', kind='assembly', show=False)
    base = d.insert_design(str(tmp_path / 'Plate.ccd'), grounded=True)
    moving = d.insert_design(str(tmp_path / 'Plate.ccd'), transform=(0, 0, 30))
    d.joint('Slide', 'slider', a=base, b=moving, axis='z')
    assert not d.errors
    start = d.world_point(moving)
    d.drive('Slide', 12, commit=False)
    assert d.position_pending
    with entry('builder'):
        cc.app.reserve(d)
    with entry('reader'):
        s = d.snapshot()
        assert len(s.occurrences) == 2 and len(s.joints) == 1 and s.references
        assert s.world_point(moving) == pytest.approx(start)
        assert s.snapshot_info['positions'] == 'captured'
        assert not s.position_pending
        for call in (lambda: s.drive('Slide', 20), lambda: s.drag(moving, (0, 0, 90)),
                     lambda: s.capture_position(), lambda: s.revert_position()):
            with pytest.raises(cc.OpError, match='read-only'):
                call()
        assert cc.app.agent()['documents'] == []
    with entry('builder'):
        assert d.position_pending
        d.capture_position()
        assert not d.errors
        assert d.snapshot().world_point(moving) == pytest.approx(d.world_point(moving))
        assert s.world_point(moving) == pytest.approx(start)


def test_repeated_inspection_builds_no_features():
    d = part()
    count = native.features_built_ever()
    for _ in range(100):
        s = d.snapshot()
        assert volume(s) == pytest.approx(4000)
        assert s.build_stats()['features_built'] == 0
    assert native.features_built_ever() == count

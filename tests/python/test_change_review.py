import json
import pytest
import cleancad as cc
from cleancad import _native


def plate():
    d = cc.Design('Review plate', show=False)
    with d.batch('Plate', strict=True):
        d.param('width', '40 mm')
        s = d.sketch('Outline', 'XY')
        s.rect_center((0, 0), 'width', 20)
        d.extrude('Plate', s, 5)
    return d


def volume(d):
    return sum(b['volume'] for b in d.bodies)


def test_checkpoint_capture_cost_and_batch_restore(tmp_path):
    d = plate()
    assert len(d.checkpoints) == 1
    stats = d.build_stats()
    cp = d.checkpoint('Before resize')
    assert d.build_stats() == stats
    with d.batch('Resize', strict=True):
        d.set(width='60 mm')
    assert len(d.checkpoints) == 3
    review = d.changes_since(cp)
    assert any(p['id'] == 'width' and p['after'] == '60 mm' for p in review['parameters'])
    assert any(o['change'] == 'changed' for o in review['objects'])
    assert volume(d) == pytest.approx(6000)
    d.restore_checkpoint(cp)
    assert volume(d) == pytest.approx(4000)
    d.undo()
    assert volume(d) == pytest.approx(6000)
    d.redo()
    p = tmp_path / 'restored.ccd'
    d.save(p)
    assert volume(cc.open(p, show=False)) == pytest.approx(4000)


def test_attribution_abort_and_retention():
    d = plate()
    _native.agent_begin('review-builder', 'Mechanism')
    try:
        with d.batch('Agent resize', strict=True):
            d.set(width='42 mm')
        assert d.checkpoints[-1]['agent'] == 'Mechanism'
        n = len(d.checkpoints)
        with pytest.raises(RuntimeError):
            with d.batch('Aborted'):
                d.set(width='50 mm')
                raise RuntimeError('abort')
        assert len(d.checkpoints) == n
        with pytest.raises(cc.OpError):
            d.snapshot().restore_checkpoint(d.checkpoints[0]['id'])
    finally:
        cc.app.release()
        _native.agent_end()
        _native.agent_disconnect('review-builder')
    old = d.checkpoints[0]['id']
    for i in range(45):
        d.checkpoint(str(i))
    assert len(d.checkpoints) == 40
    with pytest.raises(cc.OpError, match='no longer available'):
        d.restore_checkpoint(old)


def test_other_document_not_attributed_to_running_agent():
    d = plate()
    other = plate()
    _native.agent_begin('review-builder', 'Mechanism')
    cc.app.reserve(d)
    _native.agent_end()
    try:
        other.set(width='43 mm')
        assert not other.checkpoints[-1]['agent']
    finally:
        _native.agent_disconnect('review-builder')


def test_assembly_review_distinguishes_movement_from_geometry(tmp_path):
    p = plate()
    path = tmp_path / 'plate.ccd'
    p.save(path)
    d = cc.Design('Assembly', kind='assembly', show=False)
    placed = d.insert_design(path)
    d.info()
    checkpoint = d.checkpoint('As placed')
    assert all(o['change'] == 'unchanged' for o in d.changes_since(checkpoint)['objects'])
    d.move_occurrence(placed, transform=(10, 0, 0))
    assert any(o['change'] == 'moved' for o in d.changes_since(checkpoint)['objects'])

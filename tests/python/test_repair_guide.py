import pytest
import cleancad as cc


def plate():
    d = cc.Design('Repair', show=False)
    with d.batch('Plate', strict=True):
        s = d.sketch('Outline', 'XY')
        s.rect_center((0, 0), 40, 20)
        d.extrude('Plate', s, 5)
    return d


def broken_fillet():
    d = plate()
    replacement = d.ref(d.edges().parallel('Z')[0])
    f = d.fillet('Round', [replacement], 1)
    d._op('feature.edit', feature=f.id, data={'edges': [{'body': replacement['body'], 'edge': {'faces': ['missing-face']}}]})
    return d, f.id, replacement


def test_reference_report_preview_apply_and_undo():
    d, fid, replacement = broken_fillet()
    report = d.repair_report()
    assert report['first_failure'] == fid
    row = next(f for f in report['features'] if f['id'] == fid)
    assert row['root'] and row['references'][0]['how'] == 'lost'
    assert row['references'][0]['pointer'] == '/edges/0'
    before = d._definition()
    preview = d.repair_reference('Round', '/edges/0', replacement, preview=True)
    assert preview['first_failure'] is None
    assert d._definition() == before and d.errors
    d.repair_reference('Round', '/edges/0', replacement)
    assert not d.errors
    d.undo()
    assert d.errors
    with pytest.raises((ValueError, RuntimeError)):
        d.repair_reference('Round', '/radius', replacement)


def test_dependency_chain_and_no_write_during_diagnostics():
    d = plate()
    d.fillet('Round', d.edges().parallel('Z'), 1)
    feature = d._feature('Plate')
    d._op('param.set', name=feature['data']['distance'], expression='0 mm')
    d.info()
    stats = d.build_stats()
    r = d.repair_report()
    assert r['first_failure'] == feature['id']
    root = next(f for f in r['features'] if f['id'] == feature['id'])
    rounded = next(f for f in r['features'] if f['name'] == 'Round')
    assert rounded['id'] in root['affected'] and feature['id'] in rounded['causes']
    assert d.build_stats() == stats
    assert d.snapshot().repair_report()['first_failure'] == feature['id']


def test_object_reference_replacement_removes_obsolete_fields():
    d = plate()
    ref = d.ref(d.faces()[0])
    s = d.sketch('Attached', ref)
    original = dict(ref, obsolete_attachment_hint='must not survive replacement')
    d._op('feature.edit', feature=s.id, data={'plane': original})
    assert 'obsolete_attachment_hint' in d._feature(s.id)['data']['plane']
    d.repair_reference(s.id, '/plane', ref)
    assert 'obsolete_attachment_hint' not in d._feature(s.id)['data']['plane']

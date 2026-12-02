import contextlib
import json
import pytest
import cleancad as cc


def fixture(tmp_path):
    part = cc.Design('Plate', show=False)
    part.box('Body', 20, 10, 2)
    part.save(tmp_path / 'plate.ccd')
    sub = cc.Design('Subassembly', kind='assembly', show=False)
    sub.insert_design(tmp_path / 'plate.ccd')
    sub.save(tmp_path / 'sub.cca')
    root = cc.Design('Assembly', kind='assembly', show=False)
    root.insert_design(tmp_path / 'sub.cca')
    root.insert_design(tmp_path / 'plate.ccd')
    root.save(tmp_path / 'assembly.cca')
    return part, sub, root


def rows(report):
    return {row['name']: row for row in report['files']}


def test_nested_files_are_unique_and_staleness_requires_a_save(tmp_path):
    part, sub, root = fixture(tmp_path)
    before = cc._native.features_built_ever()
    report = root.assembly_agents()
    assert cc._native.features_built_ever() == before
    result = rows(report)
    assert len(result) == 3 and len(result['Plate']['used_by']) == 2
    assert result['Plate']['reference_state'] == result['Subassembly']['reference_state'] == 'current'
    part.param('new_value', 4)
    assert rows(root.assembly_agents())['Plate']['reference_state'] == 'current'
    part.save(tmp_path / 'plate.ccd')
    result = rows(root.assembly_agents())
    assert result['Plate']['reference_state'] == result['Subassembly']['reference_state'] == 'out_of_date'
    root.update_references()
    result = rows(root.assembly_agents())
    assert result['Plate']['reference_state'] == result['Subassembly']['reference_state'] == 'current'


def test_missing_and_pinned_links_are_distinguished(tmp_path):
    part, sub, root = fixture(tmp_path)
    root.pin_reference(root.references[0]['id'])
    assert rows(root.assembly_agents())['Subassembly']['reference_state'] == 'pinned'
    (tmp_path / 'plate.ccd').unlink()
    report = root.assembly_agents()
    missing = next(row for row in report['files'] if row['path'].endswith('plate.ccd'))
    assert missing['reference_state'] == 'missing'
    assert missing['edit_state'] == 'unavailable'
    assert missing['error']


@contextlib.contextmanager
def entry(owner):
    cc._native.agent_begin(owner, owner)
    try:
        yield
    finally:
        cc._native.agent_end()


def test_unshown_agent_dirty_state_and_non_reserving_inspection(tmp_path):
    part, sub, root = fixture(tmp_path)
    owners = ('overview-part', 'overview-parent', 'overview-reader')
    try:
        with entry(owners[0]):
            part.param('pending', 5)
        with entry(owners[1]):
            cc.app.reserve(root)
        with entry(owners[2]):
            before = cc._native.features_built_ever()
            report = rows(root.assembly_agents())
            assert report['Plate']['agent']['agent'] == owners[0]
            assert report['Plate']['edit_state'] == 'unsaved'
            assert report['Plate']['reference_state'] == 'current'
            assert report['Assembly']['agent']['agent'] == owners[1]
            assert not json.loads(cc._native.agent_session())['documents']
            assert cc._native.features_built_ever() == before
        with entry(owners[0]):
            part.save(tmp_path / 'plate.ccd')
            cc.app.release()
        with entry(owners[2]):
            report = rows(root.assembly_agents())
            assert report['Plate']['agent'] is None and report['Plate']['edit_state'] == 'saved'
            assert report['Plate']['reference_state'] == 'out_of_date'
            assert not json.loads(cc._native.agent_session())['documents']
        with entry(owners[0]):
            part.save(tmp_path / 'variant.ccd')
            part.param('variant_only', 7)
        with entry(owners[2]):
            report = rows(root.assembly_agents())
            assert report['Plate']['agent']['agent'] == owners[0]  # old path remains reserved until handoff
            assert report['Plate']['edit_state'] == 'saved'  # unsaved changes belong to variant.ccd
    finally:
        for owner in owners:
            cc._native.agent_disconnect(owner)

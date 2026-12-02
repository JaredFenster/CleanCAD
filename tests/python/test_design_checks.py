import time
import pytest
import cleancad as cc


def plate():
    d = cc.Design('Checks', show=False)
    with d.batch('Plate', strict=True):
        d.param('width', '40 mm')
        s = d.sketch('Outline', 'XY')
        s.rect_center((0, 0), 'width', 20)
        d.extrude('Plate', s, 5)
    return d


def rows(report):
    return {r['name']: r for r in report['checks']}


def wait(d):
    until = time.monotonic() + 20
    while time.monotonic() < until:
        result = d.check_results
        if result['state'] == 'complete' and not result['stale']:
            return rows(result)
        time.sleep(.02)
    raise AssertionError(d.check_results)


def test_requirements_saved_undoable_and_never_change_geometry(tmp_path):
    d = plate()
    stats = d.build_stats()
    d.add_check('Width', 'parameter', parameter='width', min=30, max=50)
    d.add_check('Mass', 'mass', max=12)
    d.add_check('Mounting body', 'fixed_geometry', body=d.bodies[0]['id'])
    assert d.build_stats()['features_built'] == stats['features_built']
    result = rows(d.run_checks())
    assert result['Width']['status'] == 'pass'
    assert result['Mass']['status'] == 'error'  # no silently assumed material
    assert result['Mounting body']['status'] == 'pass'
    d.export(tmp_path / 'plate.brep')  # export may update transient kernel flags, never the geometry baseline
    assert rows(d.run_checks())['Mounting body']['status'] == 'pass'
    d.material([d.bodies[0]['id']], 'Aluminum 6061')
    assert rows(d.run_checks())['Mass']['value'] == pytest.approx(10.8)
    path = tmp_path / 'checks.ccd'
    d.save(path)
    restored = cc.open(path, show=False)
    reopened = restored.run_checks()
    assert all(r['status'] == 'pass' for r in reopened['checks']), reopened
    with d.batch('Too large', strict=True):
        d.set(width='80 mm')
    assert all(r['status'] == 'fail' for r in d.run_checks()['checks'])
    d.undo()
    assert all(r['status'] == 'pass' for r in d.run_checks()['checks'])
    d.remove_check('Width')
    assert len(d.checks) == 2
    d.undo()
    assert len(d.checks) == 3


def test_background_reuses_unchanged_geometry_and_invalidates_material():
    d = plate()
    d.material([d.bodies[0]['id']], 'Aluminum 6061')
    d.add_check('Mass', 'mass', max=20)
    d.add_check('Width', 'parameter', parameter='width', max=50)
    d.automatic_checks(True)
    first = wait(d)
    assert first['Mass']['status'] == 'pass'
    with d.batch('Independent parameter', strict=True):
        d.param('unused', 8)
    result = wait(d)
    assert result['Mass']['cached'] and result['Width']['cached']
    d.material([d.bodies[0]['id']], 'Steel, Mild')
    d.info()
    result = wait(d)
    assert not result['Mass']['cached'] and result['Mass']['status'] == 'fail'
    # Publication is asynchronous; the latest requested model must win.
    for width in range(40, 60):
        d.set(width=f'{width} mm')
    d.info()
    assert wait(d)['Width']['status'] == 'fail'
    d.automatic_checks(False)
    d.info()


def test_clearance_and_distance_follow_body_placement():
    d = cc.Design('Two blocks', show=False)
    d.box('A', 10, 10, 10, center=(0, 0, 0))
    d.box('B', 10, 10, 10, center=(30, 0, 0))
    a, b = [x['id'] for x in d.bodies]
    d.add_check('Gap', 'clearance', a=a, b=b, min=19, max=21)
    d.add_check('Mount spacing', 'distance', a=a, b=b, min=19, max=21)
    result = rows(d.run_checks())
    assert all(row['status'] == 'pass' for row in result.values())
    assert result['Gap']['value'] == pytest.approx(20)
    d.move_body('Bring closer', bodies=[b], x=-15)
    assert all(row['status'] == 'fail' for row in d.run_checks()['checks'])


def test_joint_reach_does_not_move_source_and_honors_lock_and_limits(tmp_path):
    part = plate()
    path = tmp_path / 'part.ccd'
    part.save(path)
    d = cc.Design('Mechanism', kind='assembly', show=False)
    base = d.insert_design(path, grounded=True)
    moving = d.insert_design(path, transform=(0, 0, 30))
    d.joint('Slide', 'slider', a=base, b=moving, axis='z', limits={'slide': ('0 mm', '20 mm')})
    d.add_check('Travel', 'joint_reachable', joint='Slide', value=10)
    original = d.world_point(moving)
    assert rows(d.run_checks())['Travel']['status'] == 'pass'
    assert d.world_point(moving) == pytest.approx(original) and not d.position_pending
    d.add_check('Beyond limits', 'joint_reachable', joint='Slide', value=30)
    assert rows(d.run_checks())['Beyond limits']['status'] == 'fail'
    d.lock_joint('Slide', True)
    assert rows(d.run_checks())['Travel']['status'] == 'fail'
    d.add_check('At rest', 'joint_reachable', joint='Slide', value=0)
    assert rows(d.run_checks())['At rest']['status'] == 'pass'


def test_bad_requirements_are_refused_atomically_and_snapshots_can_check():
    d = plate()
    before = d._definition()
    for fields in ({'parameter': 'width', 'min': 50, 'max': 20}, {'parameter': 'width'}, {'parameter': 'width', 'max': 10, 'tolerance': -1}):
        with pytest.raises((ValueError, RuntimeError)):
            d.add_check('Invalid', 'parameter', **fields)
        assert d._definition() == before
    d.add_check('Width', 'parameter', parameter='width', max=50)
    d.info()  # inspection deliberately freezes the last completed rebuild
    assert rows(d.snapshot().run_checks())['Width']['status'] == 'pass'
    with pytest.raises(cc.OpError):
        d.snapshot().automatic_checks()


def test_missing_or_failed_geometry_is_not_a_passing_mass_check():
    d = plate()
    d.add_check('Mass', 'mass', max=100, allow_assumed=True, bodies=[d.bodies[0]['id']])
    d._op('param.set', name=d._feature('Plate')['data']['distance'], expression='0 mm')
    assert rows(d.run_checks())['Mass']['status'] == 'error'


def test_parameter_rename_follows_saved_requirement():
    d = plate()
    d.add_check('Width', 'parameter', parameter='width', max=50)
    d._op('param.rename', **{'from': 'width', 'to': 'plate_width'})
    assert d.checks[0]['parameter'] == 'plate_width'
    assert rows(d.run_checks())['Width']['status'] == 'pass'


@pytest.mark.parametrize('kind', ['rounded', 'sphere', 'torus'])
def test_curved_geometry_baseline_survives_repeated_reopen(tmp_path, kind):
    d = cc.Design('Baseline', show=False)
    if kind == 'rounded':
        d.box('Block', 20, 30, 10)
        d.fillet('Round', d.edges().parallel('Z'), 2)
    elif kind == 'sphere':
        d.sphere('Ball', 20)
    else:
        d.torus('Ring', 20, 4)
    d.add_check('Unchanged', 'fixed_geometry', body=d.bodies[0]['id'])
    for i in range(3):
        path = tmp_path / f'{kind}-{i}.ccd'
        d.save(path)
        d = cc.open(path, show=False)
        result = rows(d.run_checks())['Unchanged']
        assert result['status'] == 'pass', result

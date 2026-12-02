"""Analytic catenaries and axial spring readouts, including infeasible live poses."""
import math
import pytest
import cleancad as cc
from cleancad import deformation as flex


def design():
    return cc.Design('Physical envelopes', show=False)


def mechanism():
    d = design()
    fixed = d.component('Base')
    d.box('Base', 2, 2, 2)
    d.activate()
    moving = d.component('Moving')
    d.box('Moving', 2, 2, 2)
    d.activate()
    d.ground(fixed)
    d.as_built_joint('Slide', 'slider', fixed, moving, origin=d.origin(point=(0, 0, 0), z=(1, 0, 0)))
    return d, moving


def test_symmetric_catenary_matches_analytic_sag_and_length():
    d = design()
    rest = 100 * math.sinh(1)
    cable = flex.cable(d, 'Cable', points=[(0, 0, 0), (100, 0, 0)], diameter=1, rest_length=rest, samples=128)
    sample = cable.sample()
    assert sample['physics']['valid']
    assert sample['analytic_length_mm'] == pytest.approx(rest, abs=1e-10)
    assert sample['centerline'][64] == pytest.approx([50, 0, -50*(math.cosh(1)-1)], abs=1e-8)
    assert sample['length_mm'] == pytest.approx(rest, rel=1e-4)
    assert sample['length_mm'] <= sample['analytic_length_mm']


@pytest.mark.parametrize('end,rest', [((100, 0, 40), 130), ((100, 0, -40), 130), ((100, 0, 0), 100.000001),
                                    ((.01, 0, 100), 101), ((1000, 0, 0), 1000000)])
def test_unequal_heights_near_taut_and_large_slack_are_finite(end, rest):
    d = design()
    sample = flex.cable(d, 'Cable', points=[(0, 0, 0), end], diameter=.01, rest_length=rest, samples=64).sample(mesh=True)
    assert sample['physics']['valid']
    assert sample['centerline'][0] == [0, 0, 0]
    assert sample['centerline'][-1] == list(end)
    assert sample['analytic_length_mm'] == pytest.approx(rest, rel=2e-9)
    assert all(math.isfinite(value) for point in sample['mesh']['points'] for value in point)


def test_gravity_rotates_catenary_and_fixed_guide_spans_remain_material_lengths():
    d = design()
    cable = flex.cable(d, 'Routed', points=[(0, 0, 0), (50, 0, 0), (100, 0, 0)], diameter=.8,
                       segment_lengths=[60, 70], gravity=(0, -3, 0), samples=64)
    sample = cable.sample()
    assert sample['physics']['valid'] and sample['analytic_length_mm'] == pytest.approx(130)
    assert sample['centerline'][64] == [50, 0, 0]
    assert sample['centerline'][32][1] < -10 and abs(sample['centerline'][32][2]) < 1e-10
    assert [s['rest_length_mm'] for s in sample['physics']['segments']] == [60, 70]


def test_infeasible_length_and_vertical_slack_are_explicit_and_recover():
    d = design()
    cable = flex.cable(d, 'Cable', points=[(0, 0, 0), (100, 0, 0)], diameter=1, rest_length=80)
    sample = cable.sample()
    assert not sample['physics']['valid']
    assert sample['physics']['segments'][0]['state'] == 'overstretched'
    assert sample['physics']['extension_mm'] == 20 and sample['warnings']
    cable.edit(anchors=[(0, 0, 0), (0, 0, 50)])
    sample = cable.sample()
    assert not sample['physics']['valid'] and sample['physics']['segments'][0]['state'] == 'vertical_slack'
    cable.edit(anchors=[(0, 0, 0), (60, 0, 0)])
    assert cable.sample()['physics']['valid']
    cable.edit(rest_length=60)
    assert cable.sample()['physics']['segments'][0]['state'] == 'taut'


def test_live_joint_motion_preserves_length_without_build_or_definition_edit():
    d, moving = mechanism()
    cable = flex.cable(d, 'Cable', points=[(0, 0, 5), flex.anchor((70, 0, 5), occurrence=moving)],
                       diameter=1, rest_length=100, samples=64)
    definition, stats = d._definition(), d.build_stats()
    for value in (0, 10, 25, 40, -10):
        assert d.drive('Slide', value, commit=False)['ok']
        sample = cable.sample()
        assert sample['centerline'][-1] == pytest.approx([70+value, 0, 5])
        assert sample['physics']['valid'] == (value <= 30)
        assert sample['analytic_length_mm'] == pytest.approx(max(100, 70+value))
    assert d._definition() == definition
    assert d.build_stats()['features_built'] == stats['features_built']
    d.revert_position()


def test_spring_signed_force_preload_and_vectors_follow_axis():
    d = design()
    spring = flex.spring(d, 'Spring', start=(0, 0, 0), end=(30, 0, 0), radius=3, wire_diameter=.8, turns=6,
                         rest_length=40, stiffness=2, preload=3)
    physics = spring.sample()['physics']
    assert physics['valid'] and physics['compression_mm'] == 10 and physics['force_N'] == 23
    assert physics['force_on_start_N'] == [-23, 0, 0] and physics['force_on_end_N'] == [23, 0, 0]
    spring.edit(anchors=[(0, 0, 0), (0, 50, 0)])
    physics = spring.sample()['physics']
    assert physics['force_N'] == -17
    assert physics['force_on_end_N'] == [0, -17, 0]
    spring.edit(anchors=[(0, 0, 0), (0, 3, 0)])
    physics = spring.sample()['physics']
    assert not physics['valid'] and physics['state'] == 'coil_bind'
    assert physics['force_N'] is None and physics['force_on_end_N'] is None


def test_force_curve_interpolates_without_extrapolating_and_switches_law():
    d = design()
    spring = flex.spring(d, 'Spring', start=(0, 0, 0), end=(0, 0, 30), radius=3, wire_diameter=.8, turns=6,
                         rest_length=40, force_curve=[[-5, -3], [5, 4], [15, 12]])
    assert spring.sample()['physics']['force_N'] == 8
    spring.edit(anchors=[(0, 0, 0), (0, 0, 50)])
    assert spring.sample()['physics']['state'] == 'outside_force_curve'
    assert spring.sample()['physics']['force_N'] is None
    spring.edit(force_curve=None, stiffness=2)
    assert spring.sample()['physics']['force_N'] == -20


def test_physical_recipes_persist_and_undo_as_one_edit(tmp_path):
    d = design()
    cable = flex.cable(d, 'Cable', points=[(0, 0, 0), (100, 0, 0)], diameter=1, rest_length=120)
    cable.edit(rest_length=140)
    d.undo()
    assert cable.sample()['analytic_length_mm'] == 120
    d.redo()
    file = tmp_path / 'physical.ccd'
    d.save(file)
    loaded = cc.open(file, show=False)
    assert flex.get(loaded, 'Cable').sample()['analytic_length_mm'] == 140
    cable.edit(rest_length=None)
    assert 'physics' not in cable.sample()


@pytest.mark.parametrize('changes', [dict(segment_lengths=[50, 50]), dict(rest_length=-5), dict(gravity=(0, 0, 0)),
    dict(anchors=[flex.anchor((0, 0, 0), tangent=(1, 0, 0)), (100, 0, 0)]), dict(stiffness=1)])
def test_invalid_cable_recipe_edits_are_atomic(changes):
    d = design()
    cable = flex.cable(d, 'Cable', points=[(0, 0, 0), (100, 0, 0)], diameter=1, rest_length=120)
    before = d._definition()
    with pytest.raises((ValueError, cc.OpError)):
        cable.edit(**changes)
    assert d._definition() == before


@pytest.mark.parametrize('options', [dict(stiffness=2), dict(rest_length=40, stiffness=-1),
    dict(rest_length=40, force_curve=[[0, 2], [0, 3]]), dict(rest_length=40, force_curve=[[0, 2], [4, 3]], stiffness=1),
    dict(rest_length=40, preload=3), dict(rest_length=40, stiffness=1, gravity=(0, 0, -1))])
def test_invalid_spring_laws_are_refused(options):
    d = design()
    with pytest.raises((ValueError, cc.OpError)):
        flex.spring(d, 'Spring', start=(0, 0, 0), end=(0, 0, 30), radius=3, wire_diameter=.8, turns=6, **options)
    assert not flex.all_deformations(d)

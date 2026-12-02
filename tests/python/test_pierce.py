"""Associative Pierce relations against finite spatial geometry and placed occurrences."""
import math
import pytest
import cleancad as cc


def setup_line(a=(4, -10), b=(12, 10)):
    d = cc.Design('Pierce', show=False)
    source = d.sketch('Guide', 'XZ')
    line = source.line(a, b)
    target = d.sketch('Profile', 'XY')
    point = target.point((6, 3))
    return d, source, line, target, point


def test_line_crossing_follows_source_and_survives_history_and_reopen(tmp_path):
    d, source, line, target, point = setup_line()
    relation = target.pierce(point, source.ref(line))
    assert target.points[point] == pytest.approx((8, 0), abs=1e-7)
    assert target.status()['dof'] == 0
    assert target._data()['constraints'][-1]['id'] == relation
    source.translate([line], (2, 0))
    assert target.points[point] == pytest.approx((10, 0), abs=1e-7)
    d.undo()
    assert target.points[point] == pytest.approx((8, 0), abs=1e-7)
    d.redo()
    path = str(tmp_path/'pierce.ccd')
    d.save(path)
    loaded = cc.open(path, show=False)
    assert loaded.sketch_of('Profile').points[point] == pytest.approx((10, 0), abs=1e-7)
    assert not loaded.errors


def test_circle_keeps_selected_parameter_branch_after_large_translation():
    d = cc.Design('two crossings', show=False)
    source = d.sketch('Circle', 'XZ')
    circle = source.circle((10, 0), r=5)
    target = d.sketch('Points', 'XY')
    positive, negative = target.point((14, 1)), target.point((6, 1))
    target.pierce(positive, source.ref(circle))
    target.pierce(negative, source.ref(circle))
    assert target.points[positive] == pytest.approx((15, 0), abs=1e-7)
    assert target.points[negative] == pytest.approx((5, 0), abs=1e-7)
    source.translate([circle], (20, 0))
    assert source.points[circle.center] == pytest.approx((30, 0), abs=1e-7)
    assert target.points[positive] == pytest.approx((35, 0), abs=1e-7)
    assert target.points[negative] == pytest.approx((25, 0), abs=1e-7)


def test_near_selects_a_crossing_explicitly():
    d = cc.Design('select crossing', show=False)
    source = d.sketch('Circle', 'XZ')
    circle = source.circle((0, 0), r=5)
    target = d.sketch('Point', 'XY')
    p = target.point((4, 0))
    target.pierce(p, source.ref(circle), near=(-5, 0))
    assert target.points[p] == pytest.approx((-5, 0), abs=1e-7)


@pytest.mark.parametrize('ends', [((3, 2), (6, 8)), ((0, 5), (20, 5))])
def test_finite_or_parallel_nonintersections_are_rejected_without_edit(ends):
    d, source, line, target, point = setup_line(*ends)
    before = target._data()
    with pytest.raises(cc.OpError, match='cross|intersect'):
        target.pierce(point, source.ref(line))
    assert target._data() == before
    assert not d.errors


def test_coplanar_curve_is_rejected():
    d = cc.Design('coplanar', show=False)
    a = d.sketch('source', 'XY')
    line = a.line((-10, 0), (10, 0))
    b = d.sketch('target', 'XY')
    p = b.point((2, 2))
    with pytest.raises(cc.OpError, match='plane|cross'):
        b.pierce(p, a.ref(line))
    assert not b._data()['constraints']


def test_source_disappearing_from_plane_reports_error_and_recovers():
    d, source, line, target, point = setup_line()
    target.pierce(point, source.ref(line))
    source.translate([line], (0, 30))
    assert d.errors
    d.undo()
    assert not d.errors
    assert target.points[point] == pytest.approx((8, 0), abs=1e-7)


def test_conflict_refuses_relation_and_deleting_relation_frees_point():
    d, source, line, target, point = setup_line()
    target.fix(point)
    with pytest.raises(cc.OpError, match='conflict|solve'):
        target.pierce(point, source.ref(line))
    assert len(target._data()['constraints']) == 1
    d.undo()
    relation = target.pierce(point, source.ref(line))
    target.drag(point, (40, 25))
    assert target.points[point] == pytest.approx((8, 0), abs=1e-6)
    target.delete(relation)
    assert target.status()['dof'] == 2
    target.drag(point, (40, 25))
    assert target.points[point] == pytest.approx((40, 25), abs=1e-6)


def test_duplicate_pierce_is_redundant_and_consistent():
    d, source, line, target, point = setup_line()
    target.pierce(point, source.ref(line))
    duplicate = target.pierce(point, source.ref(line))
    assert duplicate in target.status()['redundant']
    assert target.status()['solved']


def test_construction_curve_and_spline_crossings():
    d = cc.Design('spline', show=False)
    source = d.sketch('Guide', 'XZ')
    spline = source.spline((0, -5), (5, -2), (10, 2), (15, 5))
    source.construction(spline)
    target = d.sketch('Profile', 'XY')
    p = target.point((6, 2))
    target.pierce(p, source.ref(spline))
    assert target.points[p] == pytest.approx((7.5, 0), abs=1e-6)


def test_generated_spatial_curve_and_downstream_solid():
    d = cc.Design('spatial guide', show=False)
    path = d.equation_curve('Guide', x='t', y='2*t', z='t-5', start=0, end=10)
    target = d.sketch('Profile', 'XY')
    circle = target.circle((3, 8), r=1)
    target.pierce(circle.center, path)
    assert target.points[circle.center] == pytest.approx((5, 10), abs=1e-6)
    d.extrude('boss', target, 2)
    assert d.volume() == pytest.approx(2*math.pi, rel=1e-6)


def test_helix_crosses_an_offset_sketch_plane():
    d = cc.Design('helix', show=False)
    helix = d.helix('Guide', diameter=10, pitch=10, revolutions=2)
    plane = d.plane('Quarter turn', 'XY', offset=2.5)
    target = d.sketch('Profile', plane)
    p = target.point((1, 4))
    target.pierce(p, helix)
    assert target.points[p] == pytest.approx((0, 5), abs=2e-5)


def test_tangent_contact_and_finite_endpoint_are_valid():
    d = cc.Design('touching', show=False)
    source = d.sketch('Guide', 'XZ')
    circle = source.circle((10, 5), r=5)
    line = source.line((4, 0), (12, 10))
    target = d.sketch('Profile', 'XY')
    a, b = target.point((8, 1)), target.point((3, 1))
    target.pierce(a, source.ref(circle))
    target.pierce(b, source.ref(line))
    assert target.points[a] == pytest.approx((10, 0), abs=1e-6)
    assert target.points[b] == pytest.approx((4, 0), abs=1e-6)


def test_model_edge_uses_persistent_reference_and_tracks_height():
    d = cc.Design('edge', show=False)
    box = d.box('Box', length=10, width=12, height=20)
    edge = d.edges().parallel('Z').first
    plane = d.plane('Middle', 'XY', offset=10)
    target = d.sketch('Profile', plane)
    p = target.point((3, 4))
    target.pierce(p, edge)
    assert target.points[p] == pytest.approx(edge['c'][:2], abs=1e-7)
    stored = target._data()['constraints'][-1]['source']['edges'][0]
    assert isinstance(stored['edge'], dict)
    d.edit(box, height=30)
    assert not d.errors
    assert target.points[p] == pytest.approx(edge['c'][:2], abs=1e-7)


def test_standard_and_constructed_axes():
    d = cc.Design('axes', show=False)
    axis = d.axis('Guide axis', type='two_points', a=(3, 4, -10), b=(3, 4, 10))
    target = d.sketch('Profile', 'XY')
    p, origin = target.point((7, 6)), target.point((8, 9))
    target.pierce(p, axis)
    target.pierce(origin, 'Z')
    assert target.points[p] == pytest.approx((3, 4), abs=1e-7)
    assert target.points[origin] == pytest.approx((0, 0), abs=1e-7)


def test_placed_source_and_target_follow_occurrence_moves():
    d = cc.Design('placed guide', show=False)
    source_part = d.component('guide part', transform={'x': 100, 'y': 50, 'rz': 90})
    source = d.sketch('Guide', 'XZ')
    line = source.line((4, -10), (12, 10))
    d.activate()
    target_part = d.component('profile part', transform={'x': 90, 'y': 40})
    target = d.sketch('Profile', 'XY')
    p = target.point((8, 15))
    target.pierce(p, source.ref(line))
    assert target.points[p] == pytest.approx((10, 18), abs=1e-7)
    d.activate()
    d.move_occurrence(source_part, x=120, y=50, rz=90)
    assert target.points[p] == pytest.approx((30, 18), abs=1e-7)
    d.move_occurrence(target_part, x=100, y=40)
    assert target.points[p] == pytest.approx((20, 18), abs=1e-7)


def test_batch_and_invalid_point_or_forward_source():
    d, source, line, target, point = setup_line()
    with target.batch() as batch:
        second = target.point((2, 2))
        target.pierce(second, source.ref(line))
    assert target.points[batch.id(second)] == pytest.approx((8, 0), abs=1e-7)
    with pytest.raises(cc.OpError, match='point'):
        target.pierce('missing', source.ref(line))
    later = d.sketch('Too late', 'XZ')
    late_line = later.line((4, -10), (12, 10))
    with pytest.raises(cc.OpError, match='precede|before'):
        target.pierce(point, later.ref(late_line))

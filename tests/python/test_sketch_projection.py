"""Linked sketch sources and occurrence-relative projection coordinates."""
import pytest
import cleancad as cc


def made(s, j):
    return [c for c in s.curves if c['id'].startswith(j + '.')]


def ends(s, j):
    c = made(s, j)[0]
    return sorted([list(s.points[c['p0']]), list(s.points[c['p1']])])


def test_sketch_projection_link_undo_and_reopen(tmp_path):
    d = cc.Design('linked sketches', show=False)
    a = d.sketch('source', 'XY')
    line = a.line((3, 4), (18, 4))
    b = d.sketch('target', 'XY')
    j = b.project(a, curves=[line])
    assert ends(b, j) == [[3, 4], [18, 4]]
    ids = [c['id'] for c in made(b, j)]
    a.translate([line], (7, 11))
    assert ends(b, j) == [[10, 15], [25, 15]]
    assert [c['id'] for c in made(b, j)] == ids
    d.undo()
    assert ends(b, j) == [[3, 4], [18, 4]]
    d.redo()
    path = str(tmp_path / 'linked.ccd')
    d.save(path)
    reopened = cc.open(path, show=False)
    assert ends(reopened.sketch_of('target'), j) == [[10, 15], [25, 15]]
    assert reopened.errors == {}


def test_whole_sketch_keeps_curves_construction_and_standalone_points():
    d = cc.Design('whole', show=False)
    a = d.sketch('source', 'XY')
    a.circle((20, 10), r=3)
    line = a.line((0, 0), (8, 0))
    a.construction(line)
    a.point((7, 14))
    b = d.sketch('target', 'XY')
    j = b.project(a)
    cs = made(b, j)
    assert sorted(c['type'] for c in cs) == ['circle', 'line']
    assert next(c for c in cs if c['type'] == 'line')['construction']
    assert not next(c for c in cs if c['type'] == 'circle')['construction']
    assert any(p == (7, 14) for key, p in b.points.items() if key.startswith(j + '.'))
    assert d.errors == {}


def test_projected_closed_sketch_forms_a_usable_profile():
    d = cc.Design('closed sketch', show=False)
    a = d.sketch('source', 'XY')
    a.rect((0, 0), (20, 10))
    b = d.sketch('target', d.plane('above', 'XY', offset=5))
    b.project(a)
    assert len(b.profiles()) == 1
    assert b.profiles()[0]['area'] == pytest.approx(200)
    d.extrude('projected prism', b, 4)
    assert len(d.bodies) == 1
    assert d.errors == {}


def test_selected_points_and_unlinked_curves():
    d = cc.Design('frozen', show=False)
    a = d.sketch('source', 'XY')
    line = a.line((3, 4), (18, 4))
    point = a.point((9, 12))
    b = d.sketch('target', 'XY')
    j = b.project(a, curves=[line], points=[point], linked=False)
    before = b.points
    a.translate([line, point], (20, 30))
    assert b.points == before
    assert len(made(b, j)) == 1
    assert any(p == (9, 12) for key, p in b.points.items() if key.startswith(j + '.'))
    assert d.errors == {}


def test_rotated_source_component_follows_placement():
    d = cc.Design('placed source', show=False)
    part = d.component('part', transform={'x': 100, 'y': 50, 'rz': 90})
    a = d.sketch('source', 'XY')
    line = a.line((2, 3), (12, 3))
    d.activate()
    b = d.sketch('target', 'XY')
    j = b.project(a, curves=[line])
    actual = ends(b, j)
    for p, expected in zip(actual, [[97, 52], [97, 62]]):
        assert p == pytest.approx(expected, abs=1e-7)
    d.move_occurrence(part, x=200, y=50, rz=90)
    assert min(p[0] for p in ends(b, j)) == pytest.approx(197, abs=1e-7)
    assert d.errors == {}


def test_source_and_target_component_relative_coordinates():
    d = cc.Design('two spaces', show=False)
    a = d.sketch('root source', 'XY')
    line = a.line((110, 12), (120, 12))
    d.component('target part', transform={'x': 100, 'y': 10})
    b = d.sketch('target', 'XY')
    j = b.project(a, curves=[line])
    assert ends(b, j) == [[10, 2], [20, 2]]
    assert d.errors == {}


def test_root_body_projected_into_moved_component():
    d = cc.Design('root body into placed sketch', show=False)
    base = d.sketch('base', 'XY')
    base.rect((110, 12), (120, 22))
    d.extrude('root block', base, 8)
    body = d.bodies[0]['id']
    d.component('target part', transform={'x': 100, 'y': 10})
    target = d.sketch('target', 'XY')
    j = target.project(body, outline=True)
    pts = [p for key, p in target.points.items() if key.startswith(j + '.')]
    assert [min(p[i] for p in pts) for i in range(2)] == pytest.approx([10, 2])
    assert [max(p[i] for p in pts) for i in range(2)] == pytest.approx([20, 12])
    assert d.errors == {}


def test_tilted_circle_is_exact_ellipse_and_spline_stays_spline():
    d = cc.Design('exact curves', show=False)
    a = d.sketch('source', 'XY')
    a.circle((20, 0), r=5)
    a.spline((0, 0), (3, 8), (7, -2), (10, 1))
    plane = d.plane('tilted', 'XY', type='angle', angle=45, axis='X')
    b = d.sketch('target', plane)
    j = b.project(a)
    assert sorted(c['type'] for c in made(b, j)) == ['ellipse', 'spline']
    assert d.errors == {}


def test_missing_or_future_sources_are_rejected():
    d = cc.Design('invalid sources', show=False)
    a = d.sketch('earlier', 'XY')
    a.line((0, 0), (10, 0))
    b = d.sketch('later', 'XY')
    b.line((0, 1), (10, 1))
    with pytest.raises(Exception):
        a.project(b)
    with pytest.raises(Exception):
        b.project(a, curves=['missing'])
    with pytest.raises(Exception):
        a.project(a)


def test_explicit_second_occurrence():
    d = cc.Design('copies', show=False)
    first = d.component('source part', transform={'x': 30})
    a = d.sketch('source', 'XY')
    line = a.line((2, 3), (12, 3))
    d.activate()
    second = d.occurrence(first.component, transform={'x': 80})
    b = d.sketch('target', 'XY')
    j = b.project(a.id + '@' + str(second), curves=[line])
    assert ends(b, j) == [[82, 3], [92, 3]]
    assert d.errors == {}

"""Reusable spatial curves and driving/reference finite-length sketch controls."""
import math
import numpy as np
import pytest
import cleancad as cc


def new():
    d = cc.Design('Curve controls', show=False)
    return d, d.sketch('Sketch', 'XY')


def length(s, curve):
    s.path_length(curve, driven=True)
    return s.dimensions[-1]['value']


def test_xyz_points_parameters_plane_history_and_reopen(tmp_path):
    d = cc.Design('XYZ', show=False)
    d.param('rise', '10 mm')
    c = d.curve_through_xyz('Points', [(0, 0, 0), (5, 0, 'rise'), (0, 0, 20)], plane='XZ')
    assert not d.errors, d.errors
    p = np.asarray(c.curves[0]['points'])
    assert np.max(np.abs(p[:, 2])) < 1e-6
    before = c.curves[0]['length']
    d.set(rise=16)
    assert abs(c.curves[0]['length'] - before) > .1
    d.undo()
    assert c.curves[0]['length'] == pytest.approx(before)
    d.redo()
    path = str(tmp_path/'xyz.ccd')
    d.save(path)
    reopened = cc.open(path, show=False)
    assert not reopened.errors
    assert reopened.curve_features == d.curve_features


@pytest.mark.parametrize('interpolation', ['spline', 'polyline'])
def test_closed_xyz_curve_is_reusable(interpolation):
    d = cc.Design('Closed XYZ', show=False)
    c = d.curve_through_xyz('Loop', [(0, 0, 0), (10, 0, 0), (10, 10, 0), (0, 10, 0)],
                            closed=True, interpolation=interpolation)
    d.surface_extrude('Ribbon', c, distance=5, along='Z')
    assert not d.errors, d.errors
    assert len(c.curves) == 1
    if interpolation == 'polyline':
        assert c.curves[0]['length'] == pytest.approx(40)


def test_reference_curve_follows_sketch_points_and_datum():
    d, s = new()
    a, b = s.point((0, 0)), s.point((5, 6))
    axis = d.equation_curve('Axis line', x='0', y='0', z='t', end=20)
    p = d.point('Upper', type='along_path', path=axis.curve, at=1)
    c = d.curve_through_points('Reference', [s.ref(a), s.ref(b), p])
    assert not d.errors, d.errors
    old = c.curves[0]['length']
    s.drag(b, (12, 8))
    assert not d.errors, d.errors
    assert c.curves[0]['length'] > old
    d.pipe('Wire', path=c, diameter=.5)
    assert not d.errors, d.errors


def test_composite_keeps_exact_arcs_and_follows_source():
    d, s = new()
    line = s.line((-10, 0), (0, 0))
    arc = s.arc((0, 5), line.p1, (5, 5))
    c = d.composite_curve('Composite', [s.ref(line), s.ref(arc)])
    assert not d.errors, d.errors
    assert len(c.curves) == 1
    assert c.curves[0]['length'] == pytest.approx(10 + math.pi*2.5, rel=1e-7)
    s.drag(line.p0, (-15, 0))
    assert c.curves[0]['length'] == pytest.approx(15 + math.pi*2.5, rel=1e-6)
    d.pipe('Pipe', path=c, diameter=1)
    assert not d.errors, d.errors


def test_composite_disconnected_input_is_rejected():
    d, s = new()
    a, b = s.line((0, 0), (10, 0)), s.line((20, 0), (30, 0))
    d.composite_curve('Disconnected', [s.ref(a), s.ref(b)])
    assert d.errors and 'chain' in str(d.errors)


@pytest.mark.parametrize('points,closed', [([(0, 0, 0)], False),
    ([(0, 0, 0), (0, 0, 0), (1, 1, 1)], False), ([(0, 0, 0), (1, 1, 1)], True)])
def test_invalid_point_tables_report_errors(points, closed):
    d = cc.Design('Invalid points', show=False)
    d.curve_through_xyz('Curve', points, closed=closed)
    assert d.errors


@pytest.mark.parametrize('kind', ['line', 'circle', 'arc', 'ellipse', 'spline', 'fit_spline', 'conic'])
def test_curve_length_agrees_with_exact_kernel_edge(kind):
    d, s = new()
    if kind == 'line':
        c = s.line((0, 0), (3, 4))
    elif kind == 'circle':
        c = s.circle((10, 10), r=4)
    elif kind == 'arc':
        c = s.arc((0, 0), (5, 0), (0, -5))  # major arc
    elif kind == 'ellipse':
        c = s.ellipse((0, 0), (10, 0), 2)
    elif kind == 'spline':
        c = s.spline((0, 0), (3, 9), (6, -4), (12, 2))
    elif kind == 'fit_spline':
        c = s.fit_spline((0, 0), (3, 9), (6, -4), (12, 2))
    else:
        c = s.conic((0, 0), (10, 0), (5, 10), rho=.65)
    measured = length(s, c)
    exact = d.composite_curve('Exact', [s.ref(c)]).curves[0]['length']
    assert measured == pytest.approx(exact, rel=2e-6, abs=1e-6)
    assert not d.errors, d.errors


@pytest.mark.parametrize('kind', ['arc', 'circle', 'ellipse', 'spline', 'fit_spline', 'conic'])
def test_equal_length_mixed_curve_types_changes_geometry(kind):
    d, s = new()
    fixed = s.line((-20, -10), (10, -10))
    s.fix(fixed)
    if kind == 'arc':
        curve = s.arc((0, 0), (10, 0), (0, 10))
    elif kind == 'circle':
        curve = s.circle((0, 0))
    elif kind == 'ellipse':
        curve = s.ellipse((0, 0), (8, 0), 3)
    elif kind == 'spline':
        curve = s.spline((0, 0), (5, 8), (10, 8), (15, 0))
    elif kind == 'fit_spline':
        curve = s.fit_spline((0, 0), (7, 6), (15, 0))
    else:
        curve = s.conic((0, 0), (15, 0), (7, 10), rho=.5)
    s.equal_length(fixed, curve)
    assert s.status()['solved']
    assert length(s, curve) == pytest.approx(30, abs=2e-6)
    assert not d.errors, d.errors


def test_path_length_drives_sum_and_parameter_history(tmp_path):
    d, s = new()
    a = s.line((0, 0), (10, 0))
    b = s.line(a.p1, (10, 5))
    s.horizontal(a)
    s.vertical(b)
    s.length(a, 10)
    parameter = s.path_length([a, b], 25)
    assert s.dimensions[-1]['value'] == pytest.approx(25)
    assert s.points[b.p1][1] == pytest.approx(15)
    d.set(**{parameter: 30})
    assert s.dimensions[-1]['value'] == pytest.approx(30)
    d.undo()
    assert s.dimensions[-1]['value'] == pytest.approx(25)
    d.redo()
    path = str(tmp_path/'length.ccd')
    d.save(path)
    reopened = cc.open(path, show=False)
    assert reopened.sketch_of('Sketch').dimensions[-1]['value'] == pytest.approx(30)


def test_incompatible_length_is_refused_atomically():
    d, s = new()
    a = s.line((0, 0), (10, 0))
    s.fix(a)
    before = s._data()
    with pytest.raises(cc.OpError):
        s.path_length(a, 20)
    assert s._data() == before


def test_equal_radius_still_differs_from_equal_curve_length():
    d, s = new()
    circle = s.circle((20, 0), r=5)
    arc = s.arc((0, 0), (5, 0), (0, 5))
    s.equal(circle, arc)
    assert length(s, circle) == pytest.approx(4*length(s, arc), rel=1e-6)


@pytest.mark.parametrize('fit', [False, True])
def test_perpendicular_to_spline_endpoint(fit):
    d, s = new()
    line = s.line((-10, 0), (0, 0))
    s.fix(line)
    curve = (s.fit_spline(line.p1, (5, 8), (12, 10), start_handle=(3, 5)) if fit else
             s.spline(line.p1, (3, 5), (7, 8), (12, 10)))
    s.perpendicular(line, curve)
    assert not d.errors, d.errors
    tangent = s.points[curve.handle0 if fit else curve.points[1]]
    assert tangent[0] == pytest.approx(0, abs=1e-7)
    assert tangent[1] > 0


def test_surface_closed_option_adds_last_span():
    d = cc.Design('Closed surface', show=False)
    sections = [d.curve_through_xyz('Section%d' % i, [(x, y, -2), (x, y, 2)])
                for i, (x, y) in enumerate([(10, 0), (0, 10), (-10, 0), (0, -10)])]
    d.surface_loft('Open', sections, ruled=True)
    d.surface_loft('Closed', sections, ruled=True, closed=True)
    assert not d.errors, d.errors
    a, b = d.bodies[-2:]
    assert b['area'] == pytest.approx(a['area']*4/3, rel=1e-6)
    assert abs(d.distance(np.array([[5., -5., 0.]]), b['id'])['distance'][0]) < 1e-6


def test_guided_loft_with_three_sections_and_composite_guides():
    d = cc.Design('Composite guides', show=False)
    sections = []
    for i in range(3):
        p = 'XY' if not i else d.plane('P%d' % i, base='XY', offset=10*i)
        s = d.sketch('S%d' % i, p)
        s.circle((0, 0), r=5)
        sections.append(s)
    a = d.curve_through_xyz('Guide A', [(5, 0, 0), (7, 0, 5), (5, 0, 10), (7, 0, 15), (5, 0, 20)])
    b = d.curve_through_xyz('Guide B', [(-5, 0, 0), (-7, 0, 5), (-5, 0, 10), (-7, 0, 15), (-5, 0, 20)])
    d.loft('Loft', sections, guides=[a, b])
    assert not d.errors, d.errors
    assert d.volume() > math.pi*25*20

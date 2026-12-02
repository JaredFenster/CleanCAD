"""Every guide affects the B-rep; invalid networks never silently drop inputs."""
import math
import numpy as np
import pytest
import cleancad as cc


def profiles(d, n=2):
    result = []
    for i in range(n):
        plane = 'XY' if not i else d.plane('Plane%d' % i, base='XY', offset=20*i/(n-1))
        s = d.sketch('Section%d' % i, plane)
        s.circle((0, 0), r=5)
        result.append(s)
    return result


def guide(d, angle, bulge=2, name='Guide'):
    # Middle station (when present) has radius 5 too.
    radius = '5+%g*sin(pi*t/20)' % bulge
    return d.equation_curve(name, x='(%s)*%g' % (radius, math.cos(angle)),
                           y='(%s)*%g' % (radius, math.sin(angle)), z='t', end=20)


def assert_guides_on_body(d, guides, body):
    for g in guides:
        points = np.asarray([p for c in g.curves for p in c['points']])
        result = d.distance(points, body)
        assert np.max(np.abs(result['distance'])) < 0.011, result


@pytest.mark.parametrize('surface', [False, True])
@pytest.mark.parametrize('count', [1, 2, 3])
def test_all_guides_constrain_solid_and_surface(surface, count):
    d = cc.Design('Guided loft', show=False)
    sections = profiles(d)
    guides = [guide(d, 2*math.pi*k/count, 1+k, 'Guide%d' % k) for k in range(count)]
    result = (d.surface_loft if surface else d.loft)('Loft', sections=sections, guides=guides)
    assert not d.errors, d.errors
    assert result.status == 'ok', result
    body = d.bodies[-1]['id']
    assert_guides_on_body(d, guides, body)
    if not surface:
        if count == 1:
            # The implicit opposite rail is an exact translation of this rail.
            # A circular section bends sideways without inflating its volume.
            assert d.volume() == pytest.approx(math.pi*25*20, rel=1e-4)
        else:
            assert d.volume() > math.pi*25*20
    else:
        assert d.bodies[-1]['kind'] == 'surface'


def test_second_guide_changes_shape_and_rebuilds_through_history(tmp_path):
    d = cc.Design('Guide association', show=False)
    sections = profiles(d)
    a, b = guide(d, 0, 1, 'A'), guide(d, math.pi, 1, 'B')
    d.loft('Loft', sections, guides=[a, b])
    assert not d.errors, d.errors
    volume = d.volume()
    d.edit('B', x='-(5+4*sin(pi*t/20))')
    assert not d.errors, d.errors
    changed = d.volume()
    assert changed > volume*1.05
    assert_guides_on_body(d, [a, b], d.bodies[-1]['id'])
    d.undo()
    assert d.volume() == pytest.approx(volume, rel=1e-6)
    d.redo()
    path = str(tmp_path/'guided.ccd')
    d.save(path)
    reopened = cc.open(path, show=False)
    assert not reopened.errors
    assert reopened.volume() == pytest.approx(changed, rel=1e-6)


def test_missing_intersection_reports_guide_and_section():
    d = cc.Design('Missing intersection', show=False)
    sections = profiles(d)
    bad = d.equation_curve('Miss', x='7', y='0', z='t', end=20)
    d.loft('Loft', sections, guides=[bad])
    assert d.errors
    assert 'Guide 1, section 1' in str(d.errors)


def test_rails_alias_uses_every_rail():
    d = cc.Design('Rails alias', show=False)
    sections = profiles(d)
    a, b = guide(d, 0, 1, 'A'), guide(d, math.pi, 2, 'B')
    d.loft('Loft', sections, rails=[a, b])
    assert not d.errors, d.errors
    assert_guides_on_body(d, [a, b], d.bodies[-1]['id'])


def test_open_surface_guides_and_multi_edge_sections():
    d = cc.Design('Open guided surface', show=False)
    a = d.sketch('A', 'XY')
    a.polyline((-5, 0), (0, 1), (5, 0))
    p = d.plane('Top', base='XY', offset=20)
    b = d.sketch('B', p)
    b.polyline((-5, 0), (0, 1), (5, 0))
    left = d.equation_curve('Left', x='-5-sin(pi*t/20)', y='0', z='t', end=20)
    right = d.equation_curve('Right', x='5+2*sin(pi*t/20)', y='0', z='t', end=20)
    d.surface_loft('Loft', [a, b], guides=[left, right])
    assert not d.errors, d.errors
    assert_guides_on_body(d, [left, right], d.bodies[-1]['id'])


def test_guides_with_centerline_are_explicitly_rejected():
    d = cc.Design('Conflicting controls', show=False)
    sections = profiles(d)
    g = guide(d, 0)
    path = d.equation_curve('Center', x='0', y='0', z='t', end=20)
    d.loft('Loft', sections, guides=[g], centerline=path)
    assert d.errors and 'centerline' in str(d.errors)


def test_surface_centerline_accepts_complete_chain():
    d = cc.Design('Surface centerline', show=False)
    sections = profiles(d)
    path = d.sketch('Spine', 'XZ')
    lines = path.polyline((0, 0), (0, 10), (0, 20))
    d.surface_loft('Loft', sections, centerline=path)
    assert not d.errors, d.errors
    assert d.bodies[-1]['kind'] == 'surface'


def test_hole_count_mismatch_is_not_silently_filled():
    d = cc.Design('Hole mismatch', show=False)
    sections = profiles(d)
    sections[0].circle((0, 0), r=2)
    d.loft('Loft', sections)
    assert d.errors and 'hole counts' in str(d.errors)


def test_guided_loft_retains_profile_holes():
    d = cc.Design('Guided annulus', show=False)
    sections = profiles(d)
    for s in sections:
        s.circle((0, 0), r=2)
    g = guide(d, 0)
    d.loft('Loft', sections, guides=[g])
    assert not d.errors, d.errors
    gap = d.distance(np.array([[0., 0., 10.]]), d.bodies[-1]['id'])['distance'][0]
    assert gap == pytest.approx(2, abs=1e-5)


def test_crossing_guides_are_rejected():
    d = cc.Design('Crossing guides', show=False)
    sections = profiles(d)
    a = d.curve_through_xyz('A', [(5, 0, 0), (0, 0, 10), (5, 0, 20)])
    b = d.curve_through_xyz('B', [(-5, 0, 0), (0, 0, 10), (-5, 0, 20)])
    d.loft('Loft', sections, guides=[a, b])
    assert d.errors and 'intersect or overlap' in str(d.errors)


def test_single_sketch_curve_tuple_is_one_guide():
    d = cc.Design('Tuple guide', show=False)
    sections = profiles(d)
    s = d.sketch('Guide', 'XZ')
    curve = s.fit_spline((5, 0), (7, 10), (5, 20))
    d.loft('Loft', sections, guides=(s, curve))
    assert not d.errors, d.errors
    assert d.volume() == pytest.approx(math.pi*25*20, rel=1e-4)
    assert np.max(np.abs(d.distance([(5, 0, 0), (7, 0, 10), (5, 0, 20)],
                                    d.bodies[-1]['id'])['distance'])) < 0.011


@pytest.mark.parametrize('reverse', [False, True])
@pytest.mark.parametrize('top_width', [10, 15])
@pytest.mark.parametrize('guide_x', [-5, 0])
def test_single_bent_guide_does_not_collide_with_generated_boundary(reverse, top_width, guide_x):
    d = cc.Design('Bent guide with open sections', show=False)
    a = d.sketch('A', 'XY'); a.line((-5, 0), (5, 0))
    p = d.plane('Top', base='XY', offset=20)
    b = d.sketch('B', p)
    ends = [(-5, 0), (-5+top_width, 0)]
    b.line(*(ends[::-1] if reverse else ends))
    # Crosses the old straight implicit boundary, but never a user guide.
    g = d.equation_curve('Bending guide', x='%g+12*sin(pi*t/20)' % guide_x, y='0', z='t', end=20)
    d.surface_loft('Loft', [a, b], guides=[g])
    assert not d.errors, d.errors
    assert_guides_on_body(d, [g], d.bodies[-1]['id'])


@pytest.mark.parametrize('surface', [False, True])
def test_single_bent_guide_moves_implicit_closed_section_seam(surface):
    d = cc.Design('Bent guide on closed sections', show=False)
    sections = profiles(d)
    g = d.equation_curve('Bending guide', x='5-12*sin(pi*t/20)', y='0', z='t', end=20)
    (d.surface_loft if surface else d.loft)('Loft', sections, guides=[g])
    assert not d.errors, d.errors
    assert_guides_on_body(d, [g], d.bodies[-1]['id'])


def test_multi_segment_guide_keeps_tangent_join_and_bend():
    d = cc.Design('Segmented guide', show=False)
    sections = profiles(d)
    # Two halves of a smooth guide, selected as one chain; they meet tangentially.
    a = d.equation_curve('Lower', x='5-12*sin(pi*t/20)', y='0', z='t', end=10)
    b = d.equation_curve('Upper', x='5-12*sin(pi*t/20)', y='0', z='t', start=10, end=20)
    d.loft('Loft', sections, guides=[[a.ref(), b.ref()]])
    assert not d.errors, d.errors
    assert_guides_on_body(d, [a, b], d.bodies[-1]['id'])

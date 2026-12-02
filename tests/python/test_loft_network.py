"""Shape-flow invariants for guided lofts, including downstream solid operations."""
import math
import numpy as np
import pytest
import cleancad as cc


def bent_skin(middle=False):
    d = cc.Design('Circular skin around a bend', show=False)
    sections = []
    for i, z in enumerate([0, 10, 20] if middle else [0, 20]):
        plane = 'XY' if not z else d.plane('Plane%d' % i, base='XY', offset=z)
        s = d.sketch('Section%d' % i, plane)
        x = 3 * math.sin(math.pi * z / 20)
        arc = s.arc((x, 0), (x + 5, 0), (x - 5, 0))
        sections.append([s.ref(arc)])
    rails = [d.equation_curve('Guide%d' % i, x='%g+3*sin(pi*t/20)' % x, y='0', z='t', end=20)
             for i, x in enumerate([5, -5])]
    d.surface_loft('Skin', sections, guides=rails, guide_tolerance=0.005)
    assert not d.errors, d.errors
    return d


@pytest.mark.parametrize('middle', [False, True])
def test_guided_skin_preserves_cross_section_radius(middle):
    d = bent_skin(middle)
    # A translated circular section should remain circular everywhere through
    # the bend, not just where a user happened to add section sketches.
    points = [(3 * math.sin(math.pi * z / 20) + 5 * math.cos(a), 5 * math.sin(a), z)
              for z in np.linspace(1, 19, 13) for a in np.linspace(0.05, math.pi - 0.05, 17)]
    distances = d.distance(points, 'Body1')['distance']
    assert np.max(np.abs(distances)) < 0.006


def test_guided_skin_thickens_and_round_trips(tmp_path):
    d = bent_skin()
    d.thicken('Wall', d.faces('Body1'), 0.4)
    assert not d.errors, d.errors
    solids = [b for b in d.bodies if b['kind'] == 'solid']
    assert len(solids) == 1
    volume = solids[0]['volume']
    assert volume > 100
    path = str(tmp_path / 'skin.ccd')
    d.save(path)
    reopened = cc.open(path, show=False)
    assert not reopened.errors, reopened.errors
    assert [b for b in reopened.bodies if b['kind'] == 'solid'][0]['volume'] == pytest.approx(volume, rel=1e-6)
    d.undo()
    assert not [b for b in d.bodies if b['kind'] == 'solid']
    d.redo()
    assert not d.errors, d.errors

"""Surface labels and the transition from stitched sheets to editable solids."""
import cleancad as cc
import pytest

from test_surface_tab import box_of_patches


def closed_patches():
    d, bottom, top = box_of_patches()
    for name, sketch in [('Bottom', bottom), ('Top', top)]:
        d.patch(name, [sketch.ref(c['id']) for c in sketch.curves if not c.get('builtin')][:4])
    assert not d.errors, d.errors
    return d


def test_surface_names_and_legacy_references_survive_save(tmp_path):
    d = closed_patches()
    assert [b['name'] for b in d.bodies] == ['Surface%d' % n for n in range(1, 7)]
    assert d.body('Body1')['id'] == d.body('Surface1')['id']
    assert len(d.faces('Surface1')) == len(d.faces('Body1')) == 1
    d.rename_body('Surface2', 'Outer skin')
    d.save(str(tmp_path / 'surfaces.ccd'))
    e = cc.open(str(tmp_path / 'surfaces.ccd'), show=False)
    assert e.body('Surface1')['kind'] == 'surface'
    assert e.body('Outer skin')['kind'] == 'surface'
    with pytest.raises(KeyError):
        e.body('Body2')  # explicit names take precedence over generated aliases


@pytest.mark.parametrize('operation', ['fillet', 'chamfer', 'extrude'])
def test_patched_stitched_solid_accepts_solid_tools(operation):
    d = closed_patches()
    first_id = d.bodies[0]['id']
    d.stitch('Stitch', [b['name'] for b in d.bodies])
    assert not d.errors, d.errors
    assert d.bodies[0]['id'] == first_id
    assert d.body('Body1')['kind'] == 'solid'
    assert d.volume() == pytest.approx(1000)
    if operation == 'extrude':
        d.extrude('Modify solid', faces=[d.faces('Body1').normal('+Z').first], distance=2, op='join')
        assert d.volume() == pytest.approx(1200)
    else:
        edge = d.edges('Body1').parallel('Z').first
        getattr(d, operation)('Modify solid', [edge], 1)
        assert 900 < d.volume() < 1000
    assert not d.errors, d.errors
    d.undo()
    d.undo()
    assert len(d.bodies) == 6 and all(b['kind'] == 'surface' for b in d.bodies)
    assert d.bodies[0]['name'] == 'Surface1'
    d.redo()
    assert d.body('Body1')['kind'] == 'solid'


def test_disconnected_sheet_is_not_part_of_a_stitched_solid(tmp_path):
    d = closed_patches()
    s = d.sketch('Loose sketch', 'XY')
    line = s.line((30, 0), (40, 0))
    d.surface_extrude('Loose sheet', [s.ref(line)], 10)
    loose = d.bodies[-1]['id']
    d.rename_body(loose, 'Loose skin')
    # Selecting the loose sheet first must not turn its identity/name into the box.
    d.stitch('Stitch', [loose] + [b['id'] for b in d.bodies if b['id'] != loose])
    assert len(d.bodies) == 2
    solid = next(b for b in d.bodies if b['kind'] == 'solid')
    sheet = next(b for b in d.bodies if b['kind'] == 'surface')
    assert solid['volume'] == pytest.approx(1000)
    assert solid['faces'] == 6 and sheet['faces'] == 1
    assert sheet['area'] == pytest.approx(100)
    assert sheet['id'] == loose and sheet['name'] == 'Loose skin'
    d.fillet('Solid fillet', [d.edges(solid['id']).parallel('Z').first], 1)
    assert 'Solid fillet' not in d.errors, d.errors
    d.save(str(tmp_path / 'mixed.ccd'))
    e = cc.open(str(tmp_path / 'mixed.ccd'), show=False)
    assert sorted(b['kind'] for b in e.bodies) == ['solid', 'surface']


def test_open_stitch_stays_surface_and_explains_missing_volume():
    d, _, _ = box_of_patches()
    d.stitch('Stitch', [b['name'] for b in d.bodies])
    assert len(d.bodies) == 1 and d.body('Surface1')['kind'] == 'surface'
    assert d.volume() == 0
    assert 'open boundaries' in str(d.errors)
    d.fillet('Fillet', [d.edges('Surface1').first], 1)
    assert 'surface' in str(d.errors['Fillet']).lower()


def test_cylinder_seam_stitches_to_a_solid():
    d = cc.Design('Cylinder patches', show=False)
    s = d.sketch('Base', 'XY')
    circle = s.circle((0, 0), r=5)
    d.surface_extrude('Wall', [s.ref(circle)], 10)
    d.patch('Bottom', [s.ref(circle)])
    p = d.plane('Top plane', base='XY', offset=10)
    t = d.sketch('Top sketch', p)
    top = t.circle((0, 0), r=5)
    d.patch('Top', [t.ref(top)])
    d.stitch('Stitch', [b['name'] for b in d.bodies])
    assert not d.errors, d.errors
    assert d.body('Body1')['kind'] == 'solid'
    assert d.volume() == pytest.approx(250 * 3.141592653589793, rel=1e-5)


def test_custom_name_is_kept_when_stitch_makes_solid():
    d = closed_patches()
    d.rename_body('Surface1', 'Housing')
    d.stitch('Stitch', [b['id'] for b in d.bodies])
    assert d.body('Housing')['kind'] == 'solid'
    assert not d.errors, d.errors


def test_disconnected_closed_regions_are_separate_bodies():
    d = cc.Design('Two stitched boxes', show=False)
    d.box('A', 10, 10, 10)
    d.box('B', 10, 10, 10, center=(30, 0))
    original_ids = {b['id'] for b in d.bodies}
    d.unstitch('Sheets', [b['id'] for b in d.bodies])
    assert len(d.bodies) == 12
    d.stitch('Stitch', [b['id'] for b in d.bodies])
    assert not d.errors, d.errors
    assert len(d.bodies) == 2 and {b['id'] for b in d.bodies} == original_ids
    assert all(b['kind'] == 'solid' and b['solids'] == 1 and b['faces'] == 6 for b in d.bodies)
    assert d.volume() == pytest.approx(2000)

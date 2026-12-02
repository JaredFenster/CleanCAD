"""Geometry, association, failure recovery and persistence for the twenty engineering tools."""
import math
import numpy as np
import pytest
import cleancad as cc


def design():
    return cc.Design("Engineering tools", show=False)


def plate():
    d = design()
    d.box("Plate", length=40, width=30, height=2)
    return d, d.faces().normal("+Z").first


def ok(d):
    assert not d.errors, d.errors


def samples(curve):
    return np.asarray([p for c in curve.curves for p in c["points"]])


def test_equation_curve_exact_line_and_downstream_pipe():
    d = design()
    c = d.equation_curve("Line", x="t", y="2*t", z="3*t", end=10)
    ok(d)
    p = samples(c)
    assert np.max(np.abs(p[:, 1] - 2*p[:, 0])) < 1e-6
    assert c.curves[0]["length"] == pytest.approx(math.sqrt(14)*10, rel=1e-6)
    d.pipe("Pipe", path=c, diameter=1)
    ok(d)
    assert d.volume() == pytest.approx(math.pi/4*math.sqrt(14)*10, rel=1e-5)


def test_equation_parameter_edit_and_save(tmp_path):
    d = design()
    d.param("radius", "10 mm")
    c = d.equation_curve("Spiral", x="radius*cos(t)", y="radius*sin(t)", z="2*t", end=6)
    ok(d)
    assert np.max(np.abs(np.linalg.norm(samples(c)[:, :2], axis=1)-10)) < 0.02
    d.set(radius="12 mm")
    ok(d)
    assert np.max(np.abs(np.linalg.norm(samples(c)[:, :2], axis=1)-12)) < 0.02
    path = str(tmp_path / "equation.ccd")
    d.save(path)
    restored = cc.open(path, show=False)
    ok(restored)
    assert restored.curve_features == d.curve_features


def test_equation_rejects_singularity():
    d = design()
    d.equation_curve("Singular", x="1/t", start=-1, end=1)
    assert d.errors


def test_surface_intersection_is_three_dimensional():
    d = design()
    a = d.sketch("A", "XY"); line_a = a.line((-10, 0), (10, 0))
    d.surface_extrude("A surface", curves=[a.ref(line_a)], distance=20)
    first = d.faces().first
    b = d.sketch("B", "XY"); line_b = b.line((0, -10), (0, 10))
    d.surface_extrude("B surface", curves=[b.ref(line_b)], distance=20)
    second = list(d.faces())[-1]
    c = d.intersection_curve("Intersection", faces=first, tools=second)
    ok(d)
    p = samples(c)
    assert np.max(np.abs(p[:, :2])) < 1e-6
    assert np.ptp(p[:, 2]) == pytest.approx(20)


def test_face_curves_are_trimmed_to_face():
    d, face = plate()
    c = d.face_curves("Grid", face=face, u_count=3, v_count=2)
    ok(d)
    assert len(c.curves) == 5
    assert np.max(np.abs(samples(c)[:, 2]-2)) < 1e-6
    assert d.volume() == pytest.approx(2400)


def test_spline_stays_on_cylinder():
    d = design(); d.cylinder("Tube", diameter=20, height=30)
    c = d.spline_on_surface("Seam", face=d.faces().type("cylinder").first,
                            points=[(.1, .2), (.3, .8), (.7, .5)])
    ok(d)
    p = samples(c)
    assert np.max(np.abs(np.hypot(p[:, 0], p[:, 1])-10)) < .02


def test_geodesic_offset_on_plane():
    d, face = plate()
    s = d.sketch("Centerline", face); line = s.line((-8, 0), (8, 0))
    c = d.offset_on_surface("Offset", face=face, curves=[s.ref(line)], distance=3)
    ok(d)
    p = samples(c)
    assert np.max(np.abs(p[:, 2]-2)) < .01
    assert np.max(np.abs(np.abs(p[:, 1])-3)) < .01


def test_table_pattern_positions_and_duplicates():
    d = design(); d.box("Seed", length=2, width=2, height=2)
    d.table_pattern("Coordinates", bodies=[d.bodies[0]], anchor=(0, 0, 0), positions=[(10, 0), (10, 0), (0, 10)])
    ok(d)
    assert len(d.bodies) == 3
    assert d.volume() == pytest.approx(24)


def test_sketch_pattern_uses_live_points():
    d = design(); d.box("Seed", length=2, width=2, height=2)
    seed = d.bodies[0]
    s = d.sketch("Locations", "XY"); s.point((10, 0)); s.point((0, 10))
    d.sketch_pattern("Points", sketch=s, bodies=[seed], anchor=(0, 0, 0))
    ok(d)
    assert len(d.bodies) == 3
    s.point((10, 10))
    ok(d)
    assert len(d.bodies) == 4


def test_fill_pattern_keeps_inside_margin():
    d, top = plate()
    d.cylinder("Seed", plane=top, diameter=1, height=1)
    d.fill_pattern("Fill", boundary=top, bodies=[d.bodies[-1]], spacing=8, margin=2)
    ok(d)
    assert len(d.bodies) > 5
    for body in d.bodies[2:]:
        lo, hi = body["bbox"]
        assert lo[0] >= -18 and hi[0] <= 18
        assert lo[1] >= -13 and hi[1] <= 13


def test_variable_pattern_rebuilds_dimensions_without_changing_seed():
    d = design(); seed = d.box("Seed", length=2, width=2, height=2)
    d.variable_pattern("Vary height", feature=seed, parameter="height", instances=[[10, 0, 0, 4], [20, 0, 0, 6]])
    ok(d)
    assert len(d.bodies) == 3
    assert d.volume() == pytest.approx(4*(2+4+6))


def test_boundary_surface_two_curve_directions():
    d = design(); s = d.sketch("Network", "XY")
    a = s.line((0, 0), (10, 0)); b = s.line((0, 10), (10, 10))
    c = s.line((0, 0), (0, 10)); e = s.line((10, 0), (10, 10))
    d.boundary_surface("Boundary", direction1=[s.ref(a), s.ref(b)], direction2=[s.ref(c), s.ref(e)])
    ok(d)
    assert len(d.bodies) == 1
    assert d.bodies[0]["area"] == pytest.approx(100, rel=.01)


def test_ruled_surface_vector_has_expected_area():
    d = design(); s = d.sketch("Edge", "XY"); edge = s.line((0, 0), (10, 0))
    d.ruled_surface("Ruled", curves=[s.ref(edge)], mode="vector", direction="Z", distance=5)
    ok(d)
    assert d.bodies[0]["area"] == pytest.approx(50, rel=.001)


def test_flatten_plane_preserves_area():
    d, top = plate()
    d.surface_flatten("Flat", face=top)
    ok(d)
    assert d.bodies[-1]["area"] == pytest.approx(1200, rel=.001)


@pytest.mark.parametrize("method", ["freeform", "dome"])
def test_face_shaping_preserves_solid_and_increases_volume(method):
    d, top = plate()
    if method == "dome": d.dome("Crown", face=top, height=3)
    else: d.freeform("Grip", face=top, controls=[[.5, .5, 0, 0, 3]], continuity="position")
    ok(d)
    assert len(d.bodies) == 1
    assert d.volume() > 2400


@pytest.mark.parametrize("mode,kwargs,volume", [
    ("stretch", {"amount": 5}, 600),
    ("taper", {"factor": .5}, 280),
    ("bend", {"angle": 30}, 480),
    ("twist", {"angle": 30}, 480),
])
def test_flex_valid_solid_and_volume(mode, kwargs, volume):
    d = design(); d.box("Bar", length=4, width=6, height=20)
    d.flex("Flex", bodies=d.bodies, mode=mode, start=0, end=20, tolerance=.02, **kwargs)
    ok(d)
    assert len(d.bodies) == 1
    assert d.volume() == pytest.approx(volume, rel=.02)


def test_indent_clearance():
    d = design(); d.box("Target", length=20, width=20, height=5); target = d.bodies[0]
    d.cylinder("Tool", diameter=4, height=8); tool = d.bodies[-1]
    d.indent("Recess", target=target, tools=[tool], clearance=1)
    ok(d)
    assert d.bodies[0]["volume"] == pytest.approx(2000-math.pi*9*5, rel=.005)


def test_mounting_boss_and_snap_hook():
    for method in ["mounting_boss", "snap_hook"]:
        d, top = plate()
        getattr(d, method)("Fastener", plane=top)
        ok(d)
        assert len(d.bodies) == 1
        assert d.volume() > 2400


def test_lip_on_plate():
    d, top = plate(); body = d.bodies[0]
    s = d.sketch("Rim", top); lines = s.rect((-15, -10), (15, 10))
    d.lip_groove("Lip", curves=[s.ref(c["id"]) for c in s.curves], lip_body=body, width=1, height=2)
    ok(d)
    assert len(d.bodies) == 1
    assert d.volume() > 2400


def test_vent_open_area_matches_removed_volume():
    d, top = plate()
    d.vent("Grille", boundary=top, depth=2, ribs=3, spars=2)
    ok(d)
    details = d.info()["timeline"][-1]["details"]
    assert 0 < details["open_fraction"] < 1
    assert 2400-d.volume() == pytest.approx(details["open_area_mm2"]*2, rel=.001)


def test_pattern_save_undo_redo(tmp_path):
    d = design(); d.box("Seed", length=2, width=2, height=2)
    d.table_pattern("Pattern", bodies=d.bodies, positions=[(10, 0, 1), (20, 0, 1)])
    ok(d); assert len(d.bodies) == 3
    d.undo(); assert len(d.bodies) == 1
    d.redo(); assert len(d.bodies) == 3
    path = str(tmp_path / "patterns.ccd"); d.save(path)
    restored = cc.open(path, show=False); ok(restored)
    assert restored.volume() == pytest.approx(24)


def test_equation_trigonometry_uses_radians_and_closed_curves():
    d = design()
    c = d.equation_curve("Circle", x="10*cos(t)", y="10*sin(t)", end="2*pi")
    ok(d)
    assert c.curves[0]["length"] == pytest.approx(20*math.pi, rel=1e-4)
    p = samples(c)
    assert np.ptp(p[:, 0]) > 19.9 and np.ptp(p[:, 1]) > 19.9


def test_geodesic_offset_on_cylinder_measures_surface_distance():
    d = design(); d.cylinder("Cylinder", diameter=20, height=30)
    face = d.faces().type("cylinder").first
    meridian = d.face_curves("Meridian", face=face, u_count=1, v_count=0)
    offset = d.offset_on_surface("Seam margin", face=face, curves=meridian, distance=3)
    ok(d)
    a, b = samples(meridian), samples(offset)
    da = math.atan2(a[0, 1], a[0, 0]); db = math.atan2(b[0, 1], b[0, 0])
    angle = math.atan2(math.sin(db-da), math.cos(db-da))
    assert abs(angle)*10 == pytest.approx(3, abs=.01)
    assert np.max(np.abs(np.linalg.norm(b[:, :2], axis=1)-10)) < .01


def test_cylinder_flatten_area_and_distortion_readout():
    d = design(); d.cylinder("Cylinder", diameter=20, height=30)
    d.surface_flatten("Label", face=d.faces().type("cylinder").first, tolerance=.05)
    ok(d)
    assert d.bodies[-1]["area"] == pytest.approx(20*math.pi*30, rel=.02)
    assert d.info()["timeline"][-1]["details"]["maximum_edge_strain"] < .03


def test_freeform_tangent_boundary():
    d, top = plate()
    d.freeform("Smooth grip", face=top, controls=[[.5, .5, 0, 0, 2]], continuity="tangent")
    ok(d)
    assert d.volume() > 2400


def test_matched_lip_and_groove():
    d, top = plate(); lower = d.bodies[0]
    d.box("Lid", plane=top, length=40, width=30, height=3); lid=d.bodies[-1]
    s=d.sketch("Rim", top); s.rect((-15,-10),(15,10))
    d.lip_groove("Match", curves=[s.ref(c["id"]) for c in s.curves], lip_body=lower, groove_body=lid, width=1, height=2, clearance=.2)
    ok(d)
    assert len(d.bodies)==2
    assert d.bodies[0]["volume"]>2400
    assert d.bodies[1]["volume"]<3600


def test_variable_pattern_regenerates_hole_sizes():
    d, top = plate()
    seed = d.hole("Seed hole", face=top, at=[(-10, 0, 2)], diameter=2, depth=2, tip="flat")
    d.variable_pattern("Hole sizes", feature=seed, parameter="diameter", instances=[[10, 0, 0, 4], [20, 0, 0, 6]])
    ok(d)
    assert len(d.bodies) == 1
    assert d.volume() == pytest.approx(2400 - math.pi*(1+4+9)*2, rel=1e-5)


def test_variable_cut_extrude_uses_each_depth_and_updates():
    d, top = plate()
    s = d.sketch("Pocket", top); s.rect((-12, -1), (-8, 1))
    seed = d.extrude("Seed pocket", s, distance=-.5, op="cut")
    d.variable_pattern("Pocket depths", feature=seed, instances=[[10, 0, 0, -1], [20, 0, 0, -1.5]])
    ok(d)
    assert d.volume() == pytest.approx(2400 - 8*(.5+1+1.5))
    d.edit("Seed pocket", distance=-.25)
    ok(d)
    assert d.volume() == pytest.approx(2400 - 8*(.25+1+1.5))


@pytest.mark.parametrize("method", ["flex", "freeform", "dome"])
def test_reshape_retains_face_names_for_downstream_features(method):
    d, top = plate()
    original_names = {n for f in d.faces() for n in f["names"]}
    if method == "flex":
        d.flex("Reshape", bodies=d.bodies, mode="stretch", start=0, end=2, amount=1)
    elif method == "freeform":
        d.freeform("Reshape", face=top, controls=[[.5, .5, 0, 0, 1]])
    else:
        d.dome("Reshape", face=top, height=1)
    ok(d)
    assert {n for f in d.faces() for n in f["names"]} == original_names
    # The face reference captured before deformation still identifies the reshaped top.
    d.face_curves("Downstream", face=top, u_count=2, v_count=2)
    ok(d)
    assert len(d.curve_features[0]["curves"]) == 4


def test_invalid_freeform_keeps_original_body():
    d, top = plate()
    d.freeform("Outside control", face=top, controls=[[1.2, .5, 0, 0, 2]])
    assert d.errors
    assert d.volume() == pytest.approx(2400)


def test_table_csv_with_unit_expressions(tmp_path):
    d = design(); d.box("Seed", length=2, width=2, height=2)
    d.param("pitch", "10 mm")
    path = tmp_path / "positions.csv"
    path.write_text("pitch,0 mm,1 mm\n2*pitch,5 mm,1 mm\n", encoding="utf-8")
    d.table_pattern("CSV", bodies=d.bodies, positions=path)
    ok(d)
    assert len(d.bodies) == 3
    assert d.volume() == pytest.approx(24)


def test_snap_hook_receiver_remains_a_separate_part():
    d, top = plate()
    d.box("Receiver", length=12, width=8, height=4)
    receiver = d.bodies[-1]
    d.move_body("Place receiver", bodies=[receiver], z=11)
    d.snap_hook("Matched snap", plane=top, height=12, receiver=receiver, clearance=.2)
    ok(d)
    assert len(d.bodies) == 2
    assert d.bodies[0]["volume"] > 2400
    assert d.bodies[1]["volume"] < 12*8*4


@pytest.mark.parametrize("mode", ["normal", "tangent", "tapered"])
def test_ruled_surface_support_directions(mode):
    d, top = plate()
    s = d.sketch("Edge", top); edge = s.line((-5, 0), (5, 0))
    d.ruled_surface("Extension", curves=[s.ref(edge)], face=top, mode=mode, direction="Z", angle=30, distance=5)
    ok(d)
    assert d.bodies[-1]["area"] == pytest.approx(50, rel=.001)


def test_boundary_surface_tangent_support_faces():
    d, top = plate()
    a = list(d.edges().parallel("X").where(lambda e: abs(e["c"][2]-2)<1e-6))
    b = list(d.edges().parallel("Y").where(lambda e: abs(e["c"][2]-2)<1e-6))
    d.boundary_surface("Supported", direction1=a, direction2=b, supports=[top]*4, continuity="tangent")
    ok(d)
    assert d.bodies[-1]["area"] == pytest.approx(1200, rel=.001)


def test_sketch_pattern_selected_points_follow_source_parameter():
    d = design(); d.box("Seed", length=2, width=2, height=2)
    seed = d.bodies[0]
    d.param("pitch", "10 mm")
    s = d.sketch("Points", "XY"); point = s.point(("pitch", 0))
    d.sketch_pattern("Selected", points=[s.ref(point)], bodies=[seed])
    ok(d)
    assert sum(b[0] for b in d.bodies[-1]["bbox"])/2 == pytest.approx(10)
    d.set(pitch="20 mm")
    ok(d)
    assert sum(b[0] for b in d.bodies[-1]["bbox"])/2 == pytest.approx(20)

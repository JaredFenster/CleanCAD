"""Physical materials and mass properties, checked against hand-worked numbers."""
import math
import cleancad as cc
import pytest


def block():
    d = cc.Design("m", show=False)
    d.box("B", 100, 50, 20)  # 100 cm3
    return d


def test_library_has_the_common_ones():
    d = block()
    names = [m["name"] for m in d.materials]
    for n in ["Steel, Mild", "Aluminum 6061", "ABS", "Brass", "Titanium"]:
        assert n in names
    assert all(m["density"] > 0 for m in d.materials)


def test_mass_from_density():
    d = block()
    d.material(d.bodies[0]["name"], "Aluminum 6061")
    m = d.mass_properties()
    assert m["volume"] == pytest.approx(100000)
    assert m["mass"] == pytest.approx(270, rel=1e-6)  # 100 cm3 x 2.70 g/cm3
    assert m["assumed"] == []


def test_a_body_with_no_material_is_said_to_be_assumed():
    d = block()
    m = d.mass_properties(fallback=2.0)
    assert m["mass"] == pytest.approx(200)
    assert m["assumed"] == [d.bodies[0]["id"]]


def test_centre_of_mass_weighs_each_body():
    d = cc.Design("two", show=False)
    d.box("A", 10, 10, 10, center=(0, 0))
    d.box("B", 10, 10, 10, center=(100, 0))
    d.material(d.bodies[0]["name"], "Steel, Mild")
    d.material(d.bodies[1]["name"], "Aluminum 6061")
    m = d.mass_properties()
    expected = 100 * 2.70 / (7.85 + 2.70)
    assert m["center"][0] == pytest.approx(expected, rel=1e-6)
    assert m["center"][2] == pytest.approx(5)
    assert m["mass"] == pytest.approx(1000 * 0.001 * (7.85 + 2.70), rel=1e-6)


def test_inertia_of_a_block_about_its_centre():
    d = block()
    d.material(d.bodies[0]["name"], "Steel, Mild")
    m = d.mass_properties()
    mass = m["mass"]
    izz = mass * (100 ** 2 + 50 ** 2) / 12
    ixx = mass * (50 ** 2 + 20 ** 2) / 12
    assert m["inertia"][2][2] == pytest.approx(izz, rel=1e-5)
    assert m["inertia"][0][0] == pytest.approx(ixx, rel=1e-5)
    assert m["inertia"][0][1] == pytest.approx(0, abs=1e-3)


def test_placed_occurrences_count_where_they_are():
    d = cc.Design("asm", show=False)
    p = d.component("Part")
    d.box("A", 10, 10, 10)
    d.activate()
    d.occurrence(p, transform=(100, 0, 0))
    m = d.mass_properties(fallback=1.0)
    assert m["bodies"] == 2
    assert m["center"][0] == pytest.approx(50)
    assert m["mass"] == pytest.approx(2.0)


def test_only_some_bodies():
    d = cc.Design("two", show=False)
    d.box("A", 10, 10, 10)
    d.box("B", 10, 10, 10, center=(50, 0))
    m = d.mass_properties(bodies=[d.bodies[1]["name"]], fallback=1.0)
    assert m["bodies"] == 1
    assert m["center"][0] == pytest.approx(50)


def test_material_is_undoable_and_saved(tmp_path):
    d = block()
    d.material(d.bodies[0]["name"], "Brass")
    assert d.bodies[0]["material"] == "Brass"
    d.undo()
    assert d.bodies[0]["material"] is None
    d.redo()
    f = tmp_path / "m.ccd"
    d.save(f)
    assert cc.open(f).bodies[0]["material"] == "Brass"


def test_material_clears():
    d = block()
    d.material(d.bodies[0]["name"], "Brass")
    d.material(d.bodies[0]["name"], None)
    assert d.bodies[0]["material"] is None


def test_material_gives_a_colour_an_appearance_overrides():
    d = block()
    d.material(d.bodies[0]["name"], "Brass")
    assert d.bodies[0]["display_color"].lower() == "#c9a44c"
    d.appearance(d.bodies[0]["name"], "#112233")
    assert d.bodies[0]["display_color"].lower() == "#112233"


def test_unknown_material_refused():
    d = block()
    with pytest.raises(Exception) as e:
        d.material(d.bodies[0]["name"], "Unobtainium")
    assert "Unobtainium" in str(e.value)


def test_define_your_own():
    d = block()
    d.define_material("Foam", 0.05, "#ffee88")
    d.material(d.bodies[0]["name"], "Foam")
    assert d.mass_properties()["mass"] == pytest.approx(5.0)
    assert "Foam" in [m["name"] for m in d.materials]
    # Redefining changes what bodies weigh.
    d.define_material("Foam", 0.1)
    assert d.mass_properties()["mass"] == pytest.approx(10.0)
    # A material in use can't be taken away quietly.
    with pytest.raises(Exception) as e:
        d.undefine_material("Foam")
    assert "use" in str(e.value)
    d.material(d.bodies[0]["name"], None)
    d.undefine_material("Foam")
    assert "Foam" not in [m["name"] for m in d.materials]


def test_bad_definitions_refused():
    d = block()
    for args in [("X", 0), ("X", -1), ("", 1), ("X", 1, "red")]:
        with pytest.raises(Exception):
            d.define_material(*args)


def test_a_material_brings_its_look_and_keeps_the_bodies_in_step():
    d = block()
    body = d.bodies[0]["name"]
    d.appearance(body, "#112233")
    d.define_material("Anodised blue", 2.7, color="#2050c0")
    d.material(body, "Anodised blue")                      # Fusion's: the material's look replaces the body's own
    assert d.bodies[0]["display_color"].lower() == "#2050c0"
    d.define_material("Anodised blue", 2.7, color="#103080")   # redefined: every body of it follows
    assert d.bodies[0]["display_color"].lower() == "#103080"
    d.undo(); d.undo()
    assert d.bodies[0]["display_color"].lower() == "#112233"   # one undo step, the appearance back
    d.material(body, "Anodised blue", appearance=False)    # asked to keep it: kept
    assert d.bodies[0]["display_color"].lower() == "#112233" and d.bodies[0]["material"] == "Anodised blue"

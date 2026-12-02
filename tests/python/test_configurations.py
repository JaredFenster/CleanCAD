"""Configurations and design tables: one design, several sets of values."""
import pytest

import cleancad as cc


def plate():
    d = cc.Design("plate", show=False)
    d.param("w", "40 mm")
    d.param("t", "5 mm")
    s = d.sketch("sk", "XY")
    s.rect_center((0, 0), "w", "30 mm")
    d.extrude("E", s, "t")
    d.fillet("F", d.edges().parallel("Z"), "3 mm")
    assert not d.errors, d.errors
    return d


def width(d):
    lo, hi = d.bodies[0]["bbox"]
    return hi[0] - lo[0]


def test_the_first_makes_default_too():
    d = plate()
    assert d.configurations == [] and d.active_configuration == ""
    d.configuration("Long", params={"w": "100 mm"})
    assert [c["name"] for c in d.configurations] == ["Default", "Long"]
    assert d.active_configuration == "Default"
    assert width(d) == pytest.approx(40, abs=1e-3), "adding one changes nothing"
    assert d.configurations[0]["params"]["w"] == "40 mm", "the Default holds the model as it was"


def test_activating_changes_the_model_and_undo_goes_back():
    d = plate()
    d.configuration("Long", params={"w": "100 mm"})
    d.activate_configuration("Long")
    assert d.active_configuration == "Long"
    assert width(d) == pytest.approx(100, abs=1e-3)
    d.undo()
    assert d.active_configuration == "Default"
    assert width(d) == pytest.approx(40, abs=1e-3)
    d.redo()
    assert width(d) == pytest.approx(100, abs=1e-3)


def test_suppressing_differs_by_configuration():
    d = plate()
    full = d.bodies[0]["volume"]
    d.configuration("Sharp", suppress=["F"], params={"t": "8 mm"})
    d.activate_configuration("Sharp")
    assert d.bodies[0]["volume"] == pytest.approx(40 * 30 * 8)
    assert d.configurations[1]["suppressed"] == {"F": True}
    assert d.configurations[0]["suppressed"] == {"F": False}
    d.activate_configuration("Default")
    assert d.bodies[0]["volume"] == pytest.approx(full)


def test_a_change_while_active_stays_with_that_configuration():
    d = plate()
    d.configuration("Long", params={"w": "100 mm"}, activate=True)
    d.set(w="120 mm")
    assert d.configurations[1]["params"]["w"] == "120 mm"
    d.activate_configuration("Default")
    assert width(d) == pytest.approx(40, abs=1e-3)
    d.set(w="50 mm")
    d.activate_configuration("Long")
    assert width(d) == pytest.approx(120, abs=1e-3)
    d.activate_configuration("Default")
    assert width(d) == pytest.approx(50, abs=1e-3)


def test_a_suppress_while_active_stays_with_it():
    d = plate()
    d.configuration("B", suppress={"F": False}, activate=True)
    d.suppress("F")
    assert d.configurations[1]["suppressed"]["F"] is True
    d.activate_configuration("Default")
    assert d.configurations[0]["suppressed"]["F"] is False


def test_a_parameter_not_in_the_table_is_shared():
    d = plate()
    d.configuration("Long", params={"w": "100 mm"})
    d.set(t="9 mm")
    d.activate_configuration("Long")
    assert d.params["t"] == pytest.approx(9)


def test_every_configuration_has_every_column():
    d = plate()
    d.configuration("A", params={"w": "60 mm"})
    d.configuration("B", params={"t": "7 mm"})
    for c in d.configurations:
        assert set(c["params"]) == {"w", "t"}
    a = [c for c in d.configurations if c["name"] == "A"][0]
    assert a["params"]["t"] == "5 mm" and a["params"]["w"] == "60 mm"


def test_refusals():
    d = plate()
    d.configuration("A", params={"w": "60 mm"})
    with pytest.raises(cc.OpError):
        d._op("config.add", name="A")
    with pytest.raises(cc.OpError):
        d.configuration("B", params={"nonsense": "1 mm"})
    with pytest.raises(cc.OpError):
        d.configuration("C", params={"w": "w + 1 mm"})   # a loop
    with pytest.raises(cc.OpError):
        d.activate_configuration("Nope")
    with pytest.raises(cc.OpError):
        d.delete_configuration("Default")               # it's the active one
    assert [c["name"] for c in d.configurations] == ["Default", "A"], "what was refused left nothing behind"
    with pytest.raises(KeyError):
        d.configuration("D", suppress=["no_such"])


def test_rename_delete_and_following_renames():
    d = plate()
    d.configuration("A", params={"w": "60 mm"}, suppress=["F"])
    d.rename_configuration("A", "Wide")
    assert [c["name"] for c in d.configurations] == ["Default", "Wide"]
    d.rename_param("w", "width")
    assert d.configurations[1]["params"] == {"width": "60 mm"}
    d.rename("F", "Rounds")
    assert "Rounds" in d.configurations[1]["suppressed"]
    d.activate_configuration("Wide")
    assert width(d) == pytest.approx(60, abs=1e-3)
    d.activate_configuration("Default")
    d.delete_configuration("Wide")
    assert [c["name"] for c in d.configurations] == ["Default"]
    d.delete_configuration("Default")
    assert d.configurations == [] and d.active_configuration == ""
    assert width(d) == pytest.approx(40, abs=1e-3), "the model keeps what it has"


def test_a_feature_deleted_leaves_the_table():
    d = plate()
    d.configuration("A", suppress=["F"])
    d.delete("F")
    assert all(c["suppressed"] == {} for c in d.configurations)
    d.activate_configuration("A")
    assert not d.errors, d.errors


def test_removing_a_column():
    d = plate()
    d.configuration("A", params={"w": "60 mm", "t": "9 mm"})
    d.remove_configuration_column("w")
    assert all(set(c["params"]) == {"t"} for c in d.configurations)
    d.activate_configuration("A")
    assert width(d) == pytest.approx(40, abs=1e-3)


def test_it_saves_and_opens(tmp_path):
    d = plate()
    d.configuration("Long", params={"w": "100 mm"}, suppress=["F"], description="the long one", activate=True)
    path = tmp_path / "p.ccd"
    d.save(str(path))
    o = cc.open(str(path))
    assert o.active_configuration == "Long"
    assert o.configurations[1]["description"] == "the long one"
    assert width(o) == pytest.approx(100, abs=1e-3)
    o.activate_configuration("Default")
    assert width(o) == pytest.approx(40, abs=1e-3)


def test_design_table_round_trip(tmp_path):
    d = plate()
    d.configuration("Long", params={"w": "100 mm"}, suppress=["F"], description="long, sharp")
    d.configuration("Thin", params={"t": "2 mm"})
    path = tmp_path / "table.csv"
    d.export_design_table(str(path))
    text = path.read_text(encoding="utf-8").splitlines()
    assert text[0] == "Configuration,$DESCRIPTION,t,w,$STATE@F"
    assert text[2] == 'Long,"long, sharp",5 mm,100 mm,S'
    e = plate()
    assert e.import_design_table(str(path)) == ["Default", "Long", "Thin"]
    assert e.configurations == d.configurations
    # One undo step.
    e.undo()
    assert e.configurations == []


def test_design_table_edits_and_adds(tmp_path):
    d = plate()
    d.configuration("Long", params={"w": "100 mm"})
    path = tmp_path / "t.csv"
    path.write_text("Configuration,w,t,$STATE@F\nLong,110 mm,,S\nShort,20 mm,3 mm,U\n", encoding="utf-8")
    d.import_design_table(str(path))
    rows = {c["name"]: c for c in d.configurations}
    assert rows["Long"]["params"]["w"] == "110 mm"
    assert rows["Long"]["suppressed"]["F"] is True
    assert rows["Short"]["params"]["t"] == "3 mm"
    assert "Default" in rows, "what isn't mentioned stays"


def test_a_bad_table_refuses_all_of_it(tmp_path):
    d = plate()
    path = tmp_path / "t.csv"
    path.write_text("Configuration,w\nGood,60 mm\nBad,w + 1 mm\n", encoding="utf-8")
    with pytest.raises(ValueError, match="row 3"):
        d.import_design_table(str(path))
    assert d.configurations == []
    path.write_text("Configuration,$STATE@F\nA,maybe\n", encoding="utf-8")
    with pytest.raises(ValueError, match="S or U"):
        d.import_design_table(str(path))
    path.write_text("Name,w\nA,1 mm\n", encoding="utf-8")
    with pytest.raises(ValueError, match="first column"):
        d.import_design_table(str(path))
    path.write_text("", encoding="utf-8")
    with pytest.raises(ValueError, match="empty"):
        d.import_design_table(str(path))


def test_insert_a_chosen_configuration(tmp_path):
    part = plate()
    part.configuration("Long", params={"w": "100 mm"})
    path = tmp_path / "part.ccd"
    part.save(str(path))
    a = cc.Design("assembly", show=False)
    q0 = a.insert_design(str(path))
    q1 = a.insert_design(str(path), configuration="Long", transform=(0, 100, 0))
    q2 = a.insert_design(str(path), configuration="Long", transform=(0, 200, 0))
    assert q0.component != q1.component, "another configuration is another component"
    assert q1.component == q2.component, "the same one again is one more occurrence of it"
    sizes = sorted(b["bbox"][1][0] - b["bbox"][0][0] for b in a.bodies)
    assert sizes == pytest.approx([40, 100], abs=1e-3)
    assert [r for r in a.references if "Long" in r["name"]], a.references
    # When the part changes, its configuration is what comes through.
    part.activate_configuration("Long")
    part.set(w="110 mm")
    part.activate_configuration("Default")
    part.save(str(path))
    a.update_references()
    sizes = sorted(b["bbox"][1][0] - b["bbox"][0][0] for b in a.bodies)
    assert sizes == pytest.approx([40, 110], abs=1e-3)
    with pytest.raises(cc.OpError):
        a.insert_design(str(path), configuration="Nope")


def test_variants_over_configurations_leave_it_alone():
    d = plate()
    d.configuration("Long", params={"w": "100 mm"})
    out = cc.variants(d, [{"w": 70}], measure=lambda v: v.active_configuration)
    assert out[0]["value"] == "Default"
    assert d.configurations[0]["params"]["w"] == "40 mm"


def test_a_branch_adds_to_one_configuration_only():
    """A branch of the timeline: a rib added to one configuration, nothing suppressed in the others, nothing before the
    point copied."""
    d = cc.Design("br", show=False)
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), 40, 20)
    d.extrude("Plate", s, 5)
    v0 = d.bodies[0]["volume"]
    made = d.branch("Ribbed")
    assert made["configuration"] == "Ribbed" and d.active_configuration == "Ribbed"
    k = d.sketch("k", "XY")
    k.rect_center((0, 0), 4, 20)
    d.extrude("Rib", k, 15, op="join")
    assert d.bodies[0]["volume"] > v0
    assert [b["features"] for b in d.branches] == [["k", "Rib"]]
    assert d.branches[0]["after"] == "Plate"
    # The main configuration (Default) doesn't have them.
    d.activate_configuration("Default")
    assert abs(d.bodies[0]["volume"] - v0) < 1e-6
    statuses = {t[0]: t[2] for t in d.timeline()}
    assert statuses["Rib"] == "other branch" and statuses["k"] == "other branch"
    # Added to main now: main only (the branch came off before it).
    d.fillet("F", d.edges().parallel("Z"), "1 mm")
    assert {t[0]: t[2] for t in d.timeline()}["F"] == "ok"
    d.activate_configuration("Ribbed")
    st = {t[0]: t[2] for t in d.timeline()}
    assert st["F"] == "other branch" and st["Rib"] == "ok", st
    # Saved and opened again: the same.
    import tempfile, os
    path = os.path.join(tempfile.mkdtemp(), "br.ccd")
    d.save(path)
    e = cc.open(path, show=False)
    assert e.active_configuration == "Ribbed" and [b["name"] for b in e.branches] == ["Ribbed"]
    assert {t[0]: t[2] for t in e.timeline()}["Rib"] == "ok"
    # Deleted: its features go, its configuration builds main.
    d.delete_branch("Ribbed")
    assert d.branches == [] and "Rib" not in [t[0] for t in d.timeline()]


def test_a_branch_off_the_middle_and_the_point_deleted():
    d = cc.Design("br2", show=False)
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), 40, 20)
    d.extrude("A", s, 5)
    d.extrude("B", s, 5, op="new")
    d.branch("Alt", after="A")
    st = {t[0]: t[2] for t in d.timeline()}
    assert st["A"] == "ok" and st["B"] == "other branch", st
    assert len(d.bodies) == 1
    d.activate_configuration("Default")
    d.delete("A")
    assert d.branches[0]["after"] == "s"


def test_two_configurations_on_one_branch():
    d = cc.Design("br3", show=False)
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), 40, 20)
    d.extrude("Plate", s, "w") if False else d.extrude("Plate", s, 5)
    d.branch("Tall")
    k = d.sketch("k", "XY")
    k.rect_center((0, 0), 4, 20)
    d.extrude("Rib", k, 15, op="join")
    d.activate_configuration("Default")
    d.configuration("Tall2", branch="Tall", activate=True)
    assert {t[0]: t[2] for t in d.timeline()}["Rib"] == "ok"
    assert sorted(d.branches[0]["configurations"]) == ["Tall", "Tall2"]
    d.configuration("Tall2", branch=None)
    assert {t[0]: t[2] for t in d.timeline()}["Rib"] == "other branch"

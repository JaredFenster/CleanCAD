"""Constant rounds on opposite sides of a rib with curved flanks."""
import pytest

import cleancad as cc


def rib_part(boss=False):
    d = cc.Design("Rib")
    hub = d.sketch("Hub", "YZ")
    hub.circle((0, 0), r=40)
    d.extrude("Barrel", hub, 40, direction="symmetric")
    rib = d.sketch("Rib outline", "XZ")
    rib.line((-40, 40), (40, 40))
    rib.arc((10, 40), (-4, 88), (-40, 40))
    rib.arc((-60, 280), (-4, 88), (60, 120))
    if boss:
        rib.arc((75, 100), (60, 120), (75, 75))
        rib.arc((75, 100), (75, 75), (60, 120))
        rib.circle((75, 100), r=15)
    else:
        rib.line((60, 120), (75, 75))
    rib.arc((75, 40), (75, 75), (40, 40))
    profiles = [(20, 60), (55, 100)] if boss else "auto"
    d.extrude("Web", rib, 10, direction="symmetric", op="join", profiles=profiles)
    d.extrude("Foot", faces=[d.faces().normal("-Z").first], extent="next", op="join")
    if boss:
        d.extrude("Boss", rib, 25, direction="symmetric", op="join", profiles=[(55, 100)])
    assert not d.errors and len(d.bodies) == 1
    return d


def root_edge(d, side):
    return next(e for e in d.edges() if abs(e["size"] - 80) < 1e-4
                and abs(e["c"][1] - side * 10) < 1e-4 and 38 < e["c"][2] < 39)


@pytest.mark.parametrize("side", [-1, 1])
def test_both_root_fillets_match_two_operations(side):
    separate = rib_part()
    for i in (side, -side):
        separate.fillet("Round %s" % i, edges=[root_edge(separate, i)], radius=50)
        assert not separate.errors
    together = rib_part()
    together.fillet("Paired", edges=[root_edge(together, side), root_edge(together, -side)], radius=50)
    assert not together.errors and len(together.bodies) == 1
    for measure in ("area", "volume"):
        assert together.bodies[0][measure] == pytest.approx(separate.bodies[0][measure], rel=1e-6)


@pytest.mark.parametrize("pick", ["flanks", "boss", "boss_reverse"])
def test_interrupted_seam_preserves_the_hollow_boss(pick):
    d = rib_part(boss=True)
    d.fillet("Root", edges=[root_edge(d, 1), root_edge(d, -1)], radius=50)
    assert not d.errors
    before = d.bodies[0]["volume"]
    if pick == "flanks":
        # Both picks lie on the same tangent chain, which ends at the boss.
        arcs = [e for e in d.edges() if abs(e.get("r", 0) - 50) < 1e-4 and e["c"][0] < -10 and abs(e["c"][1]) < 11]
    else:
        arcs = [e for e in d.edges() if abs(e.get("r", 0) - 25) < 1e-4 and abs(abs(e["c"][1]) - 10) < 1e-4]
        if pick == "boss_reverse":
            arcs.reverse()
    assert len(arcs) == 2
    d.fillet("Finish", edges=arcs, radius=2)
    assert not d.errors and len(d.bodies) == 1
    body = d.bodies[0]
    # A valid but incomplete blend can lose the entire end of the part.
    assert body["bbox"][1] == pytest.approx([100, 40, 125], abs=1e-4)
    delta = body["volume"] - before
    if pick == "flanks":
        assert -500 < delta < -300
    else:
        assert 65 < delta < 85


@pytest.mark.parametrize("reverse", [False, True])
@pytest.mark.parametrize("window", ["none", "clear", "intersecting"])
def test_continue_round_on_other_side_of_tangent_hub(reverse, window, tmp_path):
    # Both ends of the arm are tangent to the hub. Reversing the outline
    # changes where the periodic seam falls relative to the first blend.
    d = cc.Design("Lever", show=False)
    s = d.sketch("Profile", "XZ")
    s.circle((0, 0), r=5)
    s.circle((0, 0), r=2)
    arm = [(-4, 3), (2, 11), (25, 11), (25, 4), (5, 4), (5, 0)]
    s.polyline(*(arm[::-1] if reverse else arm))
    if window == "clear":
        s.polyline((1.4, 4.8), (1.4, 8), (3, 8), (3, 4))
    elif window == "intersecting":
        # The upper-left corner is only 0.2 mm from the outside edge.
        # The 0.5 mm round should be trimmed into two patches here.
        s.polyline((0, 5), (0, 8), (3, 8), (3, 4))
    d.extrude("Arm", s, 7, profiles=[(12, 7), (0, -3)])
    d.extrude("Pivot", s, 9, op="join", profiles=[(0, -3)])

    def edge_at(x, z):
        return next(e for e in d.edges() if e["type"] == "line" and
                    e["c"] == pytest.approx([x, -7, z], abs=1e-5))

    d.fillet("Lower", [edge_at(5, 2)], radius=.5)
    assert not d.errors
    before = d.volume()
    d.fillet("Upper", [edge_at(-1, 7)], radius=.5)
    assert not d.errors and len(d.bodies) == 1 and d.bodies[0]["solids"] == 1
    intersects = window == "intersecting"
    assert before - d.volume() == pytest.approx(.48334 if intersects else .49024, abs=1e-4)
    assert len(d.faces().type("cylinder").radius(2)) == 1
    assert len(d.faces().created_by(d, "Lower").type("cylinder").radius(.5)) == 1
    assert len(d.faces().created_by(d, "Upper").type("cylinder").radius(.5)) == (2 if intersects else 1)
    path = str(tmp_path / "lever.ccd")
    d.save(path)
    reopened = cc.open(path, show=False)
    assert not reopened.errors and reopened.volume() == pytest.approx(d.volume())

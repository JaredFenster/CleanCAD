"""Up to next with several profiles: every one goes (each column to the first thing in its way)."""
import cleancad as cc


def test_cut_up_to_next_two_profiles():
    d = cc.Design("n")
    s = d.sketch("b", "XY")
    s.rect((0, 0), (40, 30))
    d.extrude("blk", s, "10 mm")
    t = d.sketch("t", d.faces().normal("+Z").max("Z").first)
    t.rect((5, 5), (10, 10))
    t.rect((25, 15), (35, 25))
    d.extrude("cut", t, "1 mm", extent="next", op="cut", profiles="all", flip=True)
    assert "cut" not in d.errors, d.errors
    assert abs(d.bodies[0]["volume"] - (12000 - 25 * 10 - 100 * 10)) < 1


def test_boss_up_to_next_two_profiles():
    d = cc.Design("n")
    s = d.sketch("plate", "XY")
    s.rect((0, 0), (40, 30))
    d.plane("P", base="XY", offset="20 mm")
    p = d.sketch("p", "P")
    p.rect((0, 0), (40, 30))
    d.extrude("top", p, "5 mm")
    b = d.sketch("b2", "XY")
    b.rect((2, 2), (8, 8))
    b.rect((20, 10), (30, 20))
    d.extrude("legs", b, "1 mm", extent="next", op="new", profiles="all")
    assert "legs" not in d.errors, d.errors
    legs = [x for x in d.bodies if abs(x["volume"] - 6000) > 1]
    total = sum(x["volume"] for x in legs)
    assert abs(total - (36 * 20 + 100 * 20)) < 1, [x["volume"] for x in d.bodies]

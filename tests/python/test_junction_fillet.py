"""Equal-radius rounds at the intersection of a hollow shaft and a branch pipe."""
import math

import pytest

import cleancad as cc


def pipe():
    d = cc.Design("Branch", show=False)
    s = d.sketch("Shaft", "XZ")
    neck = math.sqrt(19 ** 2 - 12.5 ** 2)
    s.line((0, 0), (0, 58))
    s.line((0, 58), (16.5, 58))
    s.line((16.5, 58), (16.5, 35))
    s.line((16.5, 35), (12.5, 35))
    s.line((12.5, 35), (12.5, neck))
    s.arc((0, 0), (19, 0), (12.5, neck))
    s.line((19, 0), (0, 0))
    d.revolve("Turn", s, "Z")
    for i, (r, z) in enumerate([(12.5, 35), (16.5, 35), (12.5, neck)]):
        rim = next(e for e in d.edges() if abs(e.get("r", 0) - r) < 1e-5 and abs(e["c"][2] - z) < 1e-4)
        d.fillet("Round" + str(i), edges=[rim], radius=3)
    s = d.sketch("Branch", "XZ")
    axis = s.line((0, 24), (85, 24))
    s.line((85, 24), (85, 13))
    s.line((85, 13), (0, 13))
    s.line((0, 13), (0, 24))
    d.revolve("Outlet", s, s.ref(axis), op="join")
    d.shell("Hollow", faces=[d.faces().normal("+X").max("X").first, d.faces().normal("+Z").max("Z").first],
            thickness=3)
    assert not d.errors
    return d


def seam_pair(d):
    # Short edges at the top of the branch share both support names and are less
    # than two percent of the part diagonal apart.
    pair = sorted((e for e in d.edges() if 14 < e["c"][0] < 15 and 34.9 < e["c"][2] < 35),
                  key=lambda e: e["c"][1])
    assert len(pair) == 2 and pair[0]["key"] == pair[1]["key"]
    return pair


def test_close_names_only_resolve_an_exact_pick():
    d = pipe()
    pair = seam_pair(d)
    for edge in pair:
        hit = d.resolve(d.ref(edge))
        assert hit["how"] == "context" and hit["topo"] == [edge["topo"]] and not hit["message"]
    # Neither is a unique match once we move the signature exactly between them.
    ref = d.ref(pair[0])
    ref["edge"]["sig"]["c"][1] = 0
    assert d.resolve(ref)["how"] == "ambiguous"


def bores(d):
    return sorted(f["size"] for f in d.faces().type("cylinder")
                  if any(abs(f.get("r", 0) - r) < 1e-5 for r in (8, 9.5, 13.5)))


@pytest.mark.parametrize("several", [False, True])
def test_branch_meets_existing_three_mm_rounds(several, tmp_path):
    d = pipe()
    before, inside = d.volume(), bores(d)
    assert len(inside) == 3
    pick = next(e for e in d.edges() if 7 < e["c"][0] < 8 and e["c"][1] < -9 and 23 < e["c"][2] < 24)
    edges = [pick]
    if several:
        edges.extend(seam_pair(d))
    d.fillet("Junction", edges=edges, radius=3)

    def verify(part):
        assert not part.errors and len(part.bodies) == 1 and part.bodies[0]["solids"] == 1
        assert part.volume() - before == pytest.approx(208.42, abs=0.1)
        assert bores(part) == pytest.approx(inside, abs=1e-5)
        patches = part.faces().created_by(part, "Junction")
        assert len(patches) == 12
        assert [f["r"] for f in patches if f["type"] == "sphere"] == pytest.approx([3] * 4)

    verify(d)
    d.undo()
    assert d.volume() == pytest.approx(before)
    d.redo()
    verify(d)
    if several:
        path = str(tmp_path / "branch.ccd")
        d.save(path)
        reopened = cc.open(path, show=False)
        verify(reopened)
        reopened.edit("Junction", radius=2.8)
        assert not reopened.errors and before < reopened.volume() < d.volume()
        reopened.edit("Junction", radius=3)
        verify(reopened)

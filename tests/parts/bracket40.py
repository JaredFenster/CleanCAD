"""A 41-feature machined motor-mount bracket, built as an agent (or Fusion user) would: a base
plate, a back wall, a bored boss, ribs, counterbored mounting holes, an adjusting slot, relief
pockets, lightening holes in a pattern, tapped holes on a bolt circle, fillets and chamfers.

    import bracket40; d = bracket40.build()          # or build(d=existing_design, w="100 mm")

Edges and faces are picked by geometry (as a user clicks them); the features store persistent
references, so editing the early parameters must give the same part a fresh build would.
"""

import cleancad as cc

DEFAULTS = dict(w="80 mm", d="50 mm", t="8 mm", hw="64 mm", wt="8 mm", hb="38 mm", Db="30 mm",
                Lb="12 mm", bore="16 mm", e="8 mm")


def build(design=None, show=False, **params):
    p = dict(DEFAULTS)
    p.update(params)
    d = design or cc.Design("bracket40", show=show)
    for k in ("w", "d", "t", "hw", "wt", "hb", "Db", "Lb", "bore", "e"):
        d.param(k, p[k])
    v = {k: d.eval(k) for k in p}   # values in mm, for picking by position

    # 1-2: the base plate
    s = d.sketch("sk_base", "XY")
    s.rect_center((0, 0), "w", "d")
    d.extrude("base", s, "t")

    # 3-5: the back wall, on a plane at the back edge (XZ's normal is -Y: offset -d/2 is y = +d/2)
    d.plane("back_pl", "XZ", offset="-d/2")
    s = d.sketch("sk_wall", "back_pl")
    s.rect(("-w/2", 0), ("w/2", "hw"))
    d.extrude("wall", s, "wt", op="join")

    # 6-8: the boss on the wall's front
    d.plane("wall_front", "back_pl", offset="wt")
    s = d.sketch("sk_boss", "wall_front")
    s.circle((0, "hb"), d="Db")
    d.extrude("boss", s, "Lb", op="join")

    # 9-11: the bore, through boss and wall, from the boss's front
    d.plane("boss_front", "wall_front", offset="Lb")
    s = d.sketch("sk_bore", "boss_front")
    c = s.point((0, "hb"))
    d.hole("bore_hole", s, points=[c], diameter="bore", extent="all")

    # 12-14: four counterbored M5 mounting holes in the base
    d.plane("base_top", "XY", offset="t")
    s = d.sketch("sk_mount", "base_top")
    for x in ("-(w/2 - e)", "w/2 - e"):
        for y in ("-(d/2 - e)", "d/2 - wt - e - 3 mm"):
            s.point((x, y))
    d.hole("mount", s, size="M5", tap="clearance", type="counterbore", extent="all")

    # 15-16: an adjusting slot, sketched on the base's top face
    top = d.faces().normal("+Z").where(lambda f: abs(f["c"][2] - v["t"]) < 1e-6).first
    s = d.sketch("sk_slot", top)
    s.slot((-10, -8), (10, -8), width="6 mm")
    d.extrude("slot", s, "t", op="cut", flip=True)

    # 17: the inside corner between base and wall
    corner = d.edges().parallel("X").where(
        lambda e: abs(e["c"][1] - (v["d"] / 2 - v["wt"])) < 1e-6 and abs(e["c"][2] - v["t"]) < 1e-6)
    d.fillet("junction", corner, "3 mm")

    # 18-21: a rib at x = w/4, mirrored to -w/4
    d.plane("rib_pl", "YZ", offset="w/4")
    s = d.sketch("sk_rib", "rib_pl")
    s.line(("d/2 - wt", "t + 26 mm"), ("d/2 - wt - 26 mm", "t"))
    d.rib("rib", s, "5 mm")
    d.mirror("rib_mirror", "YZ", features=["rib"])

    # 22-23: outer corner and wall-top fillets
    verticals = d.edges().parallel("Z").where(lambda e: abs(abs(e["c"][0]) - v["w"] / 2) < 1e-6 and
                                               abs(abs(e["c"][1]) - v["d"] / 2) < 1e-6)
    d.fillet("corners", verticals, "4 mm")
    wall_top = d.edges().parallel("X").where(lambda e: abs(e["c"][2] - v["hw"]) < 1e-6)
    d.fillet("wall_top", wall_top, "2 mm")

    # 24-26: a relief pocket under the base, mirrored
    s = d.sketch("sk_pocket", "XY")
    s.rect(("-w/2 + 16 mm", "-d/2 + 6 mm"), ("-w/2 + 26 mm", "d/2 - wt - 6 mm"))
    d.extrude("pocket", s, "3 mm", op="cut")
    d.mirror("pocket_mirror", "YZ", features=["pocket"])

    # 27-29: lightening holes through the wall, three in a row
    s = d.sketch("sk_light", "back_pl")
    s.point(("-(w/2 - 12 mm)", "hw - 5 mm"))
    d.hole("light", s, diameter="4 mm", extent="all", flip=True)
    d.rectangular_pattern("light_row", "X", 3, "w/2 - 12 mm", features=["light"])

    # 30-33: M3 tapped holes on a bolt circle around the bore
    s = d.sketch("sk_tap", "boss_front")
    s.point((0, "hb + (Db + bore)/4"))
    d.hole("tap", s, size="M3", tap="tapped", depth="6 mm", tip="angle")
    bore_wall = d.faces().type("cylinder").radius(v["bore"] / 2)
    d.axis("bore_axis", type="cylinder", face=bore_wall.first)
    d.circular_pattern("taps", "bore_axis", 3, features=["tap"])

    # 34-38: fillets and chamfers on the boss and the base
    boss_root = d.edges().type("circle").radius(v["Db"] / 2).where(
        lambda e: abs(e["c"][1] - (v["d"] / 2 - v["wt"])) < 1e-6)
    d.fillet("boss_root", boss_root, "1.5 mm")
    front_y = v["d"] / 2 - v["wt"] - v["Lb"]
    bore_rim = d.edges().type("circle").radius(v["bore"] / 2).where(lambda e: abs(e["c"][1] - front_y) < 1e-6)
    d.chamfer("bore_chamfer", bore_rim, "1 mm")
    boss_rim = d.edges().type("circle").radius(v["Db"] / 2).where(lambda e: abs(e["c"][1] - front_y) < 1e-6)
    d.chamfer("boss_chamfer", boss_rim, "1 mm")
    front_bottom = d.edges().parallel("X").min("Y").min("Z")
    d.chamfer("front_chamfer", front_bottom, "1 mm")
    front_top = d.edges().parallel("X").min("Y").where(lambda e: abs(e["c"][2] - v["t"]) < 1e-6)
    d.fillet("front_round", front_top, "1 mm")

    # 39-41: two dowel holes, between the front mounting holes and the slot
    s = d.sketch("sk_dowel", "base_top")
    s.point(("-(w/2 - e - 10 mm)", "-(d/2 - e)"))
    s.point(("w/2 - e - 10 mm", "-(d/2 - e)"))
    d.hole("dowels", s, diameter="4 mm", depth="t - 4 mm", tip="flat")
    return d


def summary(d):
    """What must match between an edited part and a fresh one."""
    bodies = d.bodies
    return {
        "bodies": len(bodies),
        "volume": sum(b["volume"] for b in bodies),
        "area": sum(b["area"] for b in bodies),
        "faces": sum(b["faces"] for b in bodies),
        "edges": sum(b["edges"] for b in bodies),
        "threads": len(d.info()["threads"]),
    }

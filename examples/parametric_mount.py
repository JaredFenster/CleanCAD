"""A named, constrained mounting plate; used for the README's real app screenshots.

Run inside CleanCAD with --python, or paste into a live Python session.
Change d.set(width="95 mm") afterward: the outline and mounting holes follow.
"""
import cleancad as cc

d = cc.Design("Parametric mounting plate")
with d.batch("Build mounting plate", strict=True) as build:
    for name, expression, description in (
        ("width", "80 mm", "Overall plate width"),
        ("depth", "50 mm", "Overall plate depth"),
        ("thickness", "8 mm", "Plate thickness"),
        ("edge_margin", "10 mm", "Mounting hole centre from each edge"),
        ("mount_d", "6.5 mm", "Mounting hole diameter"),
        ("bore_d", "14 mm", "Through bore diameter"),
        ("boss_d", "28 mm", "Boss outside diameter"),
        ("boss_height", "18 mm", "Boss height above the plate"),
        ("corner_r", "4 mm", "Plan-view corner radius"),
    ):
        d.param(name, expression, description)

    outline = d.sketch("Plate outline", "XY")
    with outline.batch():
        outline.rect_center((0, 0), "width", "depth", hold=True)
        outline.circle((0, 0), d="bore_d")
    d.extrude("Plate thickness", outline, "thickness")
    vertical = d.edges().parallel("Z")
    d.fillet("Rounded corners", edges=vertical.min("X") + vertical.max("X"), radius="corner_r")

    holes = d.sketch("Mounting hole layout", "XY")
    with holes.batch():
        for sx in (-1, 1):
            for sy in (-1, 1):
                holes.circle((f"{sx} * (width / 2 - edge_margin)",
                              f"{sy} * (depth / 2 - edge_margin)"), d="mount_d")
    d.extrude("Mounting holes", holes, "thickness", op="cut")

    top = d.plane("Top of plate", base="XY", offset="thickness")
    boss = d.sketch("Boss section", top)
    with boss.batch():
        boss.circle((0, 0), d="boss_d")
        boss.circle((0, 0), d="bore_d")
    d.extrude("Raised boss", boss, "boss_height", op="join")
    d.fillet("Edge breaks", rule="all", radius="0.6 mm")

d.rename_body(d.bodies[0]["name"], "Mounting plate")
assert not d.errors, d.errors
assert outline.status()["fully_constrained"]
assert holes.status()["fully_constrained"]
assert boss.status()["fully_constrained"]

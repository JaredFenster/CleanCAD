"""Small, portable assemblies generated from geometry; no personal CAD files required."""
from pathlib import Path


def nested(folder):
    'CleanCAD nested.'
    import cleancad as cc
    folder = Path(folder)
    folder.mkdir(parents=True, exist_ok=True)
    paths = {name: str(folder / (name + (".ccd" if name in ("Plate", "Pin") else ".cca")))
             for name in ("Plate", "Pin", "Sub", "Mid", "Top")}
    plate = cc.Design("Plate", show=False)
    s = plate.sketch("s", "XY")
    s.rect_center((0, 0), "60 mm", "40 mm")
    plate.extrude("E", s, 4)
    plate.fillet("Corners", plate.edges().parallel("Z"), "5 mm")
    plate.bodies
    plate.save(paths["Plate"])
    pin = cc.Design("Pin", show=False)
    s = pin.sketch("s", "XY")
    s.circle((0, 0), d="6 mm")
    pin.extrude("Shaft", s, 20)
    s = pin.sketch("h", "XY")
    s.circle((0, 0), d="10 mm")
    pin.extrude("Head", s, 3, start_offset="20 mm", op="new")
    pin.bodies
    pin.save(paths["Pin"])
    sub = cc.Design("Sub", kind="assembly", show=False)
    sub.insert_design(paths["Plate"], grounded=True)
    sub.insert_design(paths["Pin"], transform=(-15, 0, 4))
    sub.insert_design(paths["Pin"], transform=(15, 0, 4))
    sub.bodies
    sub.save(paths["Sub"])
    mid = cc.Design("Mid", kind="assembly", show=False)
    mid.insert_design(paths["Sub"], grounded=True)
    mid.insert_design(paths["Plate"], transform=(0, 80, 0))
    mid.bodies
    mid.save(paths["Mid"])
    top = cc.Design("Top", kind="assembly", show=False)
    qm = top.insert_design(paths["Mid"], grounded=True)
    qp = top.insert_design(paths["Plate"], transform=(80, 0, 0))
    hinge = top.as_built_joint("Hinge", "revolute", qm, qp, origin=top.origin(point=(80, 0, 2), z=(0, 0, 1)))
    top.as_built_joint("Spare", "rigid", qm, qp, origin=top.origin(point=(80, 0, 2), z=(0, 0, 1)))
    top.suppress("Spare")
    top.bodies
    top.save(paths["Top"])
    return dict(paths=paths, plate=plate, pin=pin, sub=sub, mid=mid, top=top, qm=qm, qp=qp, hinge=hinge)

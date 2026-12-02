"""Run from Python worker or CleanCAD's Scripts panel. Creates a private demo document.

Drive Hinge with jog, drag or cc.app.play; both the spring and cable follow it.
The final show respects another document the user is currently editing.
"""
import cleancad as cc
from cleancad import deformation as flex

d = cc.Design("Live deformation demo", show=False)
base = d.component("Base")
d.box("Base body", 8, 8, 2)
d.activate()
arm = d.component("Arm")
d.box("Arm body", 30, 4, 2)
d.activate()
d.ground(base)
d.as_built_joint("Hinge", "revolute", base, arm, origin=d.origin(point=(0, 0, 0), z=(0, 0, 1)))

with d.batch("Spring and cable", strict=True):
    spring = flex.spring(d, "Return spring", start=(-25, -12, 5),
        end=flex.anchor((25, -12, 5), occurrence=arm),
        radius=3, wire_diameter=.8, turns=8, color="#a4aeb8")
    cable = flex.cable(d, "Pivot harness", diameter=1.5, color="#b18c55", points=[
        flex.anchor((-30, 0, 5), tangent=(8, 0, 0)),
        (-10, 0, 5),
        flex.anchor((10, 0, 5), occurrence=arm),
        flex.anchor((30, 0, 5), occurrence=arm, tangent=(8, 0, 0)),
    ])
d.save_pose("Straight")
d.drive("Hinge", 65)
d.save_pose("Bent")
cc.app.show(d)
print("Created Live deformation demo: Hinge drives Return spring and Pivot harness.")
print("Current spring span:", spring.sample()["span_mm"], "mm")
# Live updates (no rebuild): d.drive("Hinge", 30, commit=False)
# Exact current display mesh, without committing the pose: spring.export_stl("spring.stl")
# Frozen mesh part: snapshot = spring.bake(); snapshot.save("spring_snapshot.ccd")

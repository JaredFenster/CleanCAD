# Live assembly deformation

CleanCAD can now create **joint-driven springs and smooth flexible cables** from Python. Their geometry follows the assembly solver during drive, drag, jog, motion playback and named poses. The feature is built into CleanCAD; no add-in or per-frame Python callback is needed.

Ordinary recipes produce kinematic envelopes. Optional fixed-length cable spans conserve material length using gravity
catenaries, and spring laws provide axial force/travel readouts. These do not feed forces back into the assembly solver,
stop collisions or perform finite-element analysis. See [physical cable and spring options](physical-deformation.md).

![Actual CleanCAD dark viewport: a return spring and smooth cable following a hinged arm, with a fixed comparison spring below.](images/live-deformation-carbon.png)

## A spring between moving parts

Create the feature in the root of the assembly (or a part containing components). An anchor is a point in an occurrence's local frame. Without `occurrence=`, it is a world-space point. Use paths from `d.occurrences`, including nested paths for flexible subassemblies. A rigid inserted subassembly is one solver occurrence; attach to that occurrence using coordinates in its frame.

```python
import cleancad as cc
from cleancad import deformation as flex

d = cc.app.design("My assembly")
d.activate()  # root

spring = flex.spring(
    d, "Return spring",
    start=flex.anchor((0, 0, 0), occurrence="o1"),
    end=flex.anchor((0, 0, 30), occurrence="o2"),
    radius=4,          # coil centreline radius, mm
    wire_diameter=.8,  # stays constant as the spring changes length
    turns=8,
)
d.drive("Slide", 15, commit=False)  # live, no regeneration
print(spring.sample()["span_mm"])
```

The two anchors locate the ends of the spring's **axis**, rather than the ends of its wire. The helix follows that axis and adjusts pitch. `up=(1,0,0)` on the start anchor sets its radial reference direction; it rotates with that occurrence. `phase` rotates the coil around its axis in degrees. `clockwise=True` changes handedness. End hooks and ground/closed coils are not generated automatically.

Spring radius, length, turns and phase can also be mapped directly to a joint value:

```python
spring = flex.spring(
    d, "Driven spring", start=(0, 0, 0), end=(0, 0, 30),
    radius=4, wire_diameter=.8, turns=8,
    drivers={"length": flex.driver("Slide", scale=1, offset=30, min=8, max=60)},
)
```

The mapping is `offset + scale * solved_joint_value`, then optional `min`/`max` clamping. Inputs are millimetres for slides and degrees for angular DOFs. Set `value="slide"`, `value="rotation"`, etc. for a multi-DOF joint. Joint names resolve to stable instance keys when the feature is created, so renaming the joint does not break the mapping. Ambiguous names are refused; supply the key from `d.joints`.

A length driver overrides the anchor-to-anchor distance, while retaining its direction. For a physically located spring between two moving parts, attached endpoints are usually the better choice. Drivers follow the solver's achieved value, including its limits, locks and closed-loop constraints.

## A cable around a pivot

```python
cable = flex.cable(d, "Pivot harness", diameter=1.5, points=[
    flex.anchor((-30, 0, 5), tangent=(8, 0, 0)),
    (-10, 0, 5),
    flex.anchor((10, 0, 5), occurrence="o2"),
    flex.anchor((30, 0, 5), occurrence="o2", tangent=(8, 0, 0)),
])
```

This is a piecewise cubic Bezier path through the supplied points. The outgoing tangent at a point is a **handle vector in millimetres**; the incoming handle is its negative. Attached tangent vectors rotate with their occurrence. Omitted tangents use the adjacent chord directions and lengths to produce a smooth join. Tube frames are parallel-transported along the curve so they remain stable through bends and inflections.

For a pivot, put controls before and after the pivot, attaching those on the moving side to the moving part. Extra points and tangent handles let an agent control the bend without rebuilding sketches or sweeps. An anchor can also move by a mapped joint value:

```python
control = flex.anchor((20, 0, 5), direction=(0, 0, 1),
                      drive=flex.driver("Hinge", scale=.1))
# At 90 degrees this control is 9 mm further along local Z.
```

The curve is not a constant-length cable solver or automatic obstacle router. For analytic contact around pulleys, rollers and capstans, use the existing `cleancad.tendon` routes. These two tools complement each other.

## Editing, inspecting and exporting

```python
spring.edit(diameter=1.0, samples=320)   # saved, journaled, undoable
d.undo()
spring = flex.get(d, "Return spring")  # handles remain valid across undo/redo
all_flexible = flex.all_deformations(d)

state = spring.sample()                # current live pose; no capture or rebuild
print(state["length_mm"], state["span_mm"], state["warnings"])
mesh = spring.sample(mesh=True)["mesh"]  # points + indexed triangles

spring.export_stl("spring_at_current_pose.stl")
snapshot = spring.bake()               # new unshown part; source stays live
snapshot.save("spring_snapshot.ccd")
```

`sample()` reports the sampled centreline and its length, endpoint span, diameter, minimum sampled bend radius, bounding box, triangle/vertex counts and native sampling time. Length and bend radius are sampled approximations. It reports coil overlap and a tube tighter than its own radius as warnings. Coincident controls, missing attachments, invalid drivers and zero tangents produce clear errors. An invalid live envelope disappears with an error in `cc.app.ui_state()["deformations"]`; it returns when the pose is valid again.

`bake()` and `export_stl()` sample the **current live pose**, including uncaptured motion. They leave the source's position, undo history and definition unchanged. The snapshot is a capped, triangulated mesh, not an exact swept B-rep. It can be saved, exported or passed to mesh operations; `mesh_convert` can produce a faceted CAD body if required. Editing a live body's mesh in place is refused with a message to bake it first.

Ordinary document geometry queries, interference, sections and document export use the **regenerated/captured pose**, as the existing document pipeline does. Capture the position before those operations, or use `sample()`/`bake()`/`export_stl()` for the current envelope. Deformed bodies do not provide force/contact feedback to the rigid assembly solver. They are not suitable as changing joint-reference geometry. Rigid insertion of a file containing deformations inserts its saved mesh snapshot; define live recipes at the containing assembly's root to bind them to that assembly's joints.

## Cost and batching

The saved `deformation` feature stores a versioned recipe under `data.recipe`. Regeneration produces a mesh body and records diagnostics. The live path only:

1. Reads the solved attachment transforms and mapped joint values.
2. Compares them with the last inputs; unchanged envelopes reuse the mesh.
3. Samples the centreline and updates tube vertices, normals and bounds in C++.
4. Replaces that body's display mesh while preserving static assembly render batches.

No OCCT sweep/boolean, feature regeneration or Python execution occurs per motion frame. The same native sampler supplies the viewport, headless render and Python snapshots. A live mesh cannot be replaced by a close-up tessellation of its old shape.

Use `with d.batch("Flexible components", strict=True):` when creating/editing several recipes. The convenience methods defer their automatic summaries inside a batch. Reads that need geometry or resolve new joint dependencies remain checkpoints, just as with other features.

Resolution is bounded and fixed during motion: `sides=12` by default, allowed 6–32. A spring defaults to 32 intervals per turn; `samples` is its total interval count. For a cable, `samples=24` is per span. Maximums are 4,096 intervals per spring, 8,192 per cable and 128 cable controls. Increase resolution for exported snapshots when needed, then return to a lighter display recipe. Driving a spring's turn count does not silently change topology; a sampling warning appears if fewer than 16 intervals per turn remain.

## Demo and validation

Run [examples/live_deformation.py](../examples/live_deformation.py) from Python worker or the Scripts panel. It creates a private assembly-like document with a hinge, return spring, harness, and two saved poses. Its final `cc.app.show(d)` respects the document isolation rules when the user is working in another file.

Automated coverage:

- `tests/python/test_deformation.py`: live shapes, constant wire cross-section, drivers, renaming, persistence, nested attachments, undo/redo, locking, invalid inputs, watertight snapshots, export and batching.
- `tests/app/deformation_ui.py`: actual headless viewport updates, unchanged-mesh reuse, lock/revert/undo/playback, invalid-pose recovery, multiple views, and timed runs with 3 and 21 envelopes.
- Existing tendon, assembly, agent API and document-concurrency regressions.

Public snapshot test results are recorded in [release validation](validation.md).

# Projected Curve

Use **Solid → Create → Projected Curve** to create an associative 3D curve from planar sketches.
The result appears under **Construction** and in the timeline. It can be selected as the path of a
Sweep, Pipe or Path Pattern, or as a guide curve where a path is accepted.

## Sketch on Faces

1. Choose **Sketch on Faces**.
2. Pick the **Source Sketch** in the viewport, browser or timeline.
3. Select one or more **Projection Faces** on solid or surface bodies.
4. Set direction options, review the preview, and click **OK**.

The default direction is the source sketch's positive normal. **Reverse Projection** flips it;
**Both Directions** includes both sides. **Direction of Projection** optionally takes an axis,
straight edge, sketch line or plane normal. The direction must leave the sketch plane.

Projection is clipped to the selected faces, including their holes and boundaries. It creates
curves without splitting faces or changing the body's volume. A projection can produce several
disconnected curves, for example on opposite sides of a cylinder.

## Sketch on Sketch

Choose two sketches on non-parallel planes. Each sketch is extended along its own plane normal;
their intersection is the resulting 3D curve. Open and closed contours are supported, including
lines, arcs and splines. Construction geometry is omitted. Parallel planes and inputs with no
curve intersection report an error.

## Editing and reuse

Double-click the feature in the timeline or choose **Edit Feature** in its browser menu. Changing
source geometry or a referenced face rebuilds the result and downstream features. Occurrence
placements are captured with the references and follow later captured component movement.
The feature supports preview, undo/redo, suppression and normal design saving.

Connected output curves have separate references. Their ordering is deterministic by geometric
bounds; changes that add, remove or reorder disconnected branches may require reselection of a
particular branch. A downstream path must be one connected chain.

## Python

```python
projected = d.projected_curve("On surface", sketch, faces=selected_faces,
                              reverse=True)
spatial = d.projected_curve("Spatial path", plan, second_sketch=elevation)
d.pipe("Tube", path=spatial, diameter=2)

# Direction references and preview use the same feature implementation.
preview = d.projected_curve("Preview", sketch, faces=selected_faces,
                            direction="Z", both_directions=True, preview=True)

# Select one connected curve when a feature produces multiple branches.
d.pipe("Branch tube", path=projected.ref(0), diameter=1)
```

`d.projected_curves` returns each feature's ID, name, total length, edge count and connected curves.
Each connected curve includes its reference, length and sampled 3D points in the feature's local
component coordinates (mm). `result.curve` returns the reference when there is exactly one curve;
`result.ref(index)` selects a particular curve. Geometry is computed by the CAD kernel; sampled
points are inspection data, not the geometry used by downstream features.

The native feature type and command ID are `projected_curve`. Its data uses `mode="faces"` with
`source={"sketch": id}` and `faces=[references]`, or `mode="sketches"` with `source` and `target`
sketch references. Direction options are `direction`, `reverse` and `both_directions`.

Regression coverage: `tests/python/test_projected_curve.py` and `tests/app/projected_curve_ui.py`.

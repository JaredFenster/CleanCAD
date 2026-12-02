# Sketch projection and placed parts

Project uses the same coordinate preparation for its live preview, duplicate detection and committed geometry. A pick on a translated or rotated imported part retains its occurrence path and placement relative to the target sketch's component. The Points filter also compares the click with placed vertices, so it chooses the corner under the cursor.

Sketch geometry remains in its owning component's coordinates. The editor, visible sketch curves, profiles, points and sketch dragging apply that component's placement for display and mouse input. Projection calculations use the local model frame; they do not apply the display transform a second time. Editing uses the component's first instance, consistent with existing in-context reference capture.

## Project another sketch

While editing a sketch, open **Project** and click a visible curve or point from an earlier sketch. **Edges** and **Points** narrow the pick to that kind of entity. **Sketches** selects the entire source sketch; clicking its browser row does the same. Hidden sketches remain unavailable to viewport picking, but their browser rows can be selected explicitly.

Source curves keep their construction status. Whole-sketch projection includes standalone points as well as curves. Projection Link is on by default: source edits and occurrence placement changes update the projected geometry. Turn it off to keep a fixed copy. Preview, cancel, undo/redo and saved files use the existing projection workflow.

```python
source = d.sketch_of("Layout")
target = d.sketch("Mounting sketch", "XY")
projection = target.project(source)  # all curves and standalone points

# Select only particular entities:
target.project(source, curves=[line_id], points=[point_id])
# Freeze the projected result instead of following the source:
target.project(source, curves=[other_line_id], linked=False)
# Select a particular occurrence of a repeated component:
target.project(source.id + "@" + occurrence_path, curves=[line_id])
```

The source must precede the target in the timeline. Self-projection and forward dependencies are refused. To bring sketches from another document into this one, derive/import the source sketch first; projecting an arbitrary open document does not create an implicit cross-file link.

Existing placement semantics remain: a sketch plane created on an occurrence's face captures that face's placement at creation. Linked projections follow their source occurrence. Moving the source later can therefore move a projected curve within the original target plane.

Regression coverage: `test_sketch_projection.py` and `placed_projection_ui.py`, alongside the existing projection, assembly and reference-picking suites. Validation results are recorded in `docs/benchmarks/placed-projection-validation.json`.

Both Windows and Linux builds pass. Validation includes 138 Windows / 137 Linux native cases, 84 Python cases and 12 headless UI scripts per platform. The new tests contribute 10 API cases and 22 UI checks, including a usable projected closed profile and dragging/undoing a sketch in a rotated component.

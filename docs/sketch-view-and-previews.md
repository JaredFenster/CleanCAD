# Sketch views and feature previews

## Feature previews

Extrude and Revolve use the model's normal lighting and edges. Join takes the colour and
opacity of the first participating body. Fillet, Chamfer, Pattern and Mirror show their result
with the same shading as the finished feature. Cut, Intersect and Hole show the tool in red.
The Operation menu pairs Join and Cut with plus and minus symbols.

Drag the flat blue arrow by its shaft or head to change a distance or radius. Its base
marks the current value. It keeps the same size and shape as you zoom and orbit, and
becomes a small round grip when viewed straight down its axis.

A buried cutter shows through the model at 22% opacity. Hidden front and back faces share
one tint layer, so overlapping triangles cannot turn the preview into dark patches. Dragging
back through the sketch plane updates the visible and hidden passes together when the
operation changes. Shortening or cancelling the tool removes the old tint.

The renderer uses the tool mesh already prepared by the preview worker. It no longer walks the
cut's edges again or remeshes holes on the window thread. Arrow dragging transforms the same mesh
for both visible and hidden material. The fast tool-only preview remains: the exact boolean runs
when the operation is confirmed. A ghost shows the cutter's extent, including beyond the body;
it is not a shaded rendering of the finished cut walls.

Entering a sketch, or pressing either **Look At** button while sketching, keeps the nearer side
of the plane. Vertical and sloping planes put world Z up, regardless of the local axes stored on
the face. For planes within five degrees of horizontal, world Z cannot provide a useful screen-up
direction: CleanCAD instead chooses the closest quarter turn of the sketch axes. This keeps
horizontal/vertical drawing useful without forcing the old half-turn. Reopening an aligned sketch
retains its orientation. A quaternion camera flight follows the short rotation rather than
independently spinning yaw and roll near the top/bottom view.

These are view changes only. They do not change sketch coordinates, constraints, solid geometry,
saved feature definitions or undo history. Ordinary orbit and standard-view commands retain their
existing behaviour.

Run `scripts/test.py --tests cut_preview_ui extrude_drag_ui` for the current preview checks.
The [earlier camera and cut checks](benchmarks/preview-camera-validation.json) cover
rendered pixels in light/dark modes, hidden versus exposed material,
changing depth, cancellation, graphics-device recreation, entry from both sides of five plane
types, both Look At buttons, and drawing after alignment. See
[release validation](validation.md).

## Sketch editing

The green border follows the visible drawing area, including the right edge of the
browser. Collapsing the browser returns the border to the left below its header.
Origin plane names follow the projected blue outlines and stay upright as you orbit.

A dragged point follows the cursor when its constraints permit. A constrained point
slides along the allowed path. If a step would reverse a tangent or make the rest
of the sketch jump, the editor shortens that step or keeps the last valid position.
Escape cancels a drag. Releasing keeps the displayed points and radii in one undo
step. A new snap relationship is added only if it holds at that position.

Run `scripts/test.py --tests sketch_drag_ui sketch_solver_ui placed_projection_ui`
to exercise dragging, snapping, release, undo and the browser border.

# Sketch views and cut previews

Cut, intersect and hole previews use a muted red tint. The exposed cutter surface is stronger;
material behind the model has a faint, flat wash and subdued edges. Hidden front and back faces
share one tint layer, so overlapping triangles cannot turn the preview into dark red patches.
The body stays readable through the preview, and shortening or cancelling the tool removes the
old tint. Join previews keep their existing operation colour.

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

Validation covers actual rendered pixels in light/dark modes, hidden versus exposed material,
changing depth, cancellation, graphics-device recreation, entry from both sides of five plane
types, both Look At buttons, and drawing after alignment. See
[release validation](validation.md).

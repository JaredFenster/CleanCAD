# Professional interface and workspace themes

Preferences → **Interface** changes the toolbar and workspace immediately:

- 24 px tool icons by default; 20, 28 and 32 px are also available.
- Tool names below icons, with an option to turn labels off. Existing pins, command menus and shortcuts remain available.
- **Workbench** places command properties below the browser; **Precision** places them on the right.
- Context cursor badges identify faces, edges, vertices, navigation and active feature tools. Sketch tools use a crosshair;
  feature drag handles retain their grab cursors. Badges can be disabled.

Preferences > **Theme** offers four complete workspaces with previews:

- **Studio** uses a white ribbon and a pale blue-grey canvas (default).
- **Drafting:** warm white panels and a paper-like canvas.
- **Graphite** uses cool charcoal panels and a slate canvas.
- **Carbon:** deeper neutral charcoal surfaces.

All four themes use matte cream for new parts. Set **Default part colour** in **Preferences → Theme**
to use another colour. Grid lines are quieter, and panels, fields, menus and the timeline follow the chosen workspace. Colour retains its meaning for sketch states,
axes, selection and errors. The former colour-combination presets are replaced by these complete themes;
individual body/accent choices remain under the collapsed **Custom colours** section.
Legacy preferences migrate to Studio or Graphite according to their light/dark mode. Explicit model appearances
and materials remain unchanged. Once selected, a theme and its custom overrides persist across restarts.
The Light/Dark command pairs Studio with Graphite and Drafting with Carbon.

Python: `cc.app.theme(preset="studio")` (or `drafting`, `graphite`, `carbon`). Existing mode, body, accent and usage
arguments and the four-field return dictionary remain compatible. `cc.app.ui_state()["theme_profile"]` identifies
the workspace. Changing themes does not add undo steps or rebuild model geometry.

The Solid toolbar shows Component under Assemble. New Component is also in Create.
Find Point at Vertex in Construct and Insert Sketch from Assembly in Insert. Right-click
a menu command to pin it. Existing pins are preserved, and the toolbar scrolls horizontally
when they exceed the available width.

In the model view, broad reflections help distinguish curved surfaces and fillets. The fine
grid is subdued outside sketch mode. [Feature previews](sketch-view-and-previews.md) show
new material with the model's shading and cutters in red in all four workspaces.

The cursor uses the view's existing hover result and cached artwork; it performs no additional geometry picks or rebuilds.
Interface preferences do not edit the design or add undo steps.

Regression coverage: `tests/app/professional_ui.py`, the theme/icon C++ checks, existing theme, shortcut, feature and
navigation UI checks. All UI checks use the isolated headless runner in `scripts/test.py`.


## Sketch and extrusion workflow

A green border identifies the editor where a sketch is active. The Top, Front and Right plane names sit inside
the blue outlines and turn with the planes as you orbit. Labels fade when viewed edge-on. Use the browser eye to show a sketch inside a solid, then click its profile
through the solid in Extrude or Revolve. Hide the sketch to reach the uninterrupted face again.

- Drag left to right for a blue window that selects what it fully encloses. Drag right to left for a green
  crossing box that selects what it touches, including edges behind the visible surface. Shift adds and
  Ctrl toggles. Escape cancels the box. Start in empty space to avoid grabbing geometry or a handle.
- Box edges with **Fillet** or **Chamfer** active, regions for **Extrude**, or bodies for **Pattern**.
  Before starting a command, use **Select Edge Priority** to limit a window to edges.
- In a sketch, box several points with **Horizontal/Vertical** active. A wider group aligns horizontally
  and a taller group aligns vertically. You can also box the points first, then start the constraint.
  One Undo reverses the group. Drawing and Trim keep their usual drag gestures.
- Use a midline to divide a closed sketch into separately selectable regions. Use a construction line
  when you want a guide that leaves the profile whole.
- Select two circles or arcs and choose **Tangent Outer** for the outside span or **Tangent Inner** for the gap.
  Existing gap dimensions retain their original values.
- To fillet a center rectangle, click a corner with Sketch Fillet active. Press **Tab** to toggle the other
  three corners and **Enter** to apply a shared radius. Construction lines leave the perimeter connected.
- Use **Ctrl+C** to copy selected geometry, then **Ctrl+V** in the destination sketch. Click to place
  the copy or press **Escape** to cancel. The destination can be in another document.
- During a drag, the curves and constraints follow the pointer. Profile fills return after a short pause.
- Drag the rounded arrow to adjust distance or radius. Set **Taper Angle** in the Extrude dialog.
- Start a line on a segment or endpoint to see parallel and perpendicular guides. Move near a circle to reveal
  the four quadrants. A point placed on a quadrant follows both the circle and its center alignment.
- All five slot tools keep the snaps you use for placement and width. In an overall slot, the first two
  picks locate the outer tips. In a center-point arc slot, snapping the start fixes the radius for the
  next pick. Move near the intersection of that radius and the destination curve to attach the end.
- Drag a slot center onto a point or edge to join it. Drag the rounded edge up to a sketch line or circle
  and release when the **T** appears to keep the curves tangent. Hold **Alt** while dragging to skip snapping.
- On a planar support face, snap directly to an edge, vertex, straight midpoint or circular center. CleanCAD
  stores only the references you use. No extra profile loops appear in the sketch.
- Use **Concentric** on a sketch circle and a filleted corner of the supporting face, or **Tangent**
  on an arc and a straight or round edge. Hover to see the target edge, then click. You can pick either
  item first. Changing the part updates the linked reference. Undo removes a new reference with its constraint.
- Use **Dimension** to measure from sketch geometry to an edge of the supporting face. A slight movement
  during a click keeps the item you pressed. Start a selection box in empty space. Where a dimension line
  overlaps a sketch curve, the curve stays on top. Use **Select** to edit an overlapping dimension value.
- The first driving length can size the whole sketch. Later sizes can scale a free connected section around a
  fixed attachment. Multiple incompatible anchors leave the ordinary constraint solver in charge.
- For a circle sketched on a planar face, show the sketch and click inside the circle or on the surrounding
  face in Extrude. The outside selection follows closed contours in the visible sketches attached to that face.
- A cut through separate walls shows the removed spans in red and leaves the gap clear.

The end-to-end checks are in `tests/app/sketch_workflow_ui.py`, `tests/app/slot_snap_ui.py` and
`tests/app/sketch_support_ui.py`.

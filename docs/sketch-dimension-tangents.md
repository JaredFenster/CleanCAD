# Arc and circle distance dimensions

When placing a distance dimension from an arc or circle, right-click after selecting both
references to choose **Center**, **Tangent Inner**, or **Tangent Outer**. Right-click an
existing dimension to switch modes. The value updates to the current measurement and the
geometry stays in place.

- **Center** measures from the center. This is the default unless the two curves are concentric.
- **Tangent Inner** measures the near gap or overlap. For concentric curves it measures the
  difference between the radii and is the default.
- **Tangent Outer** adds the radius to the center distance, or both radii for two round curves.

For a line reference the distance is perpendicular to the line. Point and round-curve
references also support horizontal and vertical distances. Arcs use their supporting
circles, so the tangent witness point can lie beyond the drawn arc's ends.

In Python, use `s.distance(arc, point, 30, edge="tangent_far")` for **Tangent Outer**.
Use `edge="tangent_close"` or `edge="tangent"` for **Tangent Inner** and `edge="center"`
for **Center**. Existing drawings keep their saved tangent choices through edits,
save and reopen, and undo and redo. Standalone arc radius and circle diameter
dimensions retain their existing menu.

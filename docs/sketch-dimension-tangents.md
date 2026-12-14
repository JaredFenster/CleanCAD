# Arc and circle distance dimensions

When placing a distance dimension from an arc or circle, right-click after selecting both
references to choose **Center**, **Tangent Close**, or **Tangent Far**. The same choices are
available by right-clicking an existing dimension. Switching an existing dimension keeps
the geometry in place and changes its value to the current measurement in the selected mode.

Center measures from the center. Tangent Close keeps the existing near-edge measurement,
including its inside/overlap behavior. Tangent Far measures from the opposite side: it adds
the radius to the center distance, or both radii when measuring between two round curves.
For a line reference the distance is perpendicular to the line. Point and round-curve
references also support horizontal and vertical distances. Arcs use their supporting
circles, so the far witness point can lie beyond the drawn arc's ends.

Python uses `s.distance(arc, point, 30, edge="tangent_far")`. The other modes are `"center"`
and `"tangent_close"`; the existing `"tangent"` spelling remains an alias for Close.
Old saved tangent dimensions retain their behavior. The mode survives save/reopen and
undo/redo. Standalone arc radius and circle diameter dimensions retain their existing menu.

Validated on Windows with `scripts/test.py`: 25 tangent API cases, three midpoint cases,
10 sketch cases, 50 checks across `edge_ui`, `dimmenu_ui` and `regress_ui` (D3D11), and all
153 native tests. Screenshots verify the far witnesses for an arc, circle and line reference.

# Fillet edges and shell preparation

The viewport used to hide an edge whenever two adjacent B-spline faces had nearly
matching normals. That also hid the outlines of spline fillets. Tessellation now
checks both normals and the world-space curvature tensor. Tangent fillet boundaries
and shallow creases remain visible. Smooth subdivisions remain hidden. Mirrored
faces use the same rule. A closed ring shared by distinct faces stays visible and
selectable even when the two faces have matching curvature. The closing seam of
a single cylinder stays hidden.

A closed, valid solid is not necessarily supported by the offset algorithm. OCCT
rejects faces whose underlying spline has internal C0 knots, even when the solid
is watertight and the requested wall is small. Shell now divides such faces into
C1 patches before offsetting, maps the selected opening through that division,
and composes the division and offset histories for downstream references. This
does not smooth the loft. The divider uses a 1e-7 mm tolerance; validity and a
numerical volume comparison guard the prepared solid. Both open and closed shells
are covered. The cache key changes so saved Shell failures rebuild.

This preparation resolves the C0 rejection, not every offset failure. Tight bends,
small features and self-intersections can still prevent a valid shell. Failed
offsets report an error instead of accepting empty, unchanged or invalid geometry.

Validation coverage is in
[release validation](validation.md).

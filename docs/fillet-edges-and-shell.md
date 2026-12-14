# Fillet edges and shell preparation

The viewport used to hide an edge whenever two adjacent B-spline faces had nearly
matching normals. That also hid the outlines of spline fillets. Tessellation now
checks both normals and the world-space curvature tensor. Tangent fillet boundaries
and shallow creases remain visible; smooth subdivisions remain hidden. Mirrored
faces use the same rule. Mesh format 6 invalidates old individual meshes and packs.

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

## Multiple planar openings

If the direct thick-solid builder cannot join the openings, the fallback builds
and validates the complete offset first. It then intersects the retained wall
supports with the bands between the offset caps and the selected opening planes.
Only the cells touching the offset caps become cavity extensions. Tapered and
filleted walls therefore continue to the openings with their offset geometry;
extruding the cap outlines would change their thickness near the rims.

Offset spline faces retain their original support domain. The fallback re-trims
that exact support, without approximating the fillet. At a tangent cap/fillet
join it closes the wall's end along its normal. The opening must reach its target
plane, cover the complete cap, and leave one valid connected solid. Boolean
operations preserve their inputs because the cavity and opening cells share
geometry. Feature history includes both the existing walls and their extensions.
The shell cache version invalidates saved results from the earlier prism fallback.

Windows validation on 2026-12-14: all 153 native cases, 17 `test_features2` cases
and 39 `solid_ui` checks pass. The native shell/fillet regression has 1,226
assertions, including the five-opening slotted cup at its original and rotated
placements, bounded edge tolerances, opening connectivity, and thickness within
0.01 mm of both opening planes. It uses generated geometry, not a user design.

An additional private model check samples 3,039 points around the five rims
against the exact original/offset wall supports. The corrected result stays
within 2e-4 mm at every sample; the earlier prism result fails 2,827 samples,
with a maximum discrepancy of 0.188 mm. Saved-file reload, a downstream chamfer,
undo and redo also pass. These checks establish this model and the regression
cases; tight curvature and offset self-intersections remain possible failures.

Validation coverage is in
[release validation](validation.md).

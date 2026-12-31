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

## Multiple planar openings

The OCCT overlay repairs two defects in the native thick-solid builder. An open
intersection crossing a cone's periodic seam could be trimmed to its long
complementary arc. The resulting edges did not join, and shell cleanup discarded
the affected faces. The builder now unwraps the parameters around the original
edge's interior point before selecting the interval.

Extending a boundary also changed its parameter range without always extending
its bounded 3D curve and pcurves. Native finalization now reconstructs those
representations from an existing surface curve that covers the complete range,
preserves their periodic UV branch, and recomputes parameter consistency. Shared
edge identities remain intact. The repair does not change offset wall supports
or bypass validity checks.

The five-opening tapered, filleted model now succeeds through
`BRepOffsetAPI_MakeThickSolid::MakeThickSolidByJoin` directly. The application does
not use its opening-cell fallback for this case. The dependency patch is applied
by the [versioned overlay](../packaging/ports/opencascade/README.md); the Shell
cache version changes so saved results rebuild with it.

### Remaining fallback and scope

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
This fallback remains for unrelated native limitations, including tangent caps
and some cases where small fillets disappear. Its presence is not evidence that
the native builder succeeded; the periodic-rim regression therefore invokes the
public OCCT API before exercising CleanCAD.

Windows validation on 2026-12-14: all 153 native cases, 17 `test_features2` cases
and 39 `solid_ui` checks pass. The shell/fillet regression has 2,496 assertions,
including both the previous small-fillet fixture and a new fixture with its cone
seam through a retained cap. Both run at original and rotated placements and
check validity, bounded edge tolerances, opening connectivity, and thickness
within 0.01 mm of both opening planes. The new direct-kernel check fails with the
original OCCT DLL and passes with the repaired DLL. It uses generated geometry,
not a user design. The original fixture keeps its 2e-4 mm edge-tolerance bound;
the new native intersection fixture is bounded at 3e-3 mm.

The private five-opening model's native result is one valid solid with 109 faces
and 280 edges. All 408 sampled rim-wall points lie on the exact original/offset
supports, with a maximum distance of 4.59e-14 mm. Its maximum edge tolerance is
9.28e-4 mm. Saved-file reload, a downstream chamfer, undo and redo also pass.
The open document was rebuilt with the repaired worker, inspected and released.

Earlier fallback validation sampled 3,039 rim points; its wall-intersection
result passed while the superseded prism result failed 2,827 samples, reaching
0.188 mm discrepancy. The native result requires neither opening construction.
These checks establish the tested cases, not universal offset support. Linux and
a complete vcpkg overlay rebuild were not run locally for this change; the local
Windows check rebuilt all TKOffset implementation files against OCCT 8.0.1.
See [native kernel validation](benchmarks/native-shell-kernel-validation.json).

Validation coverage is in
[release validation](validation.md).

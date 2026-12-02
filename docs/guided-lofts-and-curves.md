# Guided lofts and curve controls

Solid **Loft** and **Surface Loft** now have **Guide Curves**. Every guide must intersect every section, in section order.
Use the existing **Pierce** relation to connect a sketch point to a spatial guide. Pick guides in the viewport or click their
rows under **Construction** while the guide field is active. A complete sketch chain can also be selected from the browser.
Use **Composite Curve** when several edges or sketch curves should form one guide.

In Surface Loft's **Sections**, and both lofts' **Guide Curves**, individually selected segments that meet at their
endpoints now join into one chain. A line and its tangent arc count as one section; two tangent segments connecting the
sections count as one guide. This also works for model edges, generated curves, and preselection. Segments need to be
connected, but do not have to be tangent. Unselected adjacent edges are not added automatically.

The dropdown under each field controls grouping. **Automatic: join connected** is the default. Choose **New section**
or **New guide** to start a separate chain even where it touches an existing chain; subsequent picks go into that new
chain. Choose an existing numbered section/guide to add segments to it, or return to Automatic. Each group and each
segment has its own remove button. Clicking a selected segment again removes only that segment. Groups retain their
order and survive timeline editing, save/reopen and undo/redo. Disconnected or branched groups report an error.

```python
right = d.curve_through_xyz("Right guide", [(5, 0, 0), (7, 0, 10), (5, 0, 20)])
left = d.curve_through_xyz("Left guide", [(-5, 0, 0), (-8, 0, 10), (-5, 0, 20)])
d.loft("Guided solid", [bottom_sketch, top_sketch], guides=[right, left])
d.surface_loft("Guided skin", [bottom_sketch, top_sketch], guides=[right, left])
```

The example profiles are radius-five circles on XY and an XY plane offset 20 mm. Solid sections can also be planar body
faces. Surface sections can be open or closed chains. For a guide made from several references, pass a nested list:
`guides=[[sketch.ref(a), sketch.ref(b)], other_guide]`. `rails=` is an alias for `guides=`; every rail is now used.
Existing definitions containing `rails` also use the guide network and load into the Guide Curves field when edited.
Old models that relied on a rail behaving as a spine should use **Centerline** instead.

Guided lofts construct a Gordon surface from the complete section/guide network, then trim it into named B-rep patches.
The profiles and guides are parameterized by arc length, with monotone cubic maps aligning all their intersections.
Natural cubic interpolation blends sections and guides; closed profiles use periodic interpolation around the seam.
This controls the interior shape in both directions instead of independently filling each boundary loop. Splitting a
smooth input curve into more edges preserves its geometric correspondence within the fit tolerance.

The surface is represented by adaptively sampled bicubic Hermite spans. Redundant knots are removed so downstream
offset/thicken tools recognize C1 joins on smooth inputs. Genuine corners in the input are retained. All patches are
trimmed from the same surface, so sewing does not have to invent continuity between neighboring patches.
The reported sampled constraint error must meet **Guide Tolerance** (default 0.01 mm; allowed 0.000001–1 mm).
Intersections must be within the smaller of that
tolerance and 0.00001 mm. One guide on a closed section adds an implicit opposite boundary; an open section adds implicit
end boundaries where required. Those free boundaries carry the nearest guide's bend, with offsets interpolated between
corresponding section points; constant offsets preserve an exact translated guide. Open section directions are aligned
before creating boundaries, including when only one guide is supplied. Hole counts must match;
guides control the outer boundary, and corresponding holes use section lofts. Solid loft operations still include New,
Join, Cut and Intersect.

Smooth inputs produce tangent-continuous joins across the network's internal patch boundaries, including the closed seam.
This does not impose G1/G2 conditions against external support faces. G1/G2 start/end controls, editable synchronization
handles, and point/apex sections with guides remain unsupported. Guides must remain distinct,
must not intersect each other, and cannot be combined with Centerline, Ruled, Closed-around, or the separate surface Fit
Tolerance. These combinations report an error. The bounded implementation accepts 1–32 guides and 2–64 sections; a
network the kernel cannot satisfy is rejected. Curve fitting is bounded to 128 spans per direction and 100,000 initial
control points; overly dense networks report a request to simplify curves or increase tolerance. Boundary samples and
interior Jacobian checks reject inaccurate or locally collapsed/inverted approximations. These checks do not prove the
absence of global self-intersections or guarantee a preferred aesthetic shape for arbitrary input networks.
Unguided lofts keep their existing construction. Saved caches containing guided lofts made by the former boundary-filling
implementation are invalidated, so reopening a saved design uses the new surface construction. See the
[release validation](validation.md) for shape, continuity and downstream tests.

Curvature alone is allowed. The old straight implicit boundary could cross a single bent guide and incorrectly report
“Loft guide curves intersect or overlap between sections.” The carried boundaries avoid that false refusal. Actual
intersections between selected guides identify the two guide numbers. If a generated boundary still meets a guide in
an ambiguous network, the message asks for another guide to control that side. See the
[release validation](validation.md).

**Surface Loft** also now supports **Centerline**, using the complete selected chain, and **Closed**, which connects the
last section back to the first (at least three sections). Editing a surface loft retains every segment of grouped sections.
Solid centerlines likewise retain their complete Python input chain. Disconnected or branched path selections are rejected
instead of allowing the kernel to use a partial wire.

## Reusable spatial curves

The three new commands are in **Solid → Create → Curves**, with preview, timeline editing, normal undo/redo and saved history:

| Command | Behavior | Python |
| --- | --- | --- |
| Composite Curve | An exact connected chain of referenced sketch curves, generated curves and model edges; follows source changes. | `d.composite_curve("Path", curves=[...])` |
| Curve Through XYZ Points | A spatial interpolating spline or polyline from an editable XYZ table. Cells accept length expressions and parameters; the table supports add/remove, paste and import. An optional plane sets the coordinate frame. | `d.curve_through_xyz("Curve", points=[...], plane="XY", interpolation="spline", closed=False)` |
| Curve Through Reference Points | An interpolating spline or polyline through ordered sketch points, construction points or body vertices. References follow their sources. | `d.curve_through_points("Curve", points=[s.ref(p), vertex, datum], closed=False)` |

Point curves take 2–500 points; closed curves need at least three distinct points. Spline closure is periodic; polyline
closure adds the last segment. Adjacent duplicate points are rejected. These results work as sweep/pipe paths, loft guides
and other curve inputs. Generated-curve and helix length readouts now use adaptive kernel integration rather than coarse
mass-property integration, which could differ noticeably for curved splines and ellipses.

## Sketch controls

**Equal Curve Length** is in the Constraints menu. It makes finite curve lengths equal, including mixed lines, circles,
arcs, ellipses, splines, fit splines and conics. The existing **Equal** relation keeps its original meaning: line lengths or
circle/arc radii. Select two curves, or preselect several to match each to the first.

**Path Length** is in the sketch Create menu. Select curves, click empty space to place the total, then enter its value.
It measures the sum of selected finite curves; they need not form one connected chain. A driven dimension displays the
current sum without constraining it. Dimensions are editable parameters and participate in conflict/redundancy handling.

```python
s.equal_length(line, spline)
parameter = s.path_length([line, arc], "80 mm")
s.path_length([line, arc], driven=True)
d.set(**{parameter: "85 mm"})
s.perpendicular(line, spline)  # normal to the nearer spline endpoint; endpoint choice is retained
```

Perpendicular now accepts a line and a control-point spline, conic, or fit spline with an endpoint tangent handle. For a
fit spline, create that handle with `start_handle=` or `end_handle=`. Finite lengths use analytic line/circle/arc formulas
and adaptive quadrature of spline/ellipse derivatives. Nonlinear length constraints retain the sketch solver's existing
64-local-variable limit per equation; reference dimensions do not consume solver equations.

## SOLIDWORKS comparison and audit scope

The pass was checked against the official [guide-curve loft recommendations](https://help.solidworks.com/2025/English/SolidWorks/sldworks/c_Recommendations_Lofts_Guide_Curves.htm),
[3D curve tool overview](https://help.solidworks.com/2026/english/solidworks/sldworks/c_Curves_Top.htm),
[Equal Curve Length relations](https://help.solidworks.com/2025/English/SolidWorks/sldworks/c_Equal_Curve_Length_Parametric_Relations.htm),
and [Path Length dimensions](https://help.solidworks.com/2023/english/SolidWorks/sldworks/HIDD_DVE_SKETCH_LOOP_PROP.htm).
The scope is these modeling workflows, not complete SOLIDWORKS parity. Pierce, Projected Curve, Boundary Surface,
Ruled Surface, Untrim, Surface Extend, Intersection Curve, Equation Driven Curve, and the other tools in
[More Complex Tools](engineering-tools.md) were already present and were not duplicated.

The remaining guide-loft limits above are deliberate, visible restrictions. Other SOLIDWORKS controls such as loft end
tangency and curvature conditions remain separate work. Regression tests are `test_guided_loft`, `test_curve_controls`
and `curve_controls_ui`, alongside Pierce and the surrounding surface/sketch suites. See the
[release validation](validation.md) for the public snapshot build, test counts and scope.

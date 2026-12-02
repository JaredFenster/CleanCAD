# Engineering curves, surfaces, patterns and enclosure tools

These twenty tools are native timeline features, available from the menus and Python. They support
preview, editing, suppression, undo/redo and `.ccd` persistence. Their geometry rebuilds from the
saved inputs; no Python callback is required when reopening a model.

## Where to find them

| Menu | Tool | What it does |
| --- | --- | --- |
| Solid > Create > Curves | Equation Driven Curve | Builds a spatial curve from `x(t)`, `y(t)` and `z(t)`. |
| Solid > Create > Curves | Intersection Curve | Finds the intersection of two sets of trimmed faces. |
| Solid > Create > Curves | Spline on Surface | Interpolates normalized UV points while staying on a selected face. |
| Solid > Create > Curves | Face Curves | Extracts trimmed U/V isoparametric curves from a face. |
| Solid > Create > Curves | Offset on Surface | Offsets a curve by signed geodesic distance along its supporting surface. |
| Surface > Create | Boundary Surface | Fits a surface constrained by two ordered families of curves. |
| Surface > Create | Ruled Surface | Extends edges along normal, tangent, tapered or fixed-vector generators. |
| Surface > Modify | Surface Flatten | Makes a flat template from one trimmed face and reports residual distortion. |
| Solid / Surface > Modify | Freeform | Moves surface control locations while holding boundary position, tangency or curvature. |
| Solid > Modify | Flex | Bends, twists, tapers or stretches bodies within a selected axial interval. |
| Solid > Modify | Indent | Makes a tool-body recess with clearance, optionally surrounded by an added pocket wall. |
| Solid > Modify | Dome | Bulges the center of a face, or dishes it with a negative height. |
| Solid > Create > Pattern | Fill Pattern | Fills a planar boundary with a regular or staggered grid of seeds. |
| Solid > Create > Pattern | Variable Pattern | Rebuilds each seed instance with different dimension values. |
| Solid > Create > Pattern | Sketch Driven Pattern | Positions seed copies at sketch points. |
| Solid > Create > Pattern | Table Driven Pattern | Positions seed copies from a coordinate table or CSV file. |
| Solid > Create > Fastening Features | Lip and Groove | Adds a lip and cuts a matching recess along a closed planar rim. |
| Solid > Create > Fastening Features | Snap Hook | Builds a drafted cantilever hook and optionally cuts its receiving pocket. |
| Solid > Create > Fastening Features | Mounting Boss | Adds a hollow or solid boss, draft and radial reinforcing ribs. |
| Solid > Create > Fastening Features | Vent | Cuts grille openings while retaining a frame, ribs and cross supports. |

The new curve features appear under Construction. They can supply a Pipe or Sweep path, a loft
guide or another operation accepting curves. Select one connected branch when the result has
several. Branch numbering can change when an upstream edit changes the number of intersections.
Projected Curve remains available separately; see [Projected Curve](projected-curves.md).

Double-click a timeline feature to edit it. Coordinate/control tables support cell editing, adding
and removing rows, and pasting or importing comma/tab-separated rows without a header. The UI
accepts up to 500 rows. Body fields also accept clicks on body rows in the browser.

## Curves

```python
path = d.equation_curve("Route", x="10*cos(t)", y="10*sin(t)", z="2*t",
                        start=0, end="2*pi", tolerance=0.01)
d.pipe("Tube", path=path, diameter=1)

seam = d.spline_on_surface("Seam", face=side_face,
                          points=[(.1, .2), (.3, .8), (.7, .5)])
margin = d.offset_on_surface("Margin", face=side_face, curves=seam, distance=2)
grid = d.face_curves("Sections", face=side_face, u_count=4, v_count=3)
intersection = d.intersection_curve("Intersection", faces=first_faces, tools=second_faces)
```

Equation coordinates are millimetres. Length parameters and explicit units are accepted too.
`t` is local to the equation and unitless. Bare trigonometric arguments use radians here; ordinary
CleanCAD dimension expressions keep their existing degree convention. Closed equations become
closed curves. Adaptive sampling and interpolation reject singularities and curves exceeding the
sample limit; tolerance controls the sampled geometric error, not a symbolic proof over all `t`.

Spline on Surface uses the face's normalized parameter rectangle (`0..1` in each direction),
not distances across the face. Points and the interpolated curve must remain within its trimmed
boundary. Offset on Surface currently uses geodesic offsets on one face. Cross-face continuation
and a separate Euclidean-offset mode are not provided. Singular surfaces, trimmed-edge crossings
and offsets that cannot be represented within the sampling limits report errors.

`d.curve_features` describes all generated curve features; `d.projected_curves` retains its
Projected Curve-only meaning. A returned curve handle has `.curves`, `.curve` and `.ref(index)`.
Inspection points are sampled display data; downstream features use the kernel curves.

## Patterns

```python
d.table_pattern("Mounts", bodies=[seed_body], anchor=(0, 0, 0),
                positions=[(20, 0, 0), (40, 10, 0)])
d.sketch_pattern("Locations", bodies=[seed_body], sketch=point_sketch)
d.fill_pattern("Perforations", features=[cut_feature], boundary=top_face,
               spacing=8, spacing2=6, margin=2, stagger=True)
d.variable_pattern("Heights", feature=box_feature, parameter="height",
                   instances=[[10, 0, 0, 4], [20, 0, 0, 6]])
```

Table positions are absolute coordinates on the selected plane. The anchor defaults to the seed
bounding-box center; a picked anchor gives explicit placement. Coincident copies, including a
copy at the original anchor, are omitted. `positions` also accepts a CSV/TSV file path in Python.
Sketch patterns use non-origin sketch points, including curve endpoints, or selected `points=`
references through Python. Upstream point edits update the pattern.

Fill Pattern uses a conservative circular footprint around the seeds' bounding box to keep
copies inside the face and away from holes. It can leave more space than a shape-specific nesting
algorithm. Layouts are bounded to 10,000 candidate positions and 2,000 instances.

Variable Pattern supports extrude, revolve, sweep, loft, primitive and hole seeds with stored
numeric dimensions. The UI varies one named dimension; Python also accepts instance dictionaries
such as `{"offset": [20, 0, 0], "dimensions": {"height": 8, "width": 3}}`. Offsets are relative
to the seed in component coordinates. Each instance is rebuilt independently, then repeats the
seed's join/cut/new operation. It does not modify the original seed or global parameters. It
does not vary arbitrary sketch constraints or a chain of dependent features. Maximum: 500 rows.

## Surfaces and body shaping

Boundary Surface takes two ordered families. The first/last curve in each family form the outer
boundary; any intermediate curves constrain the interior. Position continuity needs no support
faces. Tangent/curvature continuity requires corresponding boundary support faces. The result is
a surface body; stitch/thicken it as needed.

Ruled Surface requires edges lying on a support face for normal/tangent/tapered modes. Fixed-vector
mode accepts independent curves. Reverse changes the extension side.

Surface Flatten works on **one face at a time** and creates a planar surface body without replacing
the source. It relaxes a triangulated parameterization and reconstructs its outer/inner boundaries.
Details report `maximum_edge_strain`, `rms_edge_strain`, `vertices` and `boundary_tolerance`.
These measure the sampled flattening distortion, not material stress or manufacturing allowance.
It is not a multi-face cloth or sheet-metal solver. Difficult seams may need splitting first;
flipped triangles or invalid outlines are rejected. Use smaller boundary tolerance for finer
templates, within the 20,000-vertex cap.

Freeform uses `[u, v, dx, dy, dz]` rows: normalized interior UV coordinates and component-local
displacements in millimetres. It supports up to 500 controls and one face with a single closed
boundary. Position, tangent and curvature refer to that boundary. Dome uses a normal displacement
at the UV center with a fixed boundary. These are fitted B-spline patches, not guaranteed spherical
caps. Excessive deformation or a patch that cannot close the original solid reports an error.

Flex uses the selected plane's Z axis and `start`/`end` trim positions. Bend/twist use `angle`;
taper uses the end scale `factor`; stretch uses added length `amount`. Geometry outside the interval
continues from the transformed end. The result is a fitted B-rep, with sampled approximation error
reported in feature details. Invalid/inverted solids are rejected. Face names are carried through
Flex, Freeform and Dome so downstream references can follow the reshaped faces.

## Enclosures

Mounting Boss and Snap Hook use a support plane/planar face and local center coordinates. A selected
face uses its area centroid as the local origin; a construction plane keeps its defined origin. Join
adds them to touching bodies; New Body keeps them separate. Boss ribs are radial triangular webs.
The snap's receiving pocket is cut into the selected receiver using the same hook placement and
clearance. These tools generate geometry; they do not calculate snap forces or material fatigue.

Lip and Groove takes a single closed planar rim. Select the lip body, groove body, or both; a
standalone lip can also be created. Width, height, clearance, draft and reverse control the result.
Concave rims whose offsets self-intersect may need a wider bend radius or smaller width.

Indent preserves its tool bodies. Cut Recess subtracts their clearance envelope; Pocket with Wall
first adds a thickness envelope, then subtracts the clearance envelope. This is a solid pocket
operation, not a forming simulation or a general constant-thickness offset of a target shell.

Vent follows a planar face boundary and cuts inward by its depth (Reverse changes the side).
Frame width, rib count/width and cross-support count/width define the grille. Its details report
`open_area_mm2` and `open_fraction` relative to the selected face. Existing holes remain excluded.

## Validation

Feature/API coverage lives in `tests/python/test_engineering_tools.py`; native dialog, preview,
table, browser and history coverage lives in `tests/app/engineering_tools_ui.py`. Use
`scripts/test.py --tests test_engineering_tools engineering_tools_ui` with the built environment.
`CLEANCAD_SWEEP=1` additionally checks every test design through save/reopen and full undo/redo;
set `CLEANCAD_SWEEP_LOG` to the desired result path and inspect that log for round-trip failures.

See [release validation](validation.md) for the public snapshot test scope and results.

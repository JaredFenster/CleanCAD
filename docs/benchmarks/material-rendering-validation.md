# Material rendering and navigation repair

Validated on 2026-12-05, Windows x64, NVIDIA GeForce RTX 2060, Qt 6.11.3/D3D11.
Baseline: public release 1.0, revision `1355399376e7999c36fcc4d0d918d74b6ffea226`.

## Changes

- Preserve OCCT face UV coordinates in tessellated meshes. Version 7 mesh caches
  store them; version 6 caches remain readable and project each distinct node once.
- Prepare finishes, textures and decals on one background worker per editor.
  Coalesce pending requests, reject obsolete results, and reuse unchanged material
  geometry through shared immutable buffers. Navigation no longer maps spline
  surfaces on the window thread. Attachments only draw against their source mesh.
- Generate mipmaps and use repeating texture samplers instead of shader `fract`.
  Centroid interpolation preserves covered-edge samples; normal derivatives filter
  specular detail, and roughness limits the artificial white grazing reflection.
- Captures wait for materials after mesh refinement, including secondary views.
  The capture wait pumps events and has a 30-second limit; normal navigation does
  not wait for material preparation.

## Reproduction

`tests/app/material_navigation_ui.py` builds its own block, torus and curved loft.
It checks opaque material coverage, matte grazing edges, subpixel texture filtering,
zoom responsiveness, completed captures, rapid material changes, document switching
and graphics reset. Run with:

```text
python scripts/test.py --tests material_navigation_ui --build-dir <build> --api d3d11 --cold-cache
```

The release baseline fails the grazing-rim, texture-filtering and navigation checks.
The repaired build passes all eight checks with a fresh mesh cache:

| Measurement | Release 1.0 | Repaired build |
| --- | ---: | ---: |
| Bright pixels around the matte black torus in the checked region | 449 | 0 |
| Min/max red channel of the minified checker patch | 10 / 221 | 115 / 115 |
| First loft zoom call, including an intentional 180 ms wait | 3,379 ms | 183 ms |
| Window stalls over 250 ms during the loft navigation sequence | Present | None |

These are individual local captures and timings, not an FPS or latency guarantee.

## Regression coverage

- 152 native CTest cases pass, including UV persistence, legacy-cache reading,
  mixed mesh append, and native/fallback mapping agreement on periodic surfaces.
- 81 Python cases pass: `test_surface_appearance`, `test_pictures_parts`,
  `test_remesh_equivalence`, `test_mesh_tab`.
- Nine D3D11 UI scripts pass, totaling 211 checks: `material_navigation_ui`,
  `surface_appearance_ui`, `appearance_ui`, `appearance_paint_ui`, `picture_ui`,
  `graphics_reset_ui`, `screenshot_ui`, `display_controls_ui`, `view_navigation_ui`.

The Windows offscreen OpenGL attempt could not create a graphics device, before
rendering the fixtures. OpenGL, Vulkan and Linux are not validated by this run.
Geometry, document feature definitions and modeling operations are unchanged.

## Follow-up: color boundary during orthographic close-ups

The material shader previously zeroed the view-space position's X/Y components
for orthographic lighting but retained Z. Orthographic projection deliberately
continues displaying geometry on both sides of its nominal eye plane during close
zooms. Normalizing that position reversed the lighting direction when Z crossed
zero, producing a moving color boundary on surfaces. The material shader now uses
a constant orthographic viewing direction, as the ordinary solid shader does.
Perspective continues using the actual surface-to-eye vector.

`material_zoom_color_ui` reproduces this with a sloping planar face, samples three
finishes from 1x to 32x zoom, and verifies that the eye crosses the sampled surface.
Against `a8616f4`, the maximum channel shifts were 10 (gold), 21 (steel) and 26
(satin). With the correction, all three shifts are zero. A separate perspective
sample still changes from RGB (127,130,135) to (179,183,189) as its reflection angle
changes. Projection switching and graphics reset restore the original finish.

The follow-up passes 118 checks across five D3D11 UI scripts:
`material_zoom_color_ui`, `material_navigation_ui`, `surface_appearance_ui`,
`close_view_ui`, and `screenshot_ui`. The existing platform limits above still apply.

## Follow-up: live refinement flicker and visible-edge fringes

Finer meshes previously became visible before their background-prepared finishes.
The source-mesh guard then hid the old finish until its replacement arrived,
briefly exposing the plain body color. The viewport now retains the last complete
mesh/finish pair for an unchanged B-rep while preparing the desired tessellation.
It publishes the new pair together and immediately synchronizes secondary views.
Geometry edits invalidate the retained pair; clearing a finish releases it.

Visible edges also previously wrote depth before finishes were drawn. Even the
soft, partly transparent edge fringes masked the later material pass, leaving pale
steps on dark surfaces. Surface colors, finishes and decals now draw before edges.

`material_edges_refinement_ui` uses generated fixtures and captures live frames
through the markup canvas, whose capture does not wait for material preparation.
Against `810e1a3`, a 25-part torus assembly shows five white frames in 60 captures
while its drawn triangle count grows from 474,500 to 1,885,000. The fixed run shows
zero white frames over the same refinement. A dark textured block in visible-edge
mode drops from 727 bright fringe pixels to zero. The test also checks a curved
edge, a same-body geometry edit, and finish removal.

Twelve D3D11 UI scripts pass, totaling 245 checks: `material_edges_refinement_ui`,
`material_navigation_ui`, `material_zoom_color_ui`, `surface_appearance_ui`,
`appearance_ui`, `appearance_paint_ui`, `picture_ui`, `graphics_reset_ui`,
`screenshot_ui`, `display_controls_ui`, `view_navigation_ui`, and `agent_markup_ui`.
The graphics-reset texture comparison permits one byte of channel rounding, as
the visibility-restoration check already does: the initial strict comparison
found one differing byte out of 2,918,400, with a delta of one.

The large repeated-torus stress fixture still logs a roughly 290 ms frame/upload
stall at its finest transition; this fix does not eliminate GPU upload costs.
The existing platform limits above still apply.

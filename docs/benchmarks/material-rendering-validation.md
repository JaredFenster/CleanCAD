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

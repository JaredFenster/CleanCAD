# Public source validation

Validation for the public snapshot is performed from its own source tree, using
isolated application state and generated test models. Test logs and temporary CAD
files are kept outside the published source. This page records the checks run for
the initial public release; it does not claim every platform or workflow is covered.

## Reproduce

The [1.1.1 release](releases/1.1.1.md) adds generated Git projects, local push and pull tests,
imported spline optimization and a cursor check for split workspaces. The Git tests use
temporary local repositories. Run the same checks as the desktop workflow with Git on PATH.

```sh
python scripts/test.py --build-dir build/release --tests test_git_project test_git_panel git_panel_ui test_solid_loft_knots optimize_surfaces_ui workspace_sketch_cursor_ui reference_repair_ui
```

The [1.1.0 release](releases/1.1.0.md) adds checks for sketch selection, snapping, the clipboard,
dragging, dimensions, extrusion profiles, hole depths and fillet groups. The desktop workflow runs
these checks on Windows and Linux before publishing the two downloads. Run the same group locally
from the source directory with a configured build as follows.

```sh
python scripts/test.py --build-dir build/release --tests test_fillet_groups test_hole_extents test_junction_fillet test_midline_profiles test_sketch_solver test_sketch_policy test_sketch_tools sketch_similar_ui sketch_workflow_ui slot_snap_ui sketch_support_ui sketch_clipboard_ui sketch_group_drag_ui dimension_placement_ui hole_depth_ui tangent_span_ui
```

For the 1.0.1 material rendering changes, see the
[rendering validation report](benchmarks/material-rendering-validation.md). The desktop workflow
also runs the new navigation, close-zoom color and live-refinement regressions on Windows D3D11
and Linux OpenGL and Vulkan before publishing downloads.

Build with the instructions in [getting started](getting-started.md), then run:

```sh
python scripts/test.py --kind cpp
python -m unittest discover -s tests -p test_runner.py
python -m unittest discover -s tests -p test_spacemouse_logitech.py
python scripts/test.py --tests test_surface_appearance test_materials test_weldment_mold test_loft_network test_surface_identity test_release_updates
```

Pass `--build-dir` for a nonstandard build. See [MCP development checks](mcp.md#development-checks)
for protocol, session ownership, cancellation, bridge, and real-app integration coverage.
The [desktop workflow](../.github/workflows/build-release.yml) builds and tests both
platforms before publishing portable downloads. Hosted checks are identified by the
public commit and retain their own test artifacts.

## Scope

The relevant regression suites cover appearances and skins, weldment tools, guided
lofts, surface/solid identity, fillet outlines and shell preparation, agent ownership,
the external automation interface, MCP sessions, and public update downloads.

Physical multi-monitor dragging and hardware mouse feel require manual testing.
External automation uses the documented session and bridge interfaces.

## Initial public snapshot results

Validated locally on Windows and Linux on 2026-12-01.

| Check | Windows (D3D11 UI) | Linux (OpenGL UI) |
| --- | ---: | ---: |
| Native tests | 150 | 148 |
| Python cases passed | 310 | 309 |
| Platform-specific Python skips | 0 | 1 |
| UI scripts | 17 | 17 |
| UI assertions | 425 | 425 |
| MCP, interface and export checks | 32 | 32 |

The six standalone test-runner contracts and ten recorded-input protocol checks also pass on Windows. The focused Python and UI suites are:

- Python: `test_surface_appearance`, `test_materials`, `test_weldment_mold`, `test_loft_network`, `test_surface_identity`, `test_guided_loft`, `test_curve_controls`, `test_agent_reservations`, `test_app_updater`, `test_release_updates`, `test_fusion_import`, `test_tendon`, `test_tendon_analysis`, `test_tendon_outputs`, `test_tendon_live`, `test_scan`, `test_scan_analysis`, `test_step_assembly`, `test_mirror_replace`, `test_bridge`.
- UI: `activity_ui`, `automation_ui`, `weldment_ui`, `surface_appearance_ui`, `agent_reservations_ui`, `assembly_inspection_ui`, `workspace_agents_ui`, `app_update_ui`, `graphics_reset_ui`, `appearance_paint_ui`, `surface_identity_ui`, `loft_chains_ui`, `fillet_spline_ui`, `mirror_replace_ui`, `tendon_ui`, `joint_jog_more_ui`, `script_thread_ui`.

Desktop archives and hosted release checks run only after publication; they are not included in these local counts.

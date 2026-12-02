# Fixed-length cables and spring force readouts

The existing live-deformation engine now supports inextensible hanging cable spans and signed axial spring forces.
Recipes remain saved, undoable deformation features. Motion updates their native meshes and readouts directly, without
feature regeneration, OCCT sweeps or Python callbacks. Existing cubic cables and ordinary spring recipes keep their behavior.

## Cable material length

```python
from cleancad import deformation as flex

harness = flex.cable(d, 'Supply cable', diameter=1.5, rest_length=120,
    points=[(0, 0, 20), flex.anchor((90, 0, 20), occurrence=moving_part)],
    gravity=(0, 0, -1), samples=64)

print(harness.sample()['physics'])
```

`rest_length` is millimeters of cable between exactly two anchors. Gravity is a world-space direction; its magnitude does
not change the shape. A uniform, perfectly flexible cable hangs as a catenary. The native implementation solves one scalar
equation with 64 bisection steps and samples at equal arc-length intervals. Work and mesh topology stay bounded as joints move.

For fixed guides, supply `segment_lengths=[60, 75, ...]` and one more anchor than lengths. Each span holds its own material
length; a guide does not slide cable between neighboring spans. A route can have a sharp turn at a guide. Use the existing
`cleancad.tendon` tools for analytic pulley wraps. Tangent handles belong to cubic routes and are refused in fixed-length mode.

`sample()['analytic_length_mm']` is the analytic length; the existing `length_mm` remains the sampled polyline length.
The mesh approximates the curve, so these differ slightly; increase `samples` for closer export approximations.
`physics` contains `valid`, total `rest_length_mm`, `slack_mm`, `extension_mm` and a per-span `segments` list.
Each span is `slack`, `taut`, `overstretched`, or `vertical_slack`:

- When endpoints are farther apart than the available length, the preview stays between its endpoints, reports the
  extension needed, sets `valid=False` and emits a warning. It does not claim to conserve an impossible length.
- A purely vertical slack span has a degenerate folded catenary, which cannot define a regular tube. It reports
  `vertical_slack`, `valid=False` and a straight preview. Add a lateral guide to define a usable route.
- Near-taut spans use a straight line within `max(1e-7 mm, rest_length * 1e-9)`.

There is no cable stiffness, tension solve, contact, friction, gravity dynamics or collision response. Invalid poses recover
automatically when joint motion makes the route feasible again. `harness.edit(rest_length=None)` returns to a cubic route.

## Spring force versus travel

```python
spring = flex.spring(d, 'Return spring', start=(0, 0, 0),
    end=flex.anchor((0, 0, 30), occurrence=moving_part), radius=4,
    wire_diameter=.8, turns=8, rest_length=40, stiffness=2, preload=3)

print(spring.sample()['physics']['force_N'])  # 23 N at a 30 mm span

# Or supply measured force versus compression, without extrapolation:
spring.edit(stiffness=None, preload=None, force_curve=[[-5, -2], [0, 0], [10, 18], [20, 42]])
```

Compression is `rest_length - span` in millimeters. The linear law is `preload + stiffness * compression`, with stiffness
in N/mm and force in newtons. Positive force pushes the endpoints apart; negative force pulls them together.
`force_on_start_N` and `force_on_end_N` are equal/opposite world vectors. This is a signed axial law, not a one-sided
compression-only spring. The coil radius and wire diameter stay constant; pitch follows the endpoints.

Alternatively, `force_curve` contains 2–256 strictly increasing `[compression_mm, force_N]` pairs. The readout interpolates
within the supplied range and reports `outside_force_curve` with a null force outside it. Do not also specify stiffness or
preload: the curve supplies total force. Coils compressed below `turns * wire_diameter` report `coil_bind` and a null force;
the displayed overlapping helix remains a warning envelope. `physics.valid` distinguishes these invalid readouts.

Forces do not drive joint motion or establish equilibrium. No spring end-hook, stress, fatigue or coil-contact model is
implied. Live drive, drag, jog, poses, locks and motion playback still use the existing kinematic assembly solver.

## Validation and performance

`tests/python/test_physical_deformation.py` checks analytic sag, endpoint heights, near-taut and large-slack cases, gravity
rotation, fixed guide spans, infeasible poses, live joint motion without regeneration, signed forces, force curves,
coil bind, persistence and atomic undoable edits. `tests/app/physical_deformation_ui.py` measures 180 live drives of
20 fixed-length cables plus a spring, checks the 250 ms stall limit and records native sampling time and rebuild counts.
Recorded platform results are in [release validation](validation.md).

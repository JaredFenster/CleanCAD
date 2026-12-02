# Saved design checks

File → **Design Checks** records requirements alongside a model. Add parameter limits, a mass budget,
body distance or clearance, a fixed-geometry baseline, or a joint target. The command is bindable.
Editing a requirement is an ordinary saved, undoable document operation; it does not rebuild features.
A failed requirement reports a failure without undoing or blocking the modelling edit.

Automatic checks are **off by default**. Enable **Run automatically after rebuilds**, or press **Run checks**
for a background run. Results name their model generation; older results are explicitly marked stale.
The dialog belongs to the document named in its title. Invoke the command in another tab to inspect that document.

## Python

```python
d.add_check("Width fits", "parameter", parameter="width", min=30, max=50)
d.add_check("Mass budget", "mass", max=120)  # grams; assigned materials required
d.add_check("Bearing gap", "clearance", a="Housing", b="Shaft", min=0.2)
d.add_check("Mount stays fixed", "fixed_geometry", body="Mount")
d.add_check("Full travel", "joint_reachable", joint="Slide", value=35)
d.automatic_checks(True)

print(d.checks)                  # saved requirements
print(d.check_results)           # nonblocking state, generation, stale flag and rows
d.request_checks()              # background run, even with automatic mode disabled
report = d.run_checks()          # explicit synchronous run on the calling/script thread
d.remove_check("Mass budget")
```

`add_check` replaces an existing requirement with the same name. Group changes in a normal strict batch.
Read-only inspection snapshots support `run_checks()`; their results describe that frozen, completed model.
`run_checks()` returns its own report; `check_results` describes the separately scheduled background run.
Release an agent's reservations through its original REPL after saving and inspecting, as usual.

## Meaning of the checks

* **Parameter**: evaluated value in mm, degrees or unitless units. Parameter renaming follows saved checks.
* **Mass**: grams, counting assembly instances. Missing materials are an error. Explicitly opt into assumed
  density with `allow_assumed=True, fallback_density=1.0` (g/cm³). Optional `bodies=[...]` limits the target.
* **Distance**: `a` and `b` accept body names/IDs or saved `d.ref(pick)` references. Optional `metric` is
  `distance`, `center_distance` or `angle`; unsupported geometry is an error. Use occurrence-qualified
  object IDs when a body is instanced more than once.
* **Clearance**: minimum solid separation between two objects, in mm. Intersecting/touching objects have
  zero clearance. Mesh approximations require `allow_approximate=True`; they are not exact-solid checks.
* **Fixed geometry**: a fingerprint of the body's local B-rep/mesh. It detects geometry changes, not assembly
  movement. Editing the existing check preserves its baseline; replace it through Python to capture a new one.
* **Joint target**: kinematic reachability using a private copy of captured assembly positions. It respects
  joint locks, limits and loop closure. It does not drive the actual assembly, test collisions or simulate forces.
  Python may specify a scalar or a dictionary of named degrees of freedom.

Numeric checks require `min` and/or `max`, with optional nonnegative `tolerance` (default `1e-7`). Missing
targets, lost references and failed model geometry produce errors, never a misleading passing result.
Checks use captured/rebuilt positions, not an uncaptured live drag pose.

## Execution cost and bounds

One background worker serves the application. It coalesces pending generations per document and cancels
superseded work between rules (and during clearance queries). Unchanged geometry/material/placement or
parameter inputs reuse earlier answers. It never runs Python callbacks or requests a feature regeneration.
Automatic checks run only after completed document rebuilds, not temporary tool rollbacks.

Each document allows 128 requirements. The worker retains at most 32 document snapshots; additional documents
report a deferred state. Close unused documents or call `run_checks()` explicitly for those. Closing a document
releases its cached snapshots. Native geometry calls already in progress may finish before cancellation takes effect.

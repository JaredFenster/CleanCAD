# Change review and checkpoints

**File → Change Review** compares a checkpoint with the latest completed model. The window runs
historical regeneration and tessellation on a worker. Red is the earlier geometry, green the new
geometry, and grey the unchanged objects. Its separate viewport leaves the active model, camera,
selection and appearance alone. Comparisons use captured assembly positions.

Every completed edit or outer transaction/batch captures its starting definition. The list includes
the owning agent's name when that document was reserved. An agent running in a different document
does not receive attribution for your edits. Capture shares immutable definitions and does no geometry
work. Aborted batches do not create entries. The latest **40 session checkpoints** are retained;
they are not a replacement for saved project versions and do not survive closing the document.

```python
before = d.checkpoint("Before changing mounting pattern")
with d.batch("Resize mounting plate", strict=True):
    d.set(width="60 mm")
changes = d.changes_since(before)
print(changes["parameters"], changes["features"], changes["objects"])
# If needed:
d.restore_checkpoint(before)
```

Restore is one ordinary undoable operation. Its complete target definition is included in the crash
journal, so replay does not depend on the in-memory checkpoint list. Restore neither saves a file nor
changes its path. Finish any open transaction first; pending assembly positions follow the normal
capture/revert rules. The UI refuses restore while an agent owns the document. Agents can restore their
own reserved documents through Python.

Geometry comparison identifies objects by body/occurrence identity and compares built shapes and
placements. It is an object-level overlay, not a face-by-face boolean volume subtraction. Rebuilt
equivalent shapes can conservatively appear changed. Reports name changed feature fields without copying embedded
geometry blobs into the comparison window.
Creating a checkpoint does not build; explicitly asking for a comparison can rebuild historical
features that have fallen out of the cache. Closing the window cancels remaining work and drains its
worker without abandoning native work during application shutdown.

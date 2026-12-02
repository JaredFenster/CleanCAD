# Multiple agents working on one assembly

Use a separate REPL for each agent and assign each a different linked part file. They can all inspect the parent assembly
without reserving it. The user can keep working in the parent, or one coordinator can own its joints and placements.
The existing exclusive file reservations still protect edits; branches are unnecessary for this workflow.

```python
import cleancad as cc
cc.app.agent("Bracket agent")

context = cc.app.inspect("Example assembly")  # an open tab; does not switch the user's tab
print(context.occurrences)
print(context.joints)
print(context.references)

part = cc.open("/path/to/Bracket.ccd", show=False)  # reserves only this part
with part.batch("Bracket changes", strict=True):
    part.set(width="45 mm")
print(part.errors)
part.save("/path/to/Bracket.ccd")

# Last modelling entry in this same REPL, before waiting for the next prompt:
cc.app.release()
print(cc.app.agent()["documents"])  # must be []
```

Another agent can do the same with a different part. After both save and release, the coordinator refreshes the parent once:

```python
assembly = cc.app.design("Example assembly")  # this intentionally reserves the parent
assembly.update_references()
print(assembly.errors)
assembly.save("/path/to/Example assembly.cca")
cc.app.release()
print(cc.app.agent()["documents"])
```

Inspection does not change the REPL's editing target. `cc.app.design()` continues to refer to that target, even after
`cc.app.inspect("Another document")`. Omitting the inspection name uses the pinned target, or the visible document on
a new connection. Names must identify exactly one open tab. For an existing `Design` handle, use `design.snapshot()`.
There is no new read-only file-opening mode: `cc.open()` continues to reserve files normally.

## What an inspection contains

The returned object is a `Design` with `read_only == True`. Its geometry and definition are frozen at the source's last
completed rebuild, including unsaved changes that have completed rebuilding. Ordinary queries work: bodies, faces, edges,
measurements, parameters, occurrences, joints, BOM and reference metadata. Geometry exports can write separate artifacts.
File-status queries such as `references` and `dependency_tree` consult current external files; those filesystem facts are
not frozen along with the model.

```python
context = cc.app.inspect("Example assembly")
print(context.snapshot_info)
# source_uuid, path, generation, source_generation, pending_rebuild, positions="captured"
```

If a newer edit is rebuilding or held inside a batch, inspection returns the previous completed model and reports
`pending_rebuild=True`. It never forces that batch to build. A design with no completed model waits for its first result
on the script thread; a call from the window thread reports that no completed model is available instead of waiting.

Assembly positions are captured/rebuilt positions. Uncaptured drive/drag movement is excluded. Capture the position in
the writable parent, then inspect again to see it. Taking a snapshot of an existing snapshot preserves the same old model.
Snapshots remain usable after the original document changes or closes; discard old handles when no longer needed to
release the geometry they retain.

Edits, transactions, saving a design, reference updates, imports, joint drives and attempts to show or explicitly reserve
the snapshot fail with a clear read-only error. Releasing a snapshot is a no-op and cannot release a writable handle's
reservation of the same source file. Writable handles keep their existing ownership rules.

## Cost and limits

Taking a snapshot shares an immutable completed result. It does not clone bodies, start a regeneration worker or rebuild
features. Occurrence/joint queries read the captured assembly directly, without constructing a live motion solver. Query
cost still depends on the query and model size: measuring complex geometry or exporting it can take time.

Bridge entries still execute one at a time on CleanCAD's script thread. Agents can plan independently and queue entries;
this change enables shared context and separate file ownership, not simultaneous Python execution. Two agents changing
the same part, or two agents changing the same assembly file, must still hand off ownership. References from multiple
occurrences of one part lead to that same reserved part file.

`tests/python/test_inspection.py` covers immutable geometry, captured poses, reservations, held rebuilds, write rejection,
source lifetime and zero feature rebuilds. `tests/app/assembly_inspection_ui.py` uses three real bridge connections in a
private headless app: two part editors and a coordinator, user undo in an unreserved parent, badge state, target/camera
preservation, part saves, one parent refresh, source closure and 100 timed inspections.

See [release validation](validation.md) for the public snapshot test scope and results.

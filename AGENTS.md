# CleanCAD development and agent workflow

CleanCAD is a native C++20/Qt CAD application with an embedded Python API and an optional MCP server.
Read [build instructions](docs/getting-started.md), [MCP setup](docs/mcp.md), and
[External automation interface](docs/automation-interface.md) for the relevant entry point.

## Working on the application

- Preserve local changes and avoid overwriting an executable used by a running application.
- Keep geometry and rebuild work off the window thread. Preserve document undo, journals and saved references.
- Run `scripts/test.py` with the build's Python 3.12 environment. It isolates preferences, recovery, screenshots,
  and generated designs under `build/test-results`. Use `--tests` for relevant API and UI suites and `--kind cpp`
  for native checks. `--list --suite full` lists the available checks.
- Use generated examples and fixtures for tests and screenshots. Keep local application state and user designs out of Git.
- Keep claims tied to implemented behavior and validation. See [release validation](docs/validation.md).
- Retain the GPL license and third-party notices.

## Connecting an agent

The MCP server attaches to the running desktop application through its authenticated local bridge. Give every agent
or independent task its own `open_session`. Python variables and document reservations persist in that session.
Use `execute_python` to model, and poll `job_status` for pending work. `cleancad://guide` describes all tools.

External applications may create `cleancad.automation.Session` instances and register a readable descriptor
with `register_event_source(fd, callback)` during startup. Entries run on the application's script thread;
the user can continue editing another document. Integration-specific adapters belong to the external application.

Read `cc.app.markups()` at the start of a task and between modeling batches. Inspect each request and its image,
compare captured references with current geometry, and resolve the request only after verifying the change.
See [agent markups](docs/agent-markups.md).

## Model with design intent

```python
import cleancad as cc

d = cc.Design("Bracket")
d.param("width", "40 mm")
d.param("depth", "25 mm")
d.param("thickness", "5 mm")
s = d.sketch("Outline", "XY")
s.rect_center((0, 0), "width", "depth")
d.extrude("Plate", s, "thickness")
print(d.info())
```

Use named parameters, constrained sketches and explicit references. Group feature edits in
`with d.batch("Changes", strict=True):`; use `s.batch()` for sketch additions. A transaction groups undo only.
Inspect geometry after a batch; inspecting during it may require a rebuild. `d.build_stats()` reports rebuild work.
See the runnable [mounting plate](examples/parametric_mount.py) and the feature guides in `docs`.

## Documents and ownership

`cc.app.design(name)` selects and reserves a document for the current session. Geometry reads and edits can reserve it
too. Another agent cannot edit a reserved document. Do not switch the user's active tab merely to inspect another file.
Use `cc.app.inspect(name)` or `d.snapshot()` for a frozen, read-only view without a reservation or retargeting.

For linked assemblies, edit and save separate part files in separate sessions. Release those parts before the coordinator
updates the parent references once. [Assembly collaboration](docs/multi-agent-assemblies.md) and
[Assembly Agents](docs/assembly-agent-overview.md) explain ownership and saved-reference status.

## Required handoff

Before a final response, question, or wait: finish or abort any batch/transaction, save changed designs, inspect the
result, and release ownership through the same session used for modeling:

```python
cc.app.release()
print(cc.app.agent()["documents"])  # must be []
```

MCP clients use `release_documents` and verify `result.documents` is empty. A new connection cannot release another
session's reservation. Do not read geometry or access the design again after releasing; that reserves it again.
Closing a session does not save documents and rolls back unfinished transactions after running work ends.

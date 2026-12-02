# CleanCAD MCP

Connect an MCP-capable AI client to the running CleanCAD desktop app. The server exposes
the full Python modeling API, document inspection, images, user markups, saving and agent
handoff. CleanCAD itself enforces file ownership and undo history.

## Install and connect

Install Python 3.11 or later, then from this checkout:

```sh
python -m pip install .
```

Portable releases include the same installable source in their `mcp` folder: from the
extracted release directory, run `python -m pip install ./mcp` with your separate Python.

This installs the optional `cleancad-mcp` command and MCP SDK into that Python environment.
It does not install or build the CAD application. Start a CleanCAD build containing MCP
support separately. The client Python version need not match CleanCAD's embedded Python.

Add a stdio server to your AI client's MCP configuration. A common JSON format is:

```json
{
  "mcpServers": {
    "cleancad": {
      "command": "C:/full/path/to/python.exe",
      "args": ["-m", "cleancad_mcp"]
    }
  }
}
```

Use the absolute path to the Python where you installed the package. On Linux, for example,
use `/path/to/cleancad-mcp-venv/bin/python`. Clients with another configuration format need
the same command and arguments. No API key or cloud service is required by this adapter.

By default it reads the app's local discovery file from `%LOCALAPPDATA%/CleanCAD` on Windows
or `$XDG_STATE_HOME/cleancad` (default `~/.local/state/cleancad`) on Linux. To select an isolated
instance, add `"--state-dir", "C:/path/to/instance-state"` to `args`. `CLEANCAD_STATE_DIR` also
works if your client passes that environment variable. Run the adapter on the same operating
system as CleanCAD: a Windows app uses a Windows Python process, including when launched by
a client in WSL. File paths passed to the tools are paths on the app's filesystem.

The server attaches on demand, so MCP discovery works before the app starts. A missing app,
stale discovery file, bad handshake or older app produces an explicit connection error. An
app restart requires new work sessions; the adapter never silently retries modeling code.

## Tools and work sessions

| Tool | Purpose |
| --- | --- |
| `open_session`, `session_status`, `close_session` | Create, inspect and disconnect an independent agent session. |
| `workspace` | List open documents, current ownership and pending user drawings. |
| `execute_python`, `job_status`, `cancel_job` | Run code, collect output/results and request cancellation. |
| `inspect_document` | Read a frozen model without reserving it or changing tabs. |
| `image` | Render a frozen model or capture the session's displayed viewport as an MCP image. |
| `save_document`, `release_documents` | Save explicitly and return file ownership to the user. |
| `read_markup`, `resolve_markup` | Read a user drawing and record completion after verification. |
| `api_help` | Read public Python signatures/docstrings from the running app. |

The `cleancad://guide` resource and server instructions describe the workflow for agents.
Every app operation returns a job ID and a status. If it is `queued_or_running`, poll
`job_status` with the same session and job. `wait_seconds` (0–30) limits how long a tool
waits for the result; it does not stop the operation. `session_status` remains available
while a job runs. Printed text, stderr, JSON results and exceptions are returned separately.
Images are standard MCP image content, including when a delayed image is retrieved by polling.

Give each agent its own work session, even when the client shares one MCP server process.
Each session has its own Python variables, target document and native ownership ID. All app
entries still execute serially on CleanCAD's script thread. A session can have one outstanding
job. Different sessions can own different linked part files and inspect a shared assembly.
Two sessions cannot edit the same file. Python modules and the native app are process-wide;
these work sessions are not security sandboxes.

For example, call `open_session` and pass its `session` to `execute_python` with:

```python
import cleancad as cc
d = cc.Design("MCP plate")
with d.batch("Plate", strict=True):
    s = d.sketch("Outline", "XY")
    s.rect_center((0, 0), 40, 30)
    d.extrude("Plate", s, 5)
print(d.name)
```

Set the optional `result` argument to `d.info()` for JSON model data. Variables persist
across entries; later code can use `d`. The source is compiled inside the app and supports
top-level `await`. Use `api_help` for signatures and docstrings.

Inspect the model, render an image, and call `save_document` with an explicit `.ccd` or
`.cca` destination. Finish any transaction/batch and call `release_documents` **in the same
session** before waiting for the user. Confirm its result's `documents` is empty. Subsequent
normal design access reserves the file again; read-only inspection and markup reads do not.
The connection can remain open for the next task.

Cancellation raises `KeyboardInterrupt` once Python regains control; it cannot preempt a
native geometry call. A queued job is cancelled before execution. Completed edits can remain
after an error or cancellation, so inspect before retrying. Closing a session or disconnecting
the MCP client closes its bridge connections. Native cleanup releases reservations and aborts
unfinished transactions once active native work finishes. It never automatically saves or
discards completed edits.

The adapter keeps at most 16 sessions and up to 32 jobs / 32 MiB of serialized history per
session, evicting older results first. Printed output is
capped at 65,536 characters per job, with an explicit truncation flag. JSON results must fit
within 16 MiB. Return focused summaries for large designs.

## Local trust and distribution

This server deliberately uses stdio only. It connects to the app's authenticated loopback
bridge using the user-local discovery file; do not share that file or its token. Python
execution has the same filesystem and application permissions as CleanCAD. Enable the
server only for a client you trust to edit your files.

The MCP adapter is GPL-3.0-or-later, with the project's notices retained in its distribution.
The MCP SDK remains under its own license. No SDK dependency is added to the CAD app's
embedded Python environment.

## Development checks

Install the adapter and `pytest` into a separate virtual environment, then run
`python -m pytest -q tests/mcp`. Protocol, stdio discovery and packaging checks work without
a CAD build. Set `CLEANCAD_MCP_TEST_BUILD` to your built app directory to include real-app
tests. Those tests start their own offscreen app and use pytest's private state and files;
Linux also needs `xvfb-run`. Release CI runs them on Windows and Linux before packaging.

# External automation interface

AI clients should use [MCP](mcp.md). Application integrators can use the lower-level
interfaces below. CleanCAD provides execution, document ownership and activity reporting;
the external application owns its transport, startup, interpreter and client-specific adapter.

## In-process integration

Run a bootstrap with `cleancad --python bootstrap.py`. Register one readable descriptor
during startup; keep it open until application exit. CleanCAD watches it with Qt and calls
your callback on its existing CAD script thread. There is no timer or additional IPC hop.
Use a socket descriptor on Windows; Linux also accepts pipes.

```python
from cleancad.automation import Session, register_event_source, unregister_event_source

session = Session("Example client")
namespace = {"__name__": "__main__"}

def on_readable():
    # The integration supplies read_request(), connection and its message framing.
    request = read_request(connection)
    if request is None:
        session.close()
        unregister_event_source()
        return
    code = compile(request["source"], "client-script.py", "exec")
    with session.entry(code, source=request["source"], entry_id=request["id"]):
        exec(code, namespace)

register_event_source(connection.fileno(), on_readable)
```

Drain pending input in the callback. Registration is fixed for the app lifetime; multiplex
multiple clients behind this descriptor if needed, with a separate `Session` and namespace
for each. The callback handles its transport's errors and disconnects. Run all session
operations on the script thread; nesting a different agent session is refused.
For a callback executing several pieces, wrap it in `with session.scope():` and use
`session.entry(...)` for each piece. The outer scope enters native ownership once;
nested entries reuse it, avoiding an extra native boundary per statement. For asynchronous code,
the integration owns its event loop and must keep execution inside the entry context.
CleanCAD forwards output to the original streams and records it in Agent Activity.

`Session.entry()` pins the same target document and native owner between calls. Its optional
`entry_id` groups pieces into one activity row, regardless of source filenames. Exceptions
leave the native entry and restore output streams. `Session.close()` disconnects without
saving: it releases reservations and rolls back unfinished transactions. Close only after
execution has finished. Closing a session does not close its transport or unregister the
event source. Call `unregister_event_source()` on disconnect before closing its descriptor;
it disables the notifier when the callback returns. An uncaught callback exception also
disables the notifier to prevent an error loop. Registration cannot be reused.

## Compiled-code bridge client

External applications can import `Bridge` from `py/cleancad_bridge.py`, retain one instance
per session, and call `bridge.run(code, source=None, entry_id=None)`. Whole code objects run
inside the desktop app; individual modeling calls are not proxied. This transport requires
the same CPython minor version as the app (3.12). MCP sends source text instead.

`Bridge(exe=..., log=..., env=...)` starts or attaches to the desktop app. `run_source(text, filename)`
is a convenience for ordinary scripts. Optional `env` supplies the launched process environment.
Output streams back; Ctrl+C interrupts the remote
operation and waits for its completion. Calls on one instance must be serialized. Use
`close()` or a `with Bridge(...)` block to disconnect. Native cleanup completes after any
running operation finishes. There is no automatic save.

The standalone client accepts `-c "code"` or a script path. `CLEANCAD_EXE`,
`CLEANCAD_AGENT_NAME` and `CLEANCAD_BRIDGE_LOG` configure executable, owner label and log.
External launchers must remove their own startup hooks before launching or restarting
CleanCAD; CleanCAD does not discover client modules or interpret client environment variables.

## Ownership and handoff

Finish transactions, save, inspect and call `cc.app.release()` inside the same session.
Verify `cc.app.agent()["documents"] == []` before handing control back to the user.
Later design access reserves again. Another session cannot release these reservations.

## External Fusion exporter

`cc.fusion.pull(...)` accepts an explicit `state={"port": ..., "token": ...}` or a discovery
file selected with `CLEANCAD_FUSION_BRIDGE`. Its default is `%APPDATA%/fusion/bridge.json`.
The external Fusion add-in owns its launch and installation; CleanCAD never searches
other applications' directories. The authenticated loopback export protocol is unchanged.

## Local execution timing

Measured on the same development machine before and after the interface separation:

| Workload | Before median | After median | Samples per version |
| --- | ---: | ---: | ---: |
| Windows compiled bridge, empty entry | 3.66 ms | 3.88 ms | 200 |
| Windows compiled bridge, small part update | 14.98 ms | 15.47 ms | 60 |
| Linux in-process callback, ten statements | 0.271 ms | 0.287 ms | 400 |
| Linux in-process callback, small part update | 0.335 ms | 0.319 ms | 120 |

Windows measurements used separate warmed runs. Linux alternated four blocks against
an isolated copy of the previous execution wrapper, using the same native build and
synthetic part. These are local samples, not an exact latency guarantee. Geometry work,
script-thread scheduling and transports are unchanged; there is no additional IPC hop
or polling timer. A grouped in-process callback enters native ownership once.

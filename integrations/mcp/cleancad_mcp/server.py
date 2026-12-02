"""Stdio MCP server. Python runs in CleanCAD, never in this adapter process."""

import argparse
from contextlib import asynccontextmanager
from functools import wraps
import json
from typing import Any, Literal

import anyio
from mcp.server import MCPServer
from mcp.server.mcpserver.exceptions import ToolError
from mcp.types import CallToolResult, ImageContent, TextContent, ToolAnnotations

from .bridge import Sessions, wait_job

GUIDE = """CleanCAD MCP workflow
1. Start the desktop app. Open one MCP work session per agent/task. Keep its session ID.
2. Read workspace and pending markups before modeling. inspect_document takes a read-only
   snapshot without reserving or changing tabs. Other agents may own its source.
3. execute_python runs in a persistent namespace inside the app. Start with
   import cleancad as cc; d = cc.app.design('Part name')
   or d = cc.Design('New part'). Normal design access reserves that document/file.
   Distinct sessions have distinct namespaces and ownership, but share the app process.
4. Batch edits with d.batch('Changes', strict=True), and sketch additions with s.batch().
   All app entries run serially. Only one outstanding job is allowed per session.
   Poll job_status until completed/failed/cancelled. A tool timeout does NOT cancel work.
   cancel_job requests KeyboardInterrupt; native geometry calls finish before delivery.
   Inspect after errors/cancellation: completed edits can remain. Never blindly retry.
5. Inspect geometry and errors, render an image, and save changed files to explicit paths.
   For linked assemblies, save/release parts first, then update parent references once.
6. Finish all batches/transactions. Call release_documents in THIS session before waiting
   for the user. Verify the returned agent.documents is empty. Accessing the design again
   reserves it again. close_session also disconnects, aborts unfinished transactions and
   releases ownership after any running native operation finishes; it does not save.
7. Markup references describe the captured generation. Compare with current geometry;
   resolve_markup only after verifying the user's requested change.

execute_python's optional result is an expression evaluated after the source, returning
JSON-compatible data. stdout/stderr and exceptions are separate. Top-level await works.
Use api_help for signatures/docstrings, for example Design.sketch or app.inspect.
Images use PNG MCP content. Model images render a frozen snapshot without moving the
user's camera; viewport images require ownership of the displayed target.

This is trusted local automation with full Python/file access, not a sandbox. The MCP
server uses stdio and attaches only to the local authenticated app bridge. It has no
remote HTTP listener. Authorize it only for a client you trust with your files.
"""


def response(session, job):
    state = dict(job.state(), session=session)
    content = []
    if job.image and state["status"] == "completed":
        value = dict(state["result"])
        png = value.pop("png")
        state["result"] = value
        content.append(ImageContent(type="image", data=png, mime_type="image/png"))
    content.insert(0, TextContent(type="text", text=json.dumps(state, ensure_ascii=False)))
    return CallToolResult(content=content, structured_content=state,
                          is_error=state["status"] in ("failed", "cancelled"))


def create_server(state_dir=None):
    sessions = Sessions(state_dir)

    @asynccontextmanager
    async def lifespan(_server):
        try:
            yield sessions
        finally:
            with anyio.CancelScope(shield=True):
                await sessions.close_all()

    server = MCPServer("CleanCAD", instructions=GUIDE, lifespan=lifespan)
    read_only = ToolAnnotations(read_only_hint=True, destructive_hint=False, open_world_hint=False)

    def tool(**options):
        def register(fn):
            @wraps(fn)
            async def checked(*args, **kwargs):
                try:
                    return await fn(*args, **kwargs)
                except ValueError as exc:
                    raise ToolError(str(exc)) from None
            return server.tool(**options)(checked)
        return register

    async def run(session, source, result=None, wait_seconds=1, *, image=False):
        # Validate before enqueueing: a bad wait must never execute an edit.
        if not 0 <= wait_seconds <= 30:
            raise ValueError("wait_seconds must be between 0 and 30")
        job = await sessions.get(session).start(source, result, image=image)
        await wait_job(job, wait_seconds)
        return response(session, job)

    @server.resource("cleancad://guide")
    def guide() -> str:
        """Workflow, ownership, cancellation, and handoff rules."""
        return GUIDE

    @tool()
    async def open_session(name: str = "MCP agent") -> dict[str, Any]:
        """Connect to the running app with a separate persistent Python namespace and ownership ID.

        No document is reserved. Use a separate session for each agent/task; keep the returned session ID.
        """
        return await sessions.open(name)

    @tool()
    async def close_session(session: str) -> dict[str, Any]:
        """Disconnect this session without saving; release its reservations and abort unfinished transactions.

        Cleanup waits for any active native operation to finish. Save/inspect/release explicitly before normal handoff.
        """
        await sessions.close(session)
        return {"session": session, "status": "disconnected", "saved": False}

    @tool(annotations=read_only)
    async def session_status(session: str) -> dict[str, Any]:
        """Local connection status and retained job IDs, including while a modeling job is running."""
        return sessions.get(session).status()

    @tool()
    async def execute_python(session: str, code: str, result: str | None = None,
                             wait_seconds: float = 1) -> CallToolResult:
        """Run Python inside CleanCAD's persistent session. Full CAD API and local file access.

        Optional result is a JSON-compatible expression evaluated AFTER code. stdout/stderr are separate.
        Returns a job ID; poll job_status if queued_or_running. wait_seconds is 0–30, not an execution timeout.
        Finish transactions, save and inspect, then release_documents before waiting for the user.
        """
        return await run(session, code, result, wait_seconds)

    @tool(annotations=read_only)
    async def job_status(session: str, job: str, wait_seconds: float = 0) -> CallToolResult:
        """Poll a retained job, optionally waiting up to 30 seconds. Does not reserve documents or rerun code."""
        return response(session, await wait_job(sessions.get(session).job(job), wait_seconds))

    @tool()
    async def cancel_job(session: str, job: str) -> CallToolResult:
        """Request cancellation of this session's queued or active job; poll until it ends.

        Native calls finish before KeyboardInterrupt is delivered. Completed edits may remain; inspect before retrying.
        """
        return response(session, await sessions.get(session).cancel(job))

    @tool(annotations=read_only)
    async def workspace(session: str) -> CallToolResult:
        """List open documents, this session's reservations, and pending user markups without reserving files."""
        return await run(session, "import cleancad as cc", "{'documents': [{'name': d.name, 'path': d.path} "
                         "for d in cc.app.designs()], 'agent': cc.app.agent(), 'markups': cc.app.markups()}")

    @tool(annotations=read_only)
    async def inspect_document(session: str, document: str | None = None) -> CallToolResult:
        """Inspect an open document's last completed build without reserving it or switching tabs.

        document is an open name (omit for this session's target). Returns model data and snapshot generation/pose info.
        """
        return await run(session, f"import cleancad as cc\n_cc_mcp_snapshot = cc.app.inspect({document!r})",
                         "{'snapshot': _cc_mcp_snapshot.snapshot_info, 'model': _cc_mcp_snapshot.info()}")

    @tool()
    async def save_document(session: str, path: str, document: str | None = None) -> CallToolResult:
        """Save this session's target (or the named open document) to an explicit path, then inspect feature errors.

        Reserves the document. The path is on the app's filesystem. Finish transactions first; release_documents after
        final inspection. Saving can overwrite an existing file. This tool does not close tabs or release ownership.
        """
        if not path:
            raise ValueError("Provide the full destination file path")
        return await run(session, f"import cleancad as cc\n_cc_mcp_saved = cc.app.design({document!r})\n"
                         f"_cc_mcp_saved.save({path!r})",
                         "{'path': _cc_mcp_saved.path, 'errors': _cc_mcp_saved.errors}")

    @tool()
    async def release_documents(session: str) -> CallToolResult:
        """Release all documents owned by THIS session. Finish transactions and save/inspect first.

        Verify result.documents is empty. This does not save, close tabs, or clear Python variables.
        Later normal design access will reserve a file again; inspection and markup reads do not.
        """
        return await run(session, "import cleancad as cc\ncc.app.release()", "cc.app.agent()")

    @tool(annotations=read_only)
    async def image(session: str, document: str | None = None, mode: Literal["model", "viewport"] = "model",
                    view: str = "iso", width: int = 1000, height: int = 750) -> CallToolResult:
        """Return a PNG. Model mode renders a read-only snapshot without changing the camera or reserving files.

        Viewport mode captures this session's displayed target; document must be omitted. Background targets are refused.
        Dimensions must be 64–2048. view selects iso/top/bottom/front/back/left/right in model mode.
        """
        if not (64 <= width <= 2048 and 64 <= height <= 2048):
            raise ValueError("Image dimensions must be between 64 and 2048")
        source = "import cleancad as cc\nimport base64 as _cc_mcp_base64\n"
        if mode == "model":
            source += (f"_cc_mcp_snapshot = cc.app.inspect({document!r})\n"
                       f"_cc_mcp_png = cc.view.render(_cc_mcp_snapshot, view={view!r}, size=({width}, {height}))\n")
        else:
            if document is not None:
                raise ValueError("Viewport capture uses this session's current target; omit document")
            source += ("import tempfile as _cc_mcp_tempfile\nfrom pathlib import Path as _cc_mcp_Path\n"
                       "with _cc_mcp_tempfile.TemporaryDirectory(prefix='cleancad-mcp-') as _cc_mcp_tmp:\n"
                       "    _cc_mcp_path = _cc_mcp_Path(_cc_mcp_tmp) / 'viewport.png'\n"
                       f"    cc.app.screenshot(_cc_mcp_path, {width}, {height})\n"
                       "    _cc_mcp_png = _cc_mcp_path.read_bytes()\n")
        return await run(session, source, "{'png': _cc_mcp_base64.b64encode(_cc_mcp_png).decode('ascii'), "
                         f"'mode': {mode!r}}}", image=True)

    @tool(annotations=read_only)
    async def read_markup(session: str, markup: str) -> CallToolResult:
        """Read a user drawing with PNG, instructions, camera and captured references; does not reserve a file.

        References may be stale. Inspect the current model before editing. workspace lists pending markup IDs.
        """
        return await run(session, "import cleancad as cc\nimport base64 as _cc_mcp_base64\n"
                         "from pathlib import Path as _cc_mcp_Path\n"
                         f"_cc_mcp_markup = cc.app.markup({markup!r})\n"
                         "_cc_mcp_png = _cc_mcp_Path(_cc_mcp_markup['image_path']).read_bytes()",
                         "{'markup': _cc_mcp_markup, 'png': _cc_mcp_base64.b64encode(_cc_mcp_png).decode('ascii')}", image=True)

    @tool()
    async def resolve_markup(session: str, markup: str, reply: str) -> CallToolResult:
        """Mark a user drawing resolved with a reply, after verifying the requested changes. Does not reserve files."""
        return await run(session, "import cleancad as cc", f"cc.app.resolve_markup({markup!r}, {reply!r})")

    @tool(annotations=read_only)
    async def api_help(session: str, symbol: str = "Design") -> CallToolResult:
        """Read a public CleanCAD API signature and docstring, e.g. Design.extrude, app.inspect, Sketch.rectangle."""
        parts = symbol.removeprefix("cleancad.").split(".")
        if any(not part.isidentifier() or part.startswith("_") for part in parts):
            raise ValueError("Use a public dotted API name, such as Design.sketch")
        return await run(session, "import cleancad as cc\nimport inspect as _cc_mcp_inspect\n"
                         "_cc_mcp_symbol = cc\n"
                         f"for _cc_mcp_part in {parts!r}:\n"
                         "    _cc_mcp_symbol = getattr(_cc_mcp_symbol, _cc_mcp_part)\n"
                         "try:\n    _cc_mcp_signature = str(_cc_mcp_inspect.signature(_cc_mcp_symbol))\n"
                         "except (TypeError, ValueError):\n    _cc_mcp_signature = None",
                         "{'signature': _cc_mcp_signature, 'doc': _cc_mcp_inspect.getdoc(_cc_mcp_symbol)}")

    return server


def main():
    parser = argparse.ArgumentParser(description="CleanCAD local MCP server (stdio)")
    parser.add_argument("--state-dir", help="State directory of the running CleanCAD instance")
    args = parser.parse_args()
    create_server(args.state_dir).run(transport="stdio")

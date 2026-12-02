import asyncio
import json
import os
from pathlib import Path
import sys

from mcp import Client
from mcp.client.stdio import StdioServerParameters
import pytest

from cleancad_mcp.bridge import Job, MAX_OUTPUT, Sessions, read_frame, write_frame
from cleancad_mcp.server import create_server


def test_stdio_discovery_without_running_app(tmp_path):
    async def test():
        config = StdioServerParameters(command=sys.executable, args=["-m", "cleancad_mcp", "--state-dir", str(tmp_path)])
        async with Client(config) as client:
            names = {t.name for t in (await client.list_tools()).tools}
            assert {"execute_python", "open_session", "release_documents", "image", "read_markup"} <= names
            assert len(names) == 14
            resources = await client.list_resources()
            assert str(resources.resources[0].uri) == "cleancad://guide"
            result = await client.call_tool("open_session", {"name": "Test"})
            assert result.is_error
            assert "Start CleanCAD" in result.content[0].text
    asyncio.run(test())


@pytest.mark.parametrize("hello", [
    {"op": "error", "message": "bad token"},
    {"op": "hello", "app": "CleanCAD", "pid": os.getpid(), "capabilities": []},
    {"op": "hello", "app": "CleanCAD", "pid": -1},
])
def test_rejects_bad_or_old_app_without_executing(tmp_path, hello):
    async def test():
        closed = asyncio.Event()
        async def handler(reader, writer):
            try:
                message = await read_frame(reader)
                assert message["op"] == "hello" and message["token"] == "test-token"
                await write_frame(writer, hello)
                assert await reader.read() == b""
            finally:
                writer.close()
                closed.set()
        async with await asyncio.start_server(handler, "127.0.0.1", 0) as listener:
            port = listener.sockets[0].getsockname()[1]
            (tmp_path / "bridge.json").write_text(json.dumps({"pid": os.getpid(), "port": port, "token": "test-token"}))
            sessions = Sessions(tmp_path)
            with pytest.raises(ValueError):
                await sessions.open("test")
            assert sessions.sessions == {} and sessions.opening == 0
            await asyncio.wait_for(closed.wait(), 2)
    asyncio.run(test())


def test_output_is_bounded_and_results_separate():
    job = Job()
    job.append("output", "Ω" * (MAX_OUTPUT - 4))
    job.append("stderr", "more than four")
    job.reply = {"ok": True, "result": {"answer": 42}}
    state = job.state()
    assert len(state["stdout"]) + len(state["stderr"]) == MAX_OUTPUT
    assert state["output_truncated"] and state["result"] == {"answer": 42}


def test_invalid_parameters_cannot_start_work(tmp_path):
    async def test():
        async with Client(create_server(tmp_path)) as client:
            for tool, args in [
                ("execute_python", {"session": "missing", "code": "raise Exception()", "wait_seconds": -1}),
                ("image", {"session": "missing", "width": 10000}),
                ("api_help", {"session": "missing", "symbol": "__import__('os')"}),
            ]:
                assert (await client.call_tool(tool, args)).is_error
    asyncio.run(test())

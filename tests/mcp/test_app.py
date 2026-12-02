"""Real stdio MCP -> bridge -> native application, with independent work sessions."""

import asyncio
import base64
import json
import sys

from mcp import Client
from mcp.client.stdio import StdioServerParameters


async def completed(client, tool, args, *, failure=False):
    result = await client.call_tool(tool, args)
    state = result.structured_content
    assert state, result
    for _ in range(6):
        if state["status"] != "queued_or_running":
            break
        result = await client.call_tool("job_status", {"session": state["session"], "job": state["job"], "wait_seconds": 10})
        state = result.structured_content
    assert state["status"] == ("failed" if failure else "completed"), json.dumps(state, indent=2)
    assert result.is_error == failure
    return result


def config(app_state):
    return StdioServerParameters(command=sys.executable, args=["-m", "cleancad_mcp", "--state-dir", str(app_state)])


def test_model_ownership_images_save_handoff_and_disconnect(app_state, tmp_path):
    async def test():
        async with Client(config(app_state)) as client:
            a = (await client.call_tool("open_session", {"name": "MCP part author"})).structured_content["session"]
            b = (await client.call_tool("open_session", {"name": "MCP observer"})).structured_content["session"]
            assert a != b
            result = await completed(client, "execute_python", {"session": a, "code":
                "import cleancad as cc\nd = cc.Design('MCP plate')\n"
                "with d.batch('Plate', strict=True):\n    d.param('width', '40 mm')\n"
                "    s = d.sketch('Outline', 'XY')\n    s.rect_center((0, 0), 'width', 30)\n"
                "    d.extrude('Plate', s, 5)\nprint('café Ω')", "result": "{'bodies': len(d.bodies), 'errors': d.errors}"})
            assert result.structured_content["result"] == {"bodies": 1, "errors": {}}
            assert "café Ω" in result.structured_content["stdout"]
            namespace = await completed(client, "execute_python", {"session": b, "code": "", "result": "'d' in globals()"})
            assert namespace.structured_content["result"] is False
            overview = await completed(client, "workspace", {"session": b})
            assert overview.structured_content["result"]["agent"]["documents"] == []
            assert any(d["name"] == "MCP plate" for d in overview.structured_content["result"]["documents"])
            inspect = await completed(client, "inspect_document", {"session": b, "document": "MCP plate"})
            assert inspect.structured_content["result"]["snapshot"]
            assert len(inspect.structured_content["result"]["model"]["bodies"]) == 1
            refusal = await completed(client, "execute_python", {"session": b, "code":
                "import cleancad as cc\ncc.app.design('MCP plate')"}, failure=True)
            assert "reserved" in refusal.structured_content["error"]["message"]
            rendered = await completed(client, "image", {"session": b, "document": "MCP plate", "width": 240, "height": 180})
            png = next(c for c in rendered.content if c.type == "image")
            assert base64.b64decode(png.data).startswith(b"\x89PNG\r\n\x1a\n")
            assert "png" not in rendered.structured_content["result"]
            assert (await completed(client, "workspace", {"session": b})).structured_content["result"]["agent"]["documents"] == []
            doc = await completed(client, "api_help", {"session": a, "symbol": "Design.extrude"})
            assert "distance" in doc.structured_content["result"]["signature"]
            path = tmp_path / "plate with spaces.ccd"
            saved = await completed(client, "save_document", {"session": a, "path": str(path), "document": "MCP plate"})
            assert saved.structured_content["result"]["errors"] == {} and path.is_file()
            released = await completed(client, "release_documents", {"session": a})
            assert released.structured_content["result"]["documents"] == []
            await completed(client, "execute_python", {"session": b, "code":
                "d = cc.app.design('MCP plate')\nd.set(width='45 mm')\nd._doc.begin('unfinished')\nd.set(width='99 mm')"})
            await client.call_tool("close_session", {"session": b})
            # Native cleanup is queued on the script thread ahead of the next entry.
            recovered = await completed(client, "execute_python", {"session": a, "code":
                "d = cc.app.design('MCP plate')", "result": "d.params['width']"})
            assert recovered.structured_content["result"] == 45
            assert (await completed(client, "release_documents", {"session": a})).structured_content["result"]["documents"] == []
            await client.call_tool("close_session", {"session": a})
    asyncio.run(test())


def test_cancel_active_and_queued_jobs_and_recover(app_state):
    async def test():
        async with Client(config(app_state)) as client:
            a = (await client.call_tool("open_session", {"name": "MCP running"})).structured_content["session"]
            b = (await client.call_tool("open_session", {"name": "MCP queued"})).structured_content["session"]
            active = (await client.call_tool("execute_python", {"session": a, "code":
                "print('started', flush=True)\nwhile True: pass", "wait_seconds": 0})).structured_content
            for _ in range(20):
                progress = (await client.call_tool("job_status", {"session": a, "job": active["job"], "wait_seconds": .05})).structured_content
                if "started" in progress["stdout"]:
                    break
            assert "started" in progress["stdout"]
            queued = (await client.call_tool("execute_python", {"session": b, "code": "should_not_exist = 1", "wait_seconds": 0})).structured_content
            assert (await client.call_tool("execute_python", {"session": b, "code": "pass"})).is_error
            await client.call_tool("cancel_job", {"session": b, "job": queued["job"]})
            await client.call_tool("cancel_job", {"session": a, "job": active["job"]})
            for session, job in [(a, active["job"]), (b, queued["job"])]:
                end = await client.call_tool("job_status", {"session": session, "job": job, "wait_seconds": 10})
                assert end.is_error and end.structured_content["status"] == "cancelled", end
            check = await completed(client, "execute_python", {"session": b, "code": "", "result": "'should_not_exist' in globals()"})
            assert check.structured_content["result"] is False
            err = await completed(client, "execute_python", {"session": a, "code": "raise ValueError('test error')"}, failure=True)
            assert "test error" in err.structured_content["error"]["traceback"]
            await completed(client, "execute_python", {"session": a, "code": "import asyncio\nawait asyncio.sleep(0)", "result": "42"})
            for session in (a, b):
                assert (await completed(client, "release_documents", {"session": session})).structured_content["result"]["documents"] == []
                await client.call_tool("close_session", {"session": session})
    asyncio.run(test())


def test_mcp_process_exit_releases_ownership(app_state):
    async def test():
        async with Client(config(app_state)) as observer:
            watch = (await observer.call_tool("open_session", {"name": "MCP cleanup observer"})).structured_content["session"]
            async with Client(config(app_state)) as owner:
                session = (await owner.call_tool("open_session", {"name": "MCP departing client"})).structured_content["session"]
                await completed(owner, "execute_python", {"session": session, "code":
                    "import cleancad as cc\nd = cc.Design('MCP disconnect')\nd.param('width', 10)\n"
                    "d._doc.begin('unfinished')\nd.set(width=99)"})
            after = await completed(observer, "execute_python", {"session": watch, "code":
                "import cleancad as cc\nd = cc.app.design('MCP disconnect')", "result": "d.params['width']"})
            assert after.structured_content["result"] == 10
            assert (await completed(observer, "release_documents", {"session": watch})).structured_content["result"]["documents"] == []
    asyncio.run(test())


def test_viewport_and_markup_images(app_state):
    async def test():
        async with Client(config(app_state)) as client:
            session = (await client.call_tool("open_session", {"name": "MCP images"})).structured_content["session"]
            await completed(client, "execute_python", {"session": session, "code":
                "import cleancad as cc\nd = cc.Design('MCP markup plate')\n"
                "s = d.sketch('Profile', 'XY')\ns.rect_center((0, 0), 40, 30)\nd.extrude('Plate', s, 5)\n"
                "cc.app.fit()\ncc.app.wait(150)"})
            shot = await completed(client, "image", {"session": session, "mode": "viewport", "width": 320, "height": 240})
            assert any(c.type == "image" for c in shot.content)
            markup = await completed(client, "execute_python", {"session": session, "code":
                "cc.app.command('agent_markup')\ncc.app.wait(100)\n"
                "cc.app.set_widget('markup:message', 'Check this plate.')\n"
                "cc.app.mouse('click', 10, 10, widget='markup:submit')\n"
                "requests = cc.app.markups(document=d.name)\n"
                "cc.app.mouse('click', 10, 10, widget='markup:close')", "result": "requests[0]['id']"})
            markup_id = markup.structured_content["result"]
            await completed(client, "release_documents", {"session": session})
            read = await completed(client, "read_markup", {"session": session, "markup": markup_id})
            assert read.structured_content["result"]["markup"]["message"] == "Check this plate."
            assert any(c.type == "image" for c in read.content)
            resolved = await completed(client, "resolve_markup", {"session": session, "markup": markup_id, "reply": "Checked."})
            assert resolved.structured_content["result"]["reply"] == "Checked."
            overview = await completed(client, "workspace", {"session": session})
            assert overview.structured_content["result"]["agent"]["documents"] == []
            assert not overview.structured_content["result"]["markups"]
            await client.call_tool("close_session", {"session": session})
    asyncio.run(test())

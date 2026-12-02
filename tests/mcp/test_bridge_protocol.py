"""Source/legacy protocol regressions without importing the native CAD extension."""

import base64
import importlib.util
import io
import marshal
from pathlib import Path
import sys
import types

import pytest


@pytest.fixture
def bridge(monkeypatch):
    package = types.ModuleType("_mcp_test_cad")
    package.__path__ = []
    native = types.SimpleNamespace(app_available=lambda: False, agent_begin=lambda *_: None,
                                   agent_end=lambda: None, agent_session=lambda: '{"name":"test"}',
                                   agent_disconnect=lambda *_: None)
    activity = types.SimpleNamespace(begin=lambda *_, **kwargs: "entry", end=lambda *_: None, output=lambda *_: None,
                                     error_text=str)
    package._native, package._activity = native, activity
    monkeypatch.setitem(sys.modules, package.__name__, package)
    path = Path(__file__).resolve().parents[2] / "py/cleancad/_bridge.py"
    spec = importlib.util.spec_from_file_location(package.__name__ + "._bridge", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    monkeypatch.setattr(module, "_interrupt", lambda *_: None)
    return module


def execute(bridge, conn, source, result=None, **extra):
    conn.w.seek(0)
    conn.w.truncate()
    message = dict(op="run_source", id="entry", source=source, result=result, **extra)
    conn.pending["entry"] = message
    bridge._run(conn, message)
    conn.w.seek(0)
    messages = []
    while (message := bridge.read_frame(conn.w)) is not None:
        messages.append(message)
    return messages


def test_source_namespace_output_and_await(bridge):
    conn = bridge._Conn(io.BytesIO(), io.BytesIO(), "test", True)
    messages = execute(bridge, conn, "import asyncio, sys\nx = 40\nawait asyncio.sleep(0)\n"
                       "print('café Ω')\nprint('error stream', file=sys.stderr)", "{'answer': x + 2}")
    assert messages[-1] == {"id": "entry", "ok": True, "result": {"answer": 42}}
    assert any(m.get("out") == "café Ω\n" for m in messages)
    assert any(m.get("err") == "error stream\n" for m in messages)
    assert execute(bridge, conn, "x += 1", "x")[-1]["result"] == 41
    assert not conn.pending
    bridge._disconnect(conn)


@pytest.mark.parametrize("source,expression,error", [
    ("if", None, "SyntaxError"),
    ("raise RuntimeError('oops')", None, "RuntimeError"),
    ("x = 3", "set([x])", "TypeError"),
    ("x = 3", "float('nan')", "ValueError"),
    ("x = 3", "1 / 0", "ZeroDivisionError"),
])
def test_failed_entry_recovers(bridge, source, expression, error):
    conn = bridge._Conn(io.BytesIO(), io.BytesIO(), "test", True)
    assert execute(bridge, conn, source, expression)[-1]["error"]["type"] == error
    assert not conn.pending
    assert execute(bridge, conn, "x = 8", "x")[-1]["result"] == 8


def test_cancelled_queue_never_runs_source(bridge):
    conn = bridge._Conn(io.BytesIO(), io.BytesIO(), "test", True)
    result = execute(bridge, conn, "side_effect = True", _cancelled=True)[-1]
    assert result["error"]["type"] == "KeyboardInterrupt"
    assert "side_effect" not in conn.namespace
    assert not conn.pending


def test_legacy_compiled_entries_remain_supported(bridge):
    conn = bridge._Conn(io.BytesIO(), io.BytesIO(), "test", True)
    code = base64.b64encode(marshal.dumps(compile("value = 17", "<legacy>", "exec"))).decode()
    bridge._run(conn, {"op": "run", "id": 1, "code": code})
    conn.w.seek(0)
    assert bridge.read_frame(conn.w) == {"id": 1, "ok": True}
    assert execute(bridge, conn, "", "value")[-1]["result"] == 17


def test_result_expression_is_compiled_before_any_edits(bridge):
    conn = bridge._Conn(io.BytesIO(), io.BytesIO(), "test", True)
    assert execute(bridge, conn, "side_effect = True", "invalid(")[-1]["error"]["type"] == "SyntaxError"
    assert "side_effect" not in conn.namespace

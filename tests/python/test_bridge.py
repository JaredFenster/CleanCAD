"""The bridge protocol, in-process: a client on pipes, the server pumped on this thread."""

import base64
import marshal
import os
import threading

import pytest

from cleancad import _bridge


@pytest.fixture(scope="module")
def client():
    c2s_r, c2s_w = os.pipe()   # client -> server
    s2c_r, s2c_w = os.pipe()   # server -> client
    _bridge.start(stdio=(c2s_r, s2c_w), listen=False)
    w = os.fdopen(c2s_w, "wb", buffering=0)
    r = os.fdopen(s2c_r, "rb", buffering=0)
    return r, w


def run(client, source, rid):
    r, w = client
    code = compile(source, "<entry %d>" % rid, "exec")
    _bridge.write_frame(w, {"op": "run", "id": rid, "code": base64.b64encode(marshal.dumps(code)).decode()})
    frames = []
    done = threading.Event()

    def read():
        while True:
            m = _bridge.read_frame(r)
            frames.append(m)
            if m is None or "ok" in m or "error" in m:
                done.set()
                return

    t = threading.Thread(target=read, daemon=True)
    t.start()
    while not done.wait(0.01):
        _bridge.pump()            # what the app's main loop does when waiting_fd() is readable
    return frames


def test_hello(client):
    r, w = client
    _bridge.write_frame(w, {"op": "hello"})
    h = _bridge.read_frame(r)
    assert h["op"] == "hello" and h["python"][:2] == [3, 12]


def test_output_streams_and_namespace_persists(client):
    frames = run(client, "x = 21\nprint('hello')\nimport sys; print('oops', file=sys.stderr)", 1)
    assert {"id": 1, "out": "hello\n"} in frames
    assert {"id": 1, "err": "oops\n"} in frames
    assert frames[-1] == {"id": 1, "ok": True}
    frames = run(client, "print(x * 2)", 2)
    assert {"id": 2, "out": "42\n"} in frames


def test_errors_carry_frames(client):
    frames = run(client, "a = 1\nb = a / 0", 3)
    err = frames[-1]["error"]
    assert err["type"] == "ZeroDivisionError"
    assert err["frames"][-1][:2] == ["<entry 3>", 2]
    assert "_bridge.py" not in err["traceback"]


def test_cleancad_api_through_the_bridge(client):
    frames = run(client, (
        "import cleancad as cc\n"
        "d = cc.Design(show=False)\n"
        "s = d.sketch(plane='XY'); s.rect((0, 0), (10, 10))\n"
        "d.extrude('b', s, 2)\n"
        "print(round(d.volume(), 6))"), 4)
    assert {"id": 4, "out": "200.0\n"} in frames


def test_starter_disconnect_keeps_app_for_other_clients(monkeypatch):
    import io
    import weakref
    monkeypatch.setattr(_bridge, "_connections", weakref.WeakSet())
    monkeypatch.setattr(_bridge, "_on_stdio_closed", None)
    quit_calls = []
    starter = _bridge._Conn(io.BytesIO(), io.BytesIO(), "stdio", True, lambda: quit_calls.append(True))
    peer = _bridge._Conn(io.BytesIO(), io.BytesIO(), "tcp", True)
    starter.closed = True
    _bridge._disconnect(starter)
    assert quit_calls == []
    peer.closed = True
    _bridge._disconnect(peer)
    assert quit_calls == [True]
    _bridge._disconnect(peer)
    assert quit_calls == [True]

"""The bridge: lets another process run code inside this CleanCAD, as if it ran here.

Clients send source text or a compiled code object. Source is compiled inside the app;
compiled entries require the same CPython minor version on both sides. Entries execute on
the script thread, one at a time, in separate persistent namespaces with native document
ownership. The window keeps handling input. Printed output and optional JSON results cross
the wire; modeling uses the ordinary embedded API. An interrupt raises KeyboardInterrupt.

Wire: frames of a 4-byte little-endian length and UTF-8 JSON, both ways.
  client -> {"op": "hello", "token"?: ...}          (TCP connections must present the token)
         -> {"op": "run", "id": n, "code": base64(marshal(code object))}
         -> {"op": "run_source", "id": n, "source": text, "result"?: expression}
         -> {"op": "interrupt", "id": n}             (KeyboardInterrupt in the running entry)
  server -> {"op": "hello", "python": [3, 12], "pid", "app": "CleanCAD", "version"}
         -> {"id": n, "out": text} / {"id": n, "err": text}   (streamed while it runs)
         -> {"id": n, "ok": true} | {"id": n, "error": {"type", "message", "traceback"}}

Transports: the app's own stdin/stdout (`cleancad --bridge`, started by the client), and a
listener on 127.0.0.1 with a random port and a token, recorded in bridge.json in the app's state
directory (user-only), for clients that attach to an app that is already running.
"""

import asyncio
import ast
import base64
import inspect
import itertools
import io
import json
import marshal
import os
import queue
import secrets
import socket
import struct
import sys
import threading
import traceback
import weakref

_HEADER = struct.Struct("<I")
_MAX_FRAME = 256 * 1024 * 1024

_queue = queue.Queue()
_wake_r = _wake_w = None
_token = None
_listener = None
_info_path = None
_on_stdio_closed = None
_connections = weakref.WeakSet()
_serial = itertools.count(1)


# ---- framing -----------------------------------------------------------------------------

def _read_exact(r, n):
    chunks, got = [], 0
    while got < n:
        b = r.read(n - got)
        if not b:
            return None
        chunks.append(b)
        got += len(b)
    return b"".join(chunks)


def read_frame(r):
    """One frame from a binary reader, or None at the end of the stream."""
    head = _read_exact(r, 4)
    if head is None:
        return None
    (n,) = _HEADER.unpack(head)
    if n > _MAX_FRAME:
        raise ValueError("bridge frame too large (%d bytes)" % n)
    body = _read_exact(r, n)
    return None if body is None else json.loads(body.decode("utf-8"))


def write_frame(w, obj, lock=None):
    data = json.dumps(obj).encode("utf-8")
    if lock:
        with lock:
            w.write(_HEADER.pack(len(data)) + data)
            w.flush()
    else:
        w.write(_HEADER.pack(len(data)) + data)
        w.flush()


def state_dir():
    if os.environ.get("CLEANCAD_STATE_DIR"):   # an app of another checkout's own (see AGENTS.md)
        return os.environ["CLEANCAD_STATE_DIR"]
    if sys.platform == "win32":
        return os.path.join(os.environ.get("LOCALAPPDATA", os.path.expanduser("~")), "CleanCAD")
    base = os.environ.get("XDG_STATE_HOME") or os.path.join(os.path.expanduser("~"), ".local", "state")
    return os.path.join(base, "cleancad")


def info_path():
    return os.path.join(state_dir(), "bridge.json")


# ---- connections -------------------------------------------------------------------------

class _Conn:
    def __init__(self, reader, writer, name, trusted, on_close=None):
        self.r, self.w, self.name = reader, writer, name
        self.trusted = trusted
        self.on_close = on_close
        self.lock = threading.Lock()
        self.running = None        # id of the entry running for this client (on the app's script thread)
        self.thread = None         # the thread it runs on
        self.closed = False
        self.document = None       # this connection's target; the user's tab can change between entries
        self.id = secrets.token_hex(16)
        self.label = "Agent %d" % next(_serial)
        self.namespace = {"__name__": "__main__", "__builtins__": __builtins__}
        self.loop = None
        self.cleaned = False
        self.pending = {}          # source entries, including queued entries that can be cancelled
        _connections.add(self)

    def hello(self, msg):
        label = msg.get("name")
        if isinstance(label, str) and label and len(label.encode("utf-8")) <= 120 and all(ord(c) >= 32 for c in label):
            self.label = label
        self.send(dict(_hello(), session=self.id, agent=self.label))

    def send(self, obj):
        if self.closed:
            return
        try:
            write_frame(self.w, obj, self.lock)
        except (OSError, ValueError):
            self.closed = True


class _Stream(io.TextIOBase):
    """sys.stdout / sys.stderr while an entry runs: text goes to the client as it is written."""

    activity = None   # its row in the window's feed

    def __init__(self, conn, rid, kind):
        self.conn, self.rid, self.kind = conn, rid, kind
        self.buf = []
        self.size = 0

    def writable(self):
        return True

    @property
    def encoding(self):
        return "utf-8"

    def isatty(self):
        return False

    def write(self, s):
        if not isinstance(s, str):
            raise TypeError("write() argument must be str, not %s" % type(s).__name__)
        self.buf.append(s)
        self.size += len(s)
        if "\n" in s or self.size > 8192:
            self.flush()
        return len(s)

    def flush(self):
        if self.buf:
            text, self.buf, self.size = "".join(self.buf), [], 0
            if self.activity:
                from . import _activity
                _activity.output(self.activity, text)
            self.conn.send({"id": self.rid, self.kind: text})


def _hello():
    from . import _native
    return {"op": "hello", "app": "CleanCAD", "python": list(sys.version_info[:2]),
            "pid": os.getpid(), "window": _native.app_available(),
            "capabilities": ["run_source", "json_result", "cancel_queued"]}


def _reader(conn):
    """Reads one client's frames (on its own thread); entries go to the queue the app's script thread runs."""
    authed = conn.trusted
    try:
        while True:
            try:
                msg = read_frame(conn.r)
            except (OSError, ValueError):
                msg = None
            if msg is None:
                break
            op = msg.get("op")
            if not authed:
                if op == "hello" and isinstance(msg.get("token"), str) and secrets.compare_digest(msg["token"], _token):
                    authed = True
                    conn.hello(msg)
                    continue
                conn.send({"op": "error", "message": "bridge: bad or missing token"})
                break
            if op == "hello":
                conn.hello(msg)
            elif op == "interrupt":
                pending = conn.pending.get(msg.get("id"))
                if pending is not None:
                    pending["_cancelled"] = True
                if conn.running is not None and conn.running == msg.get("id") and conn.thread is not None:
                    _interrupt(conn.thread)
            elif op in ("run", "run_source"):
                if op == "run_source":
                    rid = msg.get("id")
                    if not isinstance(rid, (str, int)) or rid in conn.pending:
                        conn.send({"id": rid, "error": {"type": "BridgeError", "message": "missing or duplicate entry id",
                                                        "traceback": ""}})
                        continue
                    # Only the reader may set this flag. Never accept it from a client.
                    msg.pop("_cancelled", None)
                    conn.pending[rid] = msg
                _queue.put((conn, msg))
                try:
                    _wake_w.send(b"!")
                except OSError:
                    pass
            else:
                conn.send({"id": msg.get("id"), "error": {"type": "BridgeError", "message": "unknown op %r" % op,
                                                          "traceback": ""}})
    finally:
        conn.closed = True
        if conn.running is not None and conn.thread is not None:
            _interrupt(conn.thread)
        # Native handles and transactions belong to the script thread. Never release another client's active entry.
        _queue.put((conn, {"op": "disconnect"}))
        try:
            _wake_w.send(b"!")
        except OSError:
            pass


def _interrupt(thread, exc=KeyboardInterrupt):
    """exc raised in that thread, where it next runs Python (a native call it's in finishes first); None: one pending there
    taken back."""
    import ctypes
    ctypes.pythonapi.PyThreadState_SetAsyncExc(ctypes.c_ulong(thread), ctypes.py_object(exc) if exc is not None else None)


def _accept():
    while True:
        try:
            sock, _ = _listener.accept()
        except OSError:
            return
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        conn = _Conn(sock.makefile("rb"), sock.makefile("wb"), "tcp", trusted=False)
        threading.Thread(target=_reader, args=(conn,), name="cleancad-bridge", daemon=True).start()


# ---- running entries (script thread) --------------------------------------------------------

def _error(e):
    """An exception as the client needs it: its type and message, the formatted traceback and
    its frames (without the bridge's own), so the client can raise it as if it happened there."""
    tb = e.__traceback__
    while tb is not None and tb.tb_frame.f_code.co_filename == __file__:
        tb = tb.tb_next
    frames = [[f.filename, f.lineno or 1, f.name, f.line or ""] for f in traceback.extract_tb(tb)]
    return {"type": type(e).__name__, "message": str(e), "frames": frames,
            "traceback": "".join(traceback.format_exception(type(e), e, tb))}


def _disconnect(conn):
    global _on_stdio_closed
    if conn.cleaned:
        return
    from . import _native
    _native.agent_disconnect(conn.id)
    conn.document = None
    conn.namespace.clear()
    conn.pending.clear()
    if conn.loop is not None:
        conn.loop.close()
        conn.loop = None
    conn.cleaned = True
    if conn.on_close:
        _on_stdio_closed = conn.on_close
    # An app started by a REPL stays alive while another client is still attached.
    if _on_stdio_closed and not any(not c.closed for c in list(_connections)):
        callback, _on_stdio_closed = _on_stdio_closed, None
        callback()


def _run(conn, msg):
    if msg.get("op") == "disconnect":
        _disconnect(conn)
        return
    rid = msg.get("id")
    if conn.closed:
        return
    source_entry = msg.get("op") == "run_source"
    try:
        if msg.get("_cancelled"):
            conn.pending.pop(rid, None)
            conn.send({"id": rid, "error": {"type": "KeyboardInterrupt", "message": "cancelled before execution",
                                            "traceback": ""}})
            return
        if source_entry:
            source = msg["source"]
            if not isinstance(source, str) or len(source.encode("utf-8")) > 1024 * 1024:
                raise ValueError("source must be text of at most 1 MiB")
            code = compile(source, "<CleanCAD client>", "exec", flags=ast.PyCF_ALLOW_TOP_LEVEL_AWAIT)
            expression = msg.get("result")
            if expression is not None and (not isinstance(expression, str) or len(expression.encode("utf-8")) > 65536):
                raise ValueError("result expression must be text of at most 64 KiB")
            result_code = compile(expression, "<CleanCAD result>", "eval") if expression else None
        else:
            code = marshal.loads(base64.b64decode(msg["code"]))
    except Exception as e:  # noqa: BLE001
        conn.pending.pop(rid, None)
        conn.send({"id": rid, "error": _error(e) if source_entry else
                   {"type": "BridgeError", "message": "can't load the code: %s" % e, "traceback": ""}})
        return
    # The window's feed: who's running what. (Late: _native may not be ready at import.)
    from . import _activity
    key = _activity.begin(conn.label + " [" + conn.id[:6] + "]", code, msg.get("source"), entry_id=msg.get("entry_id"))
    out, err = _Stream(conn, rid, "out"), _Stream(conn, rid, "err")
    out.activity = err.activity = key
    saved = sys.stdout, sys.stderr
    sys.stdout, sys.stderr = out, err
    reply = {"id": rid, "ok": True}
    failed = None
    from . import _native
    window_context = _native.app_available()
    started = False
    try:
        _native.agent_begin(conn.id, conn.label)
        started = True
        if window_context:
            _native.app_document_context(conn.document, True)
        conn.thread = threading.get_ident()
        conn.running = rid
        if msg.get("_cancelled"):
            raise KeyboardInterrupt("cancelled before execution")
        result = eval(code, conn.namespace)
        if code.co_flags & inspect.CO_COROUTINE:
            if conn.loop is None:
                conn.loop = asyncio.new_event_loop()
            conn.loop.run_until_complete(result)
        if source_entry:
            value = eval(result_code, conn.namespace) if result_code else None
            # Fail here, inside the protected entry, rather than during frame delivery.
            encoded = json.dumps(value, allow_nan=False)
            if len(encoded.encode("utf-8")) > 16 * 1024 * 1024:
                raise ValueError("JSON result exceeds 16 MiB; return a smaller summary")
            reply["result"] = json.loads(encoded)
    except BaseException as e:  # noqa: BLE001  (KeyboardInterrupt and SystemExit included)
        reply = {"id": rid, "error": _error(e)}
        failed = _activity.error_text(e)
    finally:
        conn.running = None
        conn.thread = None
        conn.pending.pop(rid, None)
        _interrupt(threading.get_ident(), None)   # (one that came as it ended: not for what runs next)
        if window_context:
            try:
                conn.document = _native.app_document_context(None, False)
            except RuntimeError:
                pass   # the app may be closing; still restore streams and deliver the entry's result
        if started:
            conn.label = json.loads(_native.agent_session())["name"]
            _native.agent_end()
        sys.stdout, sys.stderr = saved
        out.flush()
        err.flush()
    _activity.end(key, failed)
    conn.send(reply)


def waiting_fd():
    """A socket readable while entries wait; the app watches it and calls pump()."""
    return _wake_r.fileno()


_pumping = False


def pump():
    """Runs every waiting entry, here and now (the app calls this on its script thread). Not inside a running entry: what came
    meanwhile runs after it, in order."""
    global _pumping
    try:
        while _wake_r.recv(4096):
            pass
    except (BlockingIOError, OSError):
        pass
    if _pumping:
        return
    _pumping = True
    try:
        _pump_queue()
    finally:
        _pumping = False


def _pump_queue():
    while True:
        try:
            conn, msg = _queue.get_nowait()
        except queue.Empty:
            return
        _run(conn, msg)


# ---- start / relay -------------------------------------------------------------------------

def start(stdio=None, listen=True, on_stdio_closed=None):
    """Starts serving. stdio: (in_fd, out_fd) of a client that started this app; when it goes
    away, on_stdio_closed() runs once all attached clients have disconnected."""
    global _wake_r, _wake_w, _token, _listener, _info_path
    _wake_r, _wake_w = socket.socketpair()
    _wake_r.setblocking(False)
    if stdio is not None:
        conn = _Conn(os.fdopen(stdio[0], "rb", buffering=0), os.fdopen(stdio[1], "wb", buffering=0), "stdio",
                     trusted=True, on_close=on_stdio_closed)
        threading.Thread(target=_reader, args=(conn,), name="cleancad-bridge-stdio", daemon=True).start()
    if listen:
        _token = secrets.token_hex(24)
        _listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        _listener.bind(("127.0.0.1", 0))
        _listener.listen(8)
        port = _listener.getsockname()[1]
        os.makedirs(state_dir(), exist_ok=True)
        _info_path = info_path()
        tmp = _info_path + ".tmp"
        fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
        with os.fdopen(fd, "w") as f:
            json.dump({"port": port, "token": _token, "pid": os.getpid()}, f)
        os.replace(tmp, _info_path)
        threading.Thread(target=_accept, name="cleancad-bridge-accept", daemon=True).start()
    return waiting_fd()


def stop():
    """Removes bridge.json if it is still ours."""
    # Reader threads may outlive Python's module teardown. Drop their native handles before nanobind is finalised.
    for conn in list(_connections):
        conn.document = None
        conn.namespace.clear()
    from . import _activity
    _activity._inprocess_document = None
    try:
        if _info_path:
            with open(_info_path) as f:
                if json.load(f).get("pid") == os.getpid():
                    os.remove(_info_path)
    except (OSError, ValueError):
        pass


def relay_if_running(in_fd, out_fd):
    """If a CleanCAD is already serving, pipe this process's stdio to it and return True when
    the client is done; False if there is none (the caller then becomes the app itself)."""
    try:
        with open(info_path()) as f:
            info = json.load(f)
        sock = socket.create_connection(("127.0.0.1", int(info["port"])), timeout=2)
    except (OSError, ValueError, KeyError):
        return False
    # The port may be stale (that app is gone) and now belong to something else: the handshake
    # must come back quickly and be ours, or this process becomes the app itself.
    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    sr, sw = sock.makefile("rb"), sock.makefile("wb")
    try:
        write_frame(sw, {"op": "hello", "token": info.get("token", "")})
        ok = (read_frame(sr) or {}).get("op") == "hello"
    except (OSError, ValueError):
        ok = False
    if not ok:
        sock.close()
        return False
    sock.settimeout(None)
    # Authenticated: from here on the client talks to the app directly.
    cin, cout = os.fdopen(in_fd, "rb", buffering=0), os.fdopen(out_fd, "wb", buffering=0)

    def pipe(src, dst):
        try:
            while True:
                b = src.read1(65536) if hasattr(src, "read1") else src.read(65536)
                if not b:
                    break
                dst.write(b)
                dst.flush()
        except OSError:
            pass
        finally:
            try:
                sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass

    up = threading.Thread(target=pipe, args=(cin, sw), daemon=True)
    up.start()
    pipe(sr, cout)
    return True

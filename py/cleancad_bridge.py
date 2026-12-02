#!/usr/bin/env python3
"""Run Python entries inside the CleanCAD desktop app through its local bridge.

    python py/cleancad_bridge.py -c 'import cleancad as cc; print(cc.app.design())'
    python py/cleancad_bridge.py model.py

An already-running app is reused; otherwise the client starts one that closes when its last
connection ends. Each persistent connection owns its namespace and document reservations.
Output streams back and Ctrl+C interrupts the remote entry. No modeling calls are proxied.

This compiled-code client requires the app's CPython minor version (3.12). The optional MCP
adapter sends source text instead. Set CLEANCAD_EXE to the app, CLEANCAD_AGENT_NAME to an owner
label, and CLEANCAD_BRIDGE_LOG to the app log path. External integrations import Bridge
and retain one instance per session; they own their transport and startup configuration.
"""

import base64
import builtins
import importlib.util
import itertools
import linecache
import marshal
import os
import queue
import subprocess
import sys
import tempfile
import threading
import types

_here = os.path.dirname(os.path.abspath(__file__))


def _load_wire():
    """read_frame / write_frame from the server's module, loaded by path: importing the cleancad
    package itself would need its native extension, which lives on the other side."""
    spec = importlib.util.spec_from_file_location("cleancad_bridge_wire", os.path.join(_here, "cleancad", "_bridge.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod.read_frame, mod.write_frame


read_frame, write_frame = _load_wire()


class RemoteError(Exception):
    """An exception raised in CleanCAD whose type doesn't exist here (OpError, ...)."""


def _remote_exception(err):
    """The exception to raise here: the same builtin type when there is one, else a RemoteError
    subclass of the same name; the full CleanCAD-side traceback rides along as .remote_traceback."""
    name = err.get("type") or "RemoteError"
    message = err.get("message", "")
    if name == "KeyboardInterrupt":
        return KeyboardInterrupt()
    builtin = getattr(builtins, name, None)
    exc = None
    if isinstance(builtin, type) and issubclass(builtin, Exception):
        try:
            exc = builtin(message)
        except Exception:  # noqa: BLE001  (a constructor with other arguments)
            exc = None
    if exc is None:
        exc = type(name, (RemoteError,), {"__module__": "cleancad"})(message)
    exc.remote_traceback = err.get("traceback", "")
    return exc


def _raise_through(exc, frames):
    """Raises exc through a chain of frames with CleanCAD's file names, line numbers and function
    names, so tracebacks here (and the launcher's report: the entry line, the innermost frame) read as
    if the code had run here."""
    if not frames:
        raise exc
    call = None
    for filename, lineno, name, text in reversed(frames):
        if text and filename not in linecache.cache:
            lines = [""] * (lineno - 1) + [text + "\n"]
            linecache.cache[filename] = (len(text), None, lines, filename)
        body = "raise __cleancad_exc__" if call is None else "__cleancad_next__()"
        code = compile("\n" * (max(lineno, 1) - 1) + body, filename, "exec").replace(co_name=name, co_qualname=name)
        call = types.FunctionType(code, {"__cleancad_exc__": exc, "__cleancad_next__": call}, name)
    call()


def _entry_source(code):
    """What the launcher is running here, if it is: it keeps an entry's text in linecache."""
    try:
        return "".join(linecache.getlines(code.co_filename)) or None
    except Exception:  # noqa: BLE001
        return None


class Bridge:
    def __init__(self, exe=None, log=None, *, env=None):
        exe = exe or os.environ.get("CLEANCAD_EXE") or os.path.join(os.path.dirname(_here), "build", "windows",
                                                                     "cleancad.exe")
        if not os.path.exists(exe):
            raise SystemExit("cleancad_bridge: no CleanCAD at %s (build it, or set CLEANCAD_EXE)" % exe)
        log = log or os.environ.get("CLEANCAD_BRIDGE_LOG", os.path.join(tempfile.gettempdir(), "cleancad-bridge.log"))
        self._log = open(log, "ab")
        # The app (or its relay to an app already running) speaks the bridge protocol on stdio.
        self.proc = subprocess.Popen([exe, "--bridge"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=self._log, bufsize=0, start_new_session=True, env=env)
        self.r, self.w = self.proc.stdout, self.proc.stdin
        self._ids = itertools.count(1)
        self._lock = threading.Lock()
        write_frame(self.w, {"op": "hello", "name": os.environ.get("CLEANCAD_AGENT_NAME", "")})
        hello = read_frame(self.r)
        if not hello or hello.get("op") != "hello":
            raise SystemExit("cleancad_bridge: CleanCAD didn't answer (see %s): %r" % (log, hello))
        if tuple(hello["python"]) != tuple(sys.version_info[:2]):
            raise SystemExit("cleancad_bridge: CleanCAD runs Python %d.%d, this is %d.%d; use the same minor version"
                             % (*hello["python"], *sys.version_info[:2]))
        self.hello = hello
        # Frames are read on a thread of their own, so an interrupt (the launcher int, Ctrl+C) can only
        # ever interrupt waiting for one, never a read halfway through a frame.
        self._inbox = queue.Queue()
        self._eof = threading.Event()
        threading.Thread(target=self._read_loop, name="cleancad-bridge-reader", daemon=True).start()

    def _read_loop(self):
        try:
            while True:
                msg = read_frame(self.r)
                if msg is None:
                    break
                self._inbox.put(msg)
        except (OSError, ValueError):
            pass
        finally:
            self._eof.set()
            self._inbox.put(None)

    def _next(self):
        while True:
            try:
                return self._inbox.get(timeout=0.25)
            except queue.Empty:
                continue

    def run(self, code, source=None, *, entry_id=None):
        """Runs a code object in CleanCAD; streams its output here; raises what it raised. `source`:
        its text, for the window's activity feed (never needed to run it)."""
        rid = next(self._ids)
        if source is None:
            source = _entry_source(code)
        with self._lock:
            write_frame(self.w, {"op": "run", "id": rid, "source": source, "entry_id": entry_id, "code": base64.b64encode(marshal.dumps(code)).decode()})
        interrupted = False
        while True:
            try:
                msg = self._next()
            except KeyboardInterrupt:
                # the launcher int (or Ctrl+C): interrupt the entry over there, then wait for its end.
                if not interrupted:
                    interrupted = True
                    with self._lock:
                        write_frame(self.w, {"op": "interrupt", "id": rid})
                continue
            if msg is None:
                raise ConnectionError("CleanCAD closed the bridge")
            if msg.get("id") != rid:
                continue
            if "out" in msg:
                sys.stdout.write(msg["out"])
                sys.stdout.flush()
            elif "err" in msg:
                sys.stderr.write(msg["err"])
                sys.stderr.flush()
            elif msg.get("ok"):
                return
            elif "error" in msg:
                _raise_through(_remote_exception(msg["error"]), msg["error"].get("frames"))

    def run_source(self, source, filename="<cleancad_bridge>"):
        self.run(compile(source, filename, "exec"), source)

    def closed(self):
        return self._eof.is_set() or self.proc.poll() is not None

    def close(self):
        """Disconnect without saving. The app cleans ownership after active work ends."""
        if not self.w.closed:
            self.w.close()
        self._log.close()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()


def main(argv):
    if len(argv) >= 2 and argv[0] == "-c":
        source, filename = argv[1], "<-c>"
    elif len(argv) == 1:
        with open(argv[0]) as f:
            source, filename = f.read(), argv[0]
    else:
        print(__doc__)
        return 2
    bridge = Bridge()
    try:
        bridge.run_source(source, filename)
    except Exception as e:  # noqa: BLE001
        print(getattr(e, "remote_traceback", "") or "%s: %s" % (type(e).__name__, e), file=sys.stderr, end="")
        return 1
    finally:
        bridge.close()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

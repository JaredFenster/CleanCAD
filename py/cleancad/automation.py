"""Explicit sessions and event sources for in-process desktop integrations.

Call from a --python startup file or the CAD script thread. Integrations own their
transport, namespace and interpreter; CleanCAD owns document reservations and UI activity.
See docs/automation-interface.md. Most AI clients should use the MCP server instead.
"""

from contextlib import contextmanager
import json
import sys
import threading
import uuid

from . import _activity, _native

_source = None
_watching = False


def _script_thread():
    if threading.current_thread() is not threading.main_thread():
        raise RuntimeError("Automation must run on the CAD script thread")


def register_event_source(fd, callback):
    """Watch one readable descriptor, invoking callback on the CAD script thread.

    Register once, during --python startup. Keep the descriptor open until app exit;
    callback must drain its input. Use a socket on Windows. No polling thread is added.
    """
    global _source
    _script_thread()
    if _watching or _source is not None:
        raise RuntimeError("An event source must be registered once, during startup")
    if not isinstance(fd, int) or isinstance(fd, bool) or fd < 0:
        raise ValueError("fd must be a nonnegative descriptor")
    if not callable(callback):
        raise TypeError("callback must be callable")
    _source = fd, callback


def _waiting_fd():
    global _watching
    _watching = True
    return _source[0] if _source is not None else -1


def unregister_event_source():
    """Stop watching after the current callback; registration cannot be reused."""
    global _source
    _script_thread()
    _source = None


def _dispatch():
    _script_thread()
    if _source is not None:
        try:
            _source[1]()
        except BaseException:
            unregister_event_source()
            raise


class _Output:
    def __init__(self, stream, key):
        self.stream, self.key = stream, key

    def write(self, text):
        result = self.stream.write(text)
        _activity.output(self.key, text)
        return result

    def __getattr__(self, name):
        return getattr(self.stream, name)


class Session:
    """One integration's persistent native ownership and pinned document context.

    Wrap execution in entry(); keep the same instance between calls. Closing releases
    ownership and rolls back unfinished transactions without saving. Close explicitly
    on disconnect; sessions are never finalized from an arbitrary garbage-collector thread.
    """

    def __init__(self, name="External client"):
        _script_thread()
        self.id = "automation:" + uuid.uuid4().hex
        self.name = str(name)
        self._document = None
        self._closed = False
        self._active = False

    @contextmanager
    def scope(self):
        """Keep one native entry active across several pieces in the same callback.

        Nested scopes of this session reuse ownership; other sessions are refused.
        """
        _script_thread()
        if self._closed:
            raise RuntimeError("Session is closed")
        if self._active:
            yield self
            return
        if json.loads(_native.agent_session()) is not None:
            raise RuntimeError("Cannot nest automation entries inside an active agent entry")
        _native.agent_begin(self.id, self.name)
        self._active = True
        self._entries = {}
        try:
            if _native.app_available():
                _native.app_document_context(self._document, True)
            yield self
        finally:
            try:
                if _native.app_available():
                    self._document = _native.app_document_context(None, False)
                self.name = json.loads(_native.agent_session())["name"]
            finally:
                _native.agent_end()
                self._active = False
                for key, error in self._entries.items():
                    _activity.end(key, error)
                self._entries.clear()

    @contextmanager
    def entry(self, code=None, *, source=None, entry_id=None):
        """Execute with activity reporting inside this session's native scope.

        A shared entry_id groups pieces into one activity row. Exceptions propagate
        after restoring output and native state. Save, inspect and release before handoff.
        """
        with self.scope():
            key = _activity.begin(self.name + " [" + self.id[-6:] + "]", code, source, entry_id=entry_id)
            saved = sys.stdout, sys.stderr
            error = None
            try:
                sys.stdout, sys.stderr = _Output(saved[0], key), _Output(saved[1], key)
                yield self
            except BaseException as exc:
                error = _activity.error_text(exc)
                raise
            finally:
                sys.stdout, sys.stderr = saved
                self._entries[key] = error

    def close(self):
        """Disconnect on the script thread; never save implicitly."""
        _script_thread()
        if self._active or json.loads(_native.agent_session()) is not None:
            raise RuntimeError("Close sessions outside active agent entries")
        if not self._closed:
            _native.agent_disconnect(self.id)
            self._document = None
            self._closed = True

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

"""Best-effort activity reporting shared by bridge and explicit automation sessions."""

import json
import time
import traceback

from . import _native

_open = {}      # key -> time.perf_counter() at its start
_rows = {}      # client/entry ID -> (row key, source)
_serial = 0


def _post(**event):
    try:
        if _native.app_available():
            _native.app_activity(json.dumps(event))
    except Exception:  # noqa: BLE001  (never the entry's problem)
        pass


def _key_of(client, code, entry_id):
    global _serial
    title = getattr(code, "co_filename", "") or "<code>"
    if entry_id is not None:
        return "%s/id:%s" % (client, entry_id), title
    _serial += 1
    return "%s/serial:%d" % (client, _serial), title


def begin(client, code, source=None, *, entry_id=None):
    """A piece of an entry starts; returns its key (for output and end)."""
    global _serial
    base, title = _key_of(client, code, entry_id)
    row = _rows.get(base)
    if row is None or (source is not None and row[1] is not None and row[1] != source):
        _serial += 1
        row = _rows[base] = ("%s#%d" % (base, _serial), source)
        _open[row[0]] = time.perf_counter()
        _post(event="entry", key=row[0], client=client, title=title, source=source or "")
    return row[0]


def output(key, text):
    if text.strip():
        _post(event="output", key=key, text=text)


def end(key, error=None):
    """A piece is over. (The rest of its entry may follow: the row is kept to the last.)"""
    started = _open.get(key)
    if started is None:
        return
    ms = (time.perf_counter() - started) * 1000
    if error is not None:
        _post(event="end", key=key, ok=False, error=error, ms=ms)
    else:
        _post(event="end", key=key, ok=True, ms=ms)


def error_text(exc):
    return "".join(traceback.format_exception_only(type(exc), exc)).strip()

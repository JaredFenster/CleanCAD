"""Async client for CleanCAD's authenticated loopback bridge; no native imports."""

import asyncio
from collections import OrderedDict
from dataclasses import dataclass, field
import json
import os
from pathlib import Path
import secrets
import struct
import sys

HEADER = struct.Struct("<I")
MAX_FRAME = 32 * 1024 * 1024
MAX_OUTPUT = 65536  # characters per job (at most 256 KiB of UTF-8)
MAX_HISTORY = 32
MAX_HISTORY_BYTES = 32 * 1024 * 1024
MAX_SESSIONS = 16


def default_state_dir():
    if os.environ.get("CLEANCAD_STATE_DIR"):
        return Path(os.environ["CLEANCAD_STATE_DIR"])
    if sys.platform == "win32":
        return Path(os.environ.get("LOCALAPPDATA", str(Path.home()))) / "CleanCAD"
    return Path(os.environ.get("XDG_STATE_HOME", str(Path.home() / ".local/state"))) / "cleancad"


async def read_frame(reader):
    size, = HEADER.unpack(await reader.readexactly(4))
    if size > MAX_FRAME:
        raise ValueError("CleanCAD response is too large; return a smaller summary")
    result = json.loads(await reader.readexactly(size))
    if not isinstance(result, dict):
        raise ValueError("Invalid CleanCAD response")
    return result


async def write_frame(writer, message):
    data = json.dumps(message, ensure_ascii=True, allow_nan=False).encode("utf-8")
    writer.write(HEADER.pack(len(data)) + data)
    await writer.drain()


@dataclass
class Job:
    id: str = field(default_factory=lambda: secrets.token_hex(12))
    done: asyncio.Event = field(default_factory=asyncio.Event)
    output: str = ""
    stderr: str = ""
    output_truncated: bool = False
    cancel_requested: bool = False
    reply: dict | None = None
    image: bool = False
    retained_bytes: int = 0

    def append(self, stream, text):
        remaining = MAX_OUTPUT - len(self.output) - len(self.stderr)
        self.output_truncated |= len(text) > remaining
        setattr(self, stream, getattr(self, stream) + text[:remaining])

    def state(self):
        state = {"job": self.id, "status": "queued_or_running", "stdout": self.output,
                 "stderr": self.stderr, "output_truncated": self.output_truncated,
                 "cancel_requested": self.cancel_requested}
        if self.reply is not None:
            if "error" in self.reply:
                state.update(status="cancelled" if self.reply["error"]["type"] == "KeyboardInterrupt" else "failed",
                             error=self.reply["error"])
            else:
                state.update(status="completed", result=self.reply.get("result"))
        return state


class Session:
    def __init__(self, reader, writer, hello):
        self.reader, self.writer, self.hello = reader, writer, hello
        self.id = secrets.token_hex(16)
        self.jobs = OrderedDict()
        self.active = None
        self.disconnected = False
        self.reader_task = asyncio.create_task(self._read())

    async def _read(self):
        try:
            while True:
                message = await read_frame(self.reader)
                job = self.jobs.get(message.get("id"))
                if job is None:
                    raise ValueError("Unexpected CleanCAD response id")
                if "out" in message:
                    job.append("output", message["out"])
                if "err" in message:
                    job.append("stderr", message["err"])
                if "ok" in message or "error" in message:
                    job.reply = message
                    job.retained_bytes = len(json.dumps(message).encode("utf-8")) + 4 * (len(job.output) + len(job.stderr))
                    self._prune()
                    job.done.set()
                    self.active = None
        except (Exception, asyncio.CancelledError):
            self.disconnected = True
            self.writer.close()
            if self.active is not None:
                self.active.reply = {"error": {"type": "ConnectionError", "message":
                    "CleanCAD disconnected. The last entry may have made edits; inspect before retrying.", "traceback": ""}}
                self.active.done.set()
                self.active = None

    def _prune(self):
        retained = sum(job.retained_bytes for job in self.jobs.values())
        while len(self.jobs) > 1 and (len(self.jobs) > MAX_HISTORY or retained > MAX_HISTORY_BYTES):
            _, old = self.jobs.popitem(last=False)
            retained -= old.retained_bytes

    def status(self):
        return {"session": self.id, "agent": self.hello["agent"], "native_session": self.hello["session"],
                "pid": self.hello["pid"], "connected": not self.disconnected,
                "active_job": self.active.id if self.active else None,
                "retained_jobs": list(self.jobs)}

    async def start(self, source, expression=None, *, image=False):
        if self.disconnected:
            raise ValueError("Session disconnected; open a new session and inspect before retrying edits")
        if self.active is not None:
            raise ValueError(f"Session is busy with job {self.active.id}; poll or cancel it first")
        if len(source.encode("utf-8")) > 1024 * 1024:
            raise ValueError("Python source must be at most 1 MiB")
        if expression and len(expression.encode("utf-8")) > 65536:
            raise ValueError("Result expression must be at most 64 KiB")
        job = Job(image=image)
        self.jobs[job.id] = self.active = job
        self._prune()
        try:
            await write_frame(self.writer, {"op": "run_source", "id": job.id, "source": source, "result": expression})
        except (Exception, asyncio.CancelledError):
            # A partial write is ambiguous. Never retry a modeling entry automatically.
            await self.close()
            raise
        return job

    def job(self, job_id):
        if job_id not in self.jobs:
            raise ValueError("Unknown or expired job (history is limited to 32 jobs / 32 MiB per session)")
        return self.jobs[job_id]

    async def cancel(self, job_id):
        job = self.job(job_id)
        if not job.done.is_set():
            await write_frame(self.writer, {"op": "interrupt", "id": job.id})
            job.cancel_requested = True
        return job

    async def close(self):
        self.disconnected = True
        self.writer.close()
        self.reader_task.cancel()
        await asyncio.gather(self.reader_task, return_exceptions=True)
        try:
            await asyncio.wait_for(self.writer.wait_closed(), 1)
        except (OSError, asyncio.TimeoutError):
            pass


async def wait_job(job, seconds):
    if not 0 <= seconds <= 30:
        raise ValueError("wait_seconds must be between 0 and 30")
    if seconds and not job.done.is_set():
        try:
            await asyncio.wait_for(job.done.wait(), seconds)
        except asyncio.TimeoutError:
            pass
    return job


class Sessions:
    def __init__(self, state_dir=None):
        self.state_dir = Path(state_dir) if state_dir else default_state_dir()
        self.sessions = {}
        self.opening = 0

    async def open(self, name):
        if not name or len(name.encode("utf-8")) > 120 or any(ord(c) < 32 for c in name):
            raise ValueError("Agent name must be 1–120 UTF-8 bytes without control characters")
        if len(self.sessions) + self.opening >= MAX_SESSIONS:
            raise ValueError("Close an unused session first (maximum 16)")
        self.opening += 1
        writer = None
        try:
            try:
                info = json.loads((self.state_dir / "bridge.json").read_text(encoding="utf-8"))
            except (OSError, ValueError):
                raise ValueError("Start CleanCAD first, or select its state directory with --state-dir") from None
            async with asyncio.timeout(5):
                reader, writer = await asyncio.open_connection("127.0.0.1", int(info["port"]))
                await write_frame(writer, {"op": "hello", "token": info["token"], "name": name})
                hello = await read_frame(reader)
            if hello.get("op") != "hello" or hello.get("app") != "CleanCAD" or hello.get("pid") != info.get("pid"):
                raise ValueError("CleanCAD handshake failed; restart the app or check --state-dir")
            if not {"run_source", "json_result", "cancel_queued"}.issubset(hello.get("capabilities", [])):
                raise ValueError("This CleanCAD app is too old for MCP; update it and restart")
            session = Session(reader, writer, hello)
            self.sessions[session.id] = session
            return session.status()
        except (OSError, asyncio.TimeoutError):
            if writer is not None:
                writer.close()
            raise ValueError("Cannot connect to CleanCAD; start the app and check --state-dir") from None
        except BaseException:
            if writer is not None:
                writer.close()
            raise
        finally:
            self.opening -= 1

    def get(self, session_id):
        if session_id not in self.sessions:
            raise ValueError("Unknown session; call open_session first")
        return self.sessions[session_id]

    async def close(self, session_id):
        session = self.get(session_id)
        # Make the session unavailable before yielding, so no new job can race shutdown.
        del self.sessions[session_id]
        await session.close()

    async def close_all(self):
        await asyncio.gather(*(self.close(s) for s in list(self.sessions)))

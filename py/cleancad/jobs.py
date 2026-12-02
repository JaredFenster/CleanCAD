"""Long calls as jobs (cc.job): run on a thread of their own inside the app, so the REPL or the bridge goes on with the next
entry (prepare the next change, take screenshots, write the README) while a clash check or a rebuild runs, and the result is
picked up later.

    j = cc.job(d.interference, name="clash")       # or cc.job(lambda: ..., name=...): a callable and its arguments
    j                                               # <Job 1 clash running 12.4 s: Interference 40 / 250>
    j.done; j.status                                # "running" | "done" | "failed" | "cancelled"
    j.progress                                      # {"seconds", "step", "done", "total", "board": cc.progress()'s cards}
    j.result(timeout=None)                          # waits; its exception raised here if it failed
    j.wait(5)                                       # True once it's over
    j.log                                           # what it printed (it doesn't print into later entries)
    j.cancel()                                      # stops it where it next runs Python (a native call finishes first)
    cc.jobs()                                       # this session's jobs; cc.jobs("clash"): the latest of that name
    cc.report("pass 2", done=3, total=10)           # inside a job: its progress (else a no-op)

A job is not an entry: the window isn't held busy for it (the user's input isn't dropped), and its calls into a shown design
are carried to the window's thread one at a time as any entry's are. Long native work lets the GIL go, so entries run
alongside it; pure Python in a job shares the interpreter with them.
"""
import ctypes
import itertools
import sys
import threading
import time
import traceback


_jobs = []
_ids = itertools.count(1)
_local = threading.local()


class JobCancelled(BaseException):
    """Raised in a job's thread by Job.cancel()."""


class _Router:
    """sys.stdout / stderr: a job thread's writes go to its log, everyone else's where they went before."""

    def __init__(self, inner):
        self._inner = inner

    def write(self, s):
        job = getattr(_local, "job", None)
        if job is not None:
            job.log.append(s)
            return len(s)
        return self._inner.write(s)

    def flush(self):
        if getattr(_local, "job", None) is None and hasattr(self._inner, "flush"):
            self._inner.flush()

    def __getattr__(self, k):
        return getattr(self._inner, k)


def _route():
    for name in ("stdout", "stderr"):
        cur = getattr(sys, name)
        if cur is not None and not isinstance(cur, _Router):
            setattr(sys, name, _Router(cur))


class Job:
    def __init__(self, fn, args, kwargs, name):
        self.id = next(_ids)
        self.name = name or getattr(fn, "__name__", None) or "job"
        self.status = "running"
        self.error = None          # the exception, if it failed
        self.traceback = None      # its text
        self.log = []
        self.started = time.time()
        self.ended = None
        self._result = None
        self._report = {}
        self._done = threading.Event()
        self._thread = threading.Thread(target=self._run, args=(fn, args, kwargs), name="cc-job-%d" % self.id, daemon=True)

    def _run(self, fn, args, kwargs):
        _local.job = self
        try:
            self._result = fn(*args, **kwargs)
            self.status = "done"
        except JobCancelled:
            self.status = "cancelled"
        except BaseException as e:   # (KeyboardInterrupt too: it's the job's, said in its status)
            self.error = e
            self.traceback = traceback.format_exc()
            self.status = "cancelled" if isinstance(e, KeyboardInterrupt) else "failed"
        finally:
            _local.job = None
            self.ended = time.time()
            self._done.set()

    @property
    def done(self):
        return self._done.is_set()

    @property
    def seconds(self):
        return round((self.ended or time.time()) - self.started, 3)

    @property
    def progress(self):
        """How far it's got: its own cc.report(...) (step, done, total), how long, and the progress board's cards (what's
        computing in the app now: a rebuild's feature n of m, ...)."""
        p = {"seconds": self.seconds, "status": self.status, "step": self._report.get("step"),
             "done": self._report.get("done"), "total": self._report.get("total")}
        try:
            from . import progress as board
            p["board"] = board()
        except Exception:
            p["board"] = []
        return p

    def wait(self, timeout=None):
        """Waits until it's over (or timeout seconds); True if it is. The GIL is let go meanwhile."""
        return self._done.wait(timeout)

    def result(self, timeout=None):
        """Its return value, waiting for it (timeout: TimeoutError if it isn't over by then); its exception if it failed."""
        if not self._done.wait(timeout):
            raise TimeoutError("job %d (%s) still running after %s s" % (self.id, self.name, timeout))
        if self.status == "cancelled":
            raise JobCancelled("job %d (%s) was cancelled" % (self.id, self.name))
        if self.error is not None:
            raise self.error
        return self._result

    def cancel(self):
        """Stops it: JobCancelled is raised in its thread where it next runs Python (a native call in progress finishes first;
        cc.stop(task) stops a rebuild's step on the board). Returns False if it was already over."""
        if self.done:
            return False
        ctypes.pythonapi.PyThreadState_SetAsyncExc(ctypes.c_ulong(self._thread.ident), ctypes.py_object(JobCancelled))
        return True

    def __repr__(self):
        r = "<Job %d %s %s %.1f s" % (self.id, self.name, self.status, self.seconds)
        if self.status == "running":
            step = self._report.get("step")
            if step:
                r += ": %s" % step
                if self._report.get("total"):
                    r += " %s / %s" % (self._report.get("done"), self._report.get("total"))
        elif self.status == "failed":
            r += ": %s" % (self.error,)
        return r + ">"


def job(fn, *args, name=None, **kwargs):
    """Runs fn(*args, **kwargs) on a thread of its own inside the app and returns at once with its Job (see the module's doc)."""
    if not callable(fn):
        raise TypeError("cc.job takes a callable (a function, a bound method, a lambda) and its arguments")
    _route()
    j = Job(fn, args, kwargs, name)
    _jobs.append(j)
    j._thread.start()
    return j


def jobs(name=None):
    """This session's jobs, oldest first; with a name, the latest job of that name (None if none)."""
    if name is None:
        return list(_jobs)
    found = [j for j in _jobs if j.name == name]
    return found[-1] if found else None


def report(step=None, done=None, total=None):
    """Inside a job: what it's doing now (Job.progress, its repr). Outside one, nothing."""
    j = getattr(_local, "job", None)
    if j is not None:
        j._report = {"step": step, "done": done, "total": total}


def current():
    """The job this thread runs, or None."""
    return getattr(_local, "job", None)



"""Design-wide regeneration batching. Ops still bind references, journal and validate normally."""
import time

from .design import FeatureFailed, FeatureSummary, OpError, _strict_mode, _summary


def stats_difference(before, after):
    """Difference of build_stats snapshots, with the expensive features first."""
    out = {k: v - before.get(k, 0) for k, v in after.items() if k != "features"}
    features = []
    for fid, row in after.get("features", {}).items():
        old = before.get("features", {}).get(fid, {})
        builds, ms = row["builds"] - old.get("builds", 0), row["ms"] - old.get("ms", 0)
        if builds:
            features.append(dict(id=fid, name=row["name"], type=row["type"], builds=builds, ms=ms))
    out["slow_features"] = sorted(features, key=lambda f: f["ms"], reverse=True)[:10]
    return out


class DesignBatch:
    def __init__(self, design, label, strict):
        self.design, self.label, self.strict = design, label, strict
        self.ops = 0
        self._pending, self._touched = [], set()
        self._parent = None
        self._failed = False
        self._entered = False
        self._report = None
        self.changes = None

    def __enter__(self):
        if self._entered:
            raise OpError("a batch context can only be entered once")
        self._entered = True
        d = self.design
        parent = d.__dict__.get("_batch")
        if parent is not None:
            if self.strict is not None and _strict_mode(self.strict) != parent.strict:
                raise ValueError("a nested batch uses the outer batch's strict policy")
            self._parent = parent
            return parent
        self.strict = d.strict if self.strict is None else _strict_mode(self.strict)
        d._doc.begin(self.label)
        try:
            self._before = d._state()
            self._stats = d.build_stats()
            self._start = time.perf_counter()
            d._doc.hold_regen()
            d.__dict__["_batch"] = self
        except BaseException:
            if d._doc.in_transaction:
                d._doc.abort()
            raise
        return self

    def feature(self, result):
        fid = result["id"]
        name = result.get("name") or self.design._feature(fid, data=False)["name"]
        summary = FeatureSummary(name, id=fid, params=dict(result.get("params") or {}), pending=True, _resolve=self.flush)
        self._pending.append(summary)
        self._touched.add(fid)
        return summary

    def flush(self):
        """Build now, resolve pending summaries and validate strict mode; further edits are still batched."""
        if self._failed:
            raise OpError("this batch was aborted; leave the batch before making more changes")
        if self.design.__dict__.get("_batch") is not self:
            raise OpError("this batch is no longer active")
        after = self.design._state()
        self._resolve(after)
        problems = [r for r in after.timeline.values() if r["status"] in ("error", "warning")]
        status = "error" if any(r["status"] == "error" for r in problems) else "warning" if problems else "ok"
        messages = [r["name"] + ": " + m for r in problems for m in r.get("messages", [])]
        self.changes = _summary(self.label, "", {"type": "batch", "status": status, "messages": messages}, self._before, after)
        bad = ("error", "warning") if self.strict == "warnings" else ("error",)
        if self.strict:
            for fid, row in after.timeline.items():
                was = self._before.timeline.get(fid)
                if row["status"] in bad and (fid in self._touched or was is None or
                        (was["status"], was.get("messages")) != (row["status"], row.get("messages"))):
                    self._failed = True
                    raise FeatureFailed("%s (%s) failed in batch %r: %s. The batch will be rolled back." %
                                        (row["name"], row["type"], self.label, "; ".join(row.get("messages", []))),
                                        feature=row["name"], type=row["type"], status=row["status"],
                                        messages=row.get("messages", []), taken_back="")

    def _resolve(self, after, aborted=False):
        for summary in self._pending:
            row = after.timeline.get(summary.id)
            fields = _summary(str(summary), summary.id, row, None, after, summary.params).__dict__
            if aborted:
                fields.update(status="aborted", messages=["The batch was rolled back."])
            summary.__dict__.update(fields, pending=False)
            summary.__dict__.pop("_resolve", None)
        self._pending.clear()

    @property
    def report(self):
        if self._parent is not None:
            return self._parent.report
        if self._report is not None:
            return self._report
        if not self._entered:
            raise OpError("the batch has not started")
        return dict(stats_difference(self._stats, self.design.build_stats()),
                    seconds=time.perf_counter() - self._start, ops=self.ops, aborted=self._failed)

    def __exit__(self, typ, error, tb):
        if self._parent is not None:
            if typ is not None:
                self._parent._failed = True
            return False
        d = self.design
        try:
            if typ is not None:
                self._failed = True
            if self._failed and typ is None:
                raise OpError("the batch was aborted by an earlier error")
            if typ is None:
                self.flush()
                d._doc.commit()
            elif d._doc.in_transaction:
                d._doc.abort()
        except BaseException as failure:
            self._failed = True
            if d._doc.in_transaction:
                d._doc.abort()
            if isinstance(failure, FeatureFailed):
                failure.taken_back = "batch undone"
            raise
        finally:
            if self._failed:
                self._resolve(self._before, aborted=True)
            self._report = self.report
            d.__dict__.pop("_batch", None)
            d._doc.release_regen()
        return False

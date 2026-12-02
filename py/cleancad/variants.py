"""Many versions of a design at once, and searching among them (cc.variants, cc.optimize, cc.grid). Each is a fork of the document: the
design you have is never touched unless you say apply=True. Forks share one cache, so what a change doesn't reach isn't built twice, and
they build on their own threads (Python's lock is let go while they do).

    results = cc.variants(d, cc.grid(w=[40, 50, 60], t=[3, 5]), measure=lambda v: v.bodies[0]["volume"])
    best = cc.optimize(d, lambda v: v.bodies[0]["volume"], {"t": (2, 10)}, constraints=[lambda v: 3000 - v.bodies[0]["area"]])
"""
import itertools
import math
import os
import time
from concurrent.futures import ThreadPoolExecutor

from .design import Design


def _worker_count(threads):
    return max(1, threads if threads else min(os.cpu_count() or 1, 16))


def _param_units(design):
    return {p["name"]: p.get("unit", "length") for p in design._definition().get("parameters", [])}


def _text(value, unit):
    """A value as an expression, in the parameter's own unit. Numbers are mm or degrees; a string goes as it is."""
    if isinstance(value, str):
        return value
    if unit == "angle":
        return "%.12g deg" % value
    if unit == "length":
        return "%.12g mm" % value
    return "%.12g" % value


def fork(design, name=None):
    """A separate copy of the design, in no window, sharing its cache. It starts with the design's own timeline and an empty undo history."""
    return Design(_doc=design._doc.fork(name or ""), show=False)


def grid(**axes):
    """Every combination: grid(w=[40, 50], t=[3, 5]) is four dicts of parameter values."""
    names = list(axes)
    return [dict(zip(names, values)) for values in itertools.product(*(axes[n] for n in names))]


def _evaluate(design, values, measure, units, keep):
    t0 = time.perf_counter()
    out = {"params": dict(values), "ok": False, "errors": {}, "bodies": [], "value": None, "error": None}
    v = None
    try:
        v = fork(design)
        known = set(units)
        unknown = [n for n in values if n not in known]
        if unknown:
            raise KeyError("no parameter %s" % ", ".join(unknown))
        if values:
            v.set(**{n: _text(x, units[n]) for n, x in values.items()})
        out["errors"] = v.errors
        out["bodies"] = [{k: b.get(k) for k in ("id", "name", "volume", "area", "bbox")} for b in v.bodies]
        out["ok"] = not any(True for messages in out["errors"].values() if messages) if out["errors"] else True
        if measure is not None and out["ok"]:
            out["value"] = measure(v)
        if keep:
            out["design"] = v
    except Exception as e:      # one variant that can't be built says so; it doesn't stop the others
        out["error"] = "%s: %s" % (type(e).__name__, e)
        out["ok"] = False
    out["seconds"] = time.perf_counter() - t0
    return out


def variants(design, values, measure=None, threads=None, keep=False):
    """Builds each set of parameter values ({name: number or expression}) on a fork, at once. Returns, in order, [{"params", "ok", "errors",
    "bodies", "value": measure(fork) if given, "error", "seconds", "design" if keep}]. A number is mm or degrees, as the parameter is."""
    units = _param_units(design)
    design.bodies   # what they share is built first, once
    values = list(values)
    if not values:
        return []
    with ThreadPoolExecutor(max_workers=_worker_count(threads)) as pool:
        return list(pool.map(lambda v: _evaluate(design, v, measure, units, keep), values))


def optimize(design, objective, variables, constraints=(), maximize=False, max_evals=120, tol=1e-3, start=None, threads=None, apply=False):
    """Searches for the parameters that make objective(fork) smallest (largest, with maximize=True), by Nelder-Mead inside the bounds.
    variables: {name: (lo, hi)} in mm or degrees, as the parameter is. constraints: functions of a fork, each >= 0 when satisfied. A
    variant that won't build, or breaks a constraint, counts as worse than any that doesn't. Returns {"params", "value", "ok", "evals",
    "seconds", "history": [(value, params)]}, and with apply=True sets the design to the best (one undo step)."""
    t0 = time.perf_counter()
    names = list(variables)
    if not names:
        raise ValueError("no variables to search over")
    lo = [float(variables[n][0]) for n in names]
    hi = [float(variables[n][1]) for n in names]
    for n, a, b in zip(names, lo, hi):
        if not a < b:
            raise ValueError("%s: the lower bound must be below the upper" % n)
    units = _param_units(design)
    for n in names:
        if n not in units:
            raise KeyError("no parameter %r" % n)
    sign = -1.0 if maximize else 1.0
    history = []
    evals = [0]

    def measure(v):
        value = sign * float(objective(v))
        worst = 0.0
        for c in constraints:
            worst = min(worst, float(c(v)))
        return value, worst

    def score(result):
        # (feasible first, then best): compared as a tuple, so no penalty weight needs choosing.
        if not result["ok"] or result["value"] is None or not math.isfinite(result["value"][0]):
            return (2.0, math.inf)
        value, worst = result["value"]
        return (1.0, -worst) if worst < 0 else (0.0, value)

    def run(points):
        batch = variants(design, [dict(zip(names, p)) for p in points], measure=measure, threads=threads)
        evals[0] += len(points)
        scored = [score(r) for r in batch]
        for s, r in zip(scored, batch):
            if s[0] == 0.0:
                history.append((sign * s[1], dict(r["params"])))
        return scored

    def clamp(p):
        return [min(max(x, a), b) for x, a, b in zip(p, lo, hi)]

    span = [b - a for a, b in zip(lo, hi)]
    if start:
        x0 = clamp([float(start[n]) for n in names])
    else:
        params = design.params
        x0 = []
        for n, a, b in zip(names, lo, hi):
            now = params[n]
            if units[n] == "angle":
                now = math.degrees(now)
            x0.append(min(max(now, a), b))
    # The first simplex: the start, and a step along each variable, away from the nearer bound.
    simplex = [x0]
    for i in range(len(names)):
        p = list(x0)
        step = span[i] * 0.25
        p[i] = p[i] + step if p[i] + step <= hi[i] else p[i] - step
        simplex.append(p)
    scores = run(simplex)
    while evals[0] < max_evals:
        order = sorted(range(len(simplex)), key=lambda k: scores[k])
        simplex = [simplex[k] for k in order]
        scores = [scores[k] for k in order]
        spread = max(abs(simplex[k][i] - simplex[0][i]) / span[i] for k in range(1, len(simplex)) for i in range(len(names)))
        if spread < tol:
            break
        centroid = [sum(p[i] for p in simplex[:-1]) / (len(simplex) - 1) for i in range(len(names))]
        worst = simplex[-1]
        reflected = clamp([c + (c - w) for c, w in zip(centroid, worst)])
        fr = run([reflected])[0]
        if fr < scores[0]:
            expanded = clamp([c + 2 * (c - w) for c, w in zip(centroid, worst)])
            fe = run([expanded])[0]
            simplex[-1], scores[-1] = (expanded, fe) if fe < fr else (reflected, fr)
        elif fr < scores[-2]:
            simplex[-1], scores[-1] = reflected, fr
        else:
            contracted = clamp([c + 0.5 * ((r if fr < scores[-1] else w) - c) for c, r, w in zip(centroid, reflected, worst)])
            fc = run([contracted])[0]
            if fc < min(fr, scores[-1]):
                simplex[-1], scores[-1] = contracted, fc
            else:
                # Shrink towards the best: these can go together.
                shrunk = [clamp([b + 0.5 * (x - b) for b, x in zip(simplex[0], p)]) for p in simplex[1:]]
                simplex[1:] = shrunk
                scores[1:] = run(shrunk)
    best = min(range(len(simplex)), key=lambda k: scores[k])
    feasible = scores[best][0] == 0.0
    params = dict(zip(names, simplex[best]))
    out = {"params": params, "value": sign * scores[best][1] if feasible else None, "ok": feasible, "evals": evals[0],
           "seconds": time.perf_counter() - t0, "history": history}
    if apply and feasible:
        design.set(**{n: _text(x, units[n]) for n, x in params.items()})
    return out

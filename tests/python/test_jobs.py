"""cc.job: long calls on a thread of their own, polled later; cc.view.render_many: several pictures from one gathering."""

import os
import tempfile
import time

import pytest

import cleancad as cc


def model(name, n=6):
    d = cc.Design(name, show=False)
    for k in range(n):
        s = d.sketch("s%d" % k, "XY")
        s.circle((k * 12, 0), r=5)
        d.extrude("E%d" % k, s, "8 mm", op="new")
    d.bodies
    return d


def test_a_job_runs_while_the_caller_goes_on_and_its_result_comes_later():
    d = model("job interference")
    j = cc.job(d.interference, name="clash")
    assert j in cc.jobs() and cc.jobs("clash") is j
    # The caller isn't held: it can do other work (a native call lets the GIL go).
    other = model("job other", 2)
    assert len(other.bodies) == 2
    assert j.result(timeout=120) == [] and j.status == "done" and j.done
    assert j.seconds >= 0 and "done" in repr(j)


def test_its_progress_and_what_it_printed():
    def work():
        for i in range(5):
            cc.report("step", done=i, total=5)
            print("pass", i)
            time.sleep(0.05)
        return 42

    j = cc.job(work, name="steps")
    time.sleep(0.12)
    p = j.progress
    assert p["status"] == "running" and p["step"] == "step" and p["total"] == 5 and "board" in p
    assert "steps running" in repr(j)
    assert j.result(timeout=10) == 42
    assert "".join(j.log).count("pass") == 5        # (its prints kept with it, not in the caller's output)
    cc.report("outside a job")                       # (a no-op)


def test_a_failure_is_raised_where_the_result_is_asked_for():
    def bad():
        raise ValueError("no such body")

    j = cc.job(bad, name="bad")
    assert j.wait(10)
    assert j.status == "failed" and "no such body" in j.traceback and "failed" in repr(j)
    with pytest.raises(ValueError, match="no such body"):
        j.result()


def test_cancel_and_timeout():
    def spin():
        while True:
            time.sleep(0.01)

    j = cc.job(spin, name="spin")
    with pytest.raises(TimeoutError):
        j.result(timeout=0.1)
    assert j.cancel()
    assert j.wait(5) and j.status == "cancelled"
    with pytest.raises(cc.JobCancelled):
        j.result()
    assert not j.cancel()                            # (already over)
    with pytest.raises(TypeError):
        cc.job("d.interference()")


def test_render_many_draws_every_view_from_one_gathering():
    d = model("render many", 3)
    folder = tempfile.mkdtemp()
    t0 = time.time()
    paths = cc.view.render_many(d, ["iso", "top", (30, 10), {"view": "front", "size": (300, 200)}], folder=folder, size=(400, 300))
    many = time.time() - t0
    assert [os.path.basename(p) for p in paths] == ["iso.png", "top.png", "yaw30_pitch10.png", "front.png"]
    sizes = [os.path.getsize(p) for p in paths]
    assert all(s > 1000 for s in sizes)
    pngs = cc.view.render_many(d, ["iso", "top"], size=(200, 150))
    assert len(pngs) == 2 and all(p[:4] == b"\x89PNG" for p in pngs) and pngs[0] != pngs[1]
    # The same as one render each.
    one = cc.view.render(d, None, view="top", size=(200, 150))
    assert one == pngs[1]
    with pytest.raises(ValueError):
        cc.view.render_many(d, ["sideways"])
    print("render_many 4 views: %.2f s" % many)

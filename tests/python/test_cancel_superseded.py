# A rebuild nobody waits for any more stops part-way through the boolean it's in (cc/kernel/Faults.h CancelScope: OCCT's
# progress user-break), and nothing of the feature it was on is kept: the next rebuild builds it properly.
import time

import cleancad as cc


def heavy(d, n):
    # Many small cylinders cut from a plate in one feature: a boolean of some seconds.
    s = d.sketch("holes", "XY")
    for i in range(n):
        for j in range(n):
            s.circle((2 + i * 4, 2 + j * 4), r=1.2)
    return s


def test_a_superseded_rebuild_stops_mid_boolean_and_caches_nothing_of_it():
    d = cc.Design("cancel", show=False)
    d.param("t", "5 mm")
    b = d.sketch("b", "XY")
    b.rect((0, 0), (200, 200))
    d.extrude("Plate", b, "t")
    s = heavy(d, 22)
    t0 = time.perf_counter()
    d.extrude("Cut", s, 20, op="cut", profiles="all")
    full = time.perf_counter() - t0
    assert not d.errors, d.errors
    v0 = d.bodies[0]["volume"]
    # Change the plate, and at once change it again: the first rebuild is superseded while it's in the cut.
    import json
    d._doc.apply("param.set", json.dumps({"name": "t", "expression": "6 mm"}))
    time.sleep(min(0.3, full / 4))
    t1 = time.perf_counter()
    d._doc.apply("param.set", json.dumps({"name": "t", "expression": "7 mm"}))
    d.info()
    second = time.perf_counter() - t1
    assert not d.errors, d.errors
    # Each rebuild does the cut once: the superseded one gave up rather than finishing it first.
    print("full cut %.2f s, superseded then rebuilt %.2f s" % (full, second))
    assert second < full * 1.6 + 0.5, (full, second)
    v = d.bodies[0]["volume"]
    assert abs(v - v0 * 7 / 5) / v < 1e-6, (v0, v)

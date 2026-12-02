# The progress board's Stop (cc.stop): the step a rebuild is on is stopped part-way (OCCT's progress user-break), that feature
# is left out with an error saying so, the rest of the rebuild goes on, and changing the feature tries it afresh.
import json
import threading
import time

import cleancad as cc


def test_stop_the_step_a_rebuild_is_on():
    d = cc.Design("stopme", show=False)
    d.param("n", "1.2 mm")
    b = d.sketch("b", "XY")
    b.rect((0, 0), (200, 200))
    d.extrude("Plate", b, 5)
    s = d.sketch("holes", "XY")
    for i in range(24):
        for j in range(24):
            s.circle((2 + i * 4, 2 + j * 4), r="n")
    t0 = time.perf_counter()
    d.extrude("Cut", s, 20, op="cut", profiles="all")
    full = time.perf_counter() - t0
    assert not d.errors, d.errors
    d.sketch("after", "XZ").line((0, 0), (10, 0))   # (a feature after it: built all the same)
    stopped = []

    def stopper():
        for _ in range(200):
            for t in cc.progress():
                if t["stoppable"] and t["step"] == "Cut" and t["step_seconds"] > 0.3:
                    stopped.append(cc.stop(t["id"]))
                    return
            time.sleep(0.05)

    th = threading.Thread(target=stopper)
    th.start()
    t1 = time.perf_counter()
    d._doc.apply("param.set", json.dumps({"name": "n", "expression": "1.3 mm"}))
    d.info()
    took = time.perf_counter() - t1
    th.join()
    print("full cut %.2f s, stopped rebuild %.2f s" % (full, took))
    assert stopped == [True]
    assert "Cut" in d.errors and "stopped by hand" in d.errors["Cut"][0], d.errors
    assert took < full * 0.8 + 0.5, (full, took)
    assert [r[2] for r in d.timeline() if r[0] == "after"] == ["ok"]
    # Changed, it's tried afresh.
    d.edit("Cut", distance=21)
    assert not d.errors, d.errors

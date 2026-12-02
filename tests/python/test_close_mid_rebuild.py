# A design let go while it's rebuilding doesn't wait for the rebuild: Project's reference refresh opens each referenced file
# only to read it, and closing one mid-rebuild (minutes of a big part) held the app's main thread for as long. Its worker
# stops at its next feature on its own (Regenerator's Shared state, ~Regenerator).
import os
import time

import cleancad as cc
from cleancad import _native


def test_a_design_dropped_mid_rebuild_goes_at_once(tmp_path):
    d = cc.Design("slow", show=False)
    for k in range(6):
        s = d.sketch("s%d" % k, "XY")
        s.rect((k * 30, 0), (k * 30 + 20, 20))
        d.extrude("E%d" % k, s, 5)
    path = str(tmp_path / "slow.ccd")
    d.save(path)
    os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = "1500"
    try:
        doc = _native.Document.open(path)   # its rebuild starts (12 features, 1.5 s each)
        time.sleep(0.5)
        t0 = time.perf_counter()
        del doc
        gone = time.perf_counter() - t0
    finally:
        os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = "0"
    assert gone < 0.5, gone
    # Others go on as ever.
    e = cc.open(path, show=False)
    assert len(e.bodies) == 6

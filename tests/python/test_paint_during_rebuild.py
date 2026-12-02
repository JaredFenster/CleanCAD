# Painting while a rebuild runs (Document::shownState): an appearance, a material or a selection set binds its faces against

# rebuild") painting a face just after an edit.
import json
import os
import time

import cleancad as cc


def test_a_face_painted_during_a_rebuild_does_not_wait_for_it():
    d = cc.Design("paint during rebuild", show=False)
    d.param("w", "40 mm")
    s = d.sketch("s", "XY")
    s.rect_center((0, 0), "w", 30)
    d.extrude("E", s, 10)
    top = d.faces().normal("+Z").first
    body = d.bodies[0]["id"]
    face = cc.design._ref1(top)
    os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = "2500"
    try:
        d._doc.apply("param.set", json.dumps({"name": "w", "expression": "60 mm"}))   # (the rebuild starts, slow)
        # As the window's Appearance tool does it: the op, at once (a script's d.appearance waits for the rebuild first, on
        # the script thread, which is where waiting belongs).
        t = time.time()
        d._doc.apply("appearance.set", json.dumps({"faces": [face], "color": "#a3262a"}))
        d._doc.apply("appearance.set", json.dumps({"bodies": [body], "color": "#c9a44c"}))
        took = time.time() - t
        t = time.time()
        b = d.bodies[0]   # (the rebuild: still slow, so the paint did come while it ran)
        rebuilt = time.time() - t
    finally:
        os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = ""
    assert took < 1.5 and rebuilt > 1.5, (took, rebuilt)
    # Once built, the paint is on the face as it is now (it followed it through the change), the body coloured.
    assert abs(b["bbox"][1][0] - b["bbox"][0][0] - 60) < 1e-6, b["bbox"]
    assert b["color"] == "#c9a44c", b
    looks = json.loads(d._doc.definition_json())["faceAppearance"]
    assert len(looks) == 1 and looks[0]["color"] == "#a3262a", looks
    landed = d.resolve(looks[0]["face"])
    top_now = d.faces().normal("+Z").first
    assert landed["kind"] == "face" and landed["topo"] == [cc.design._ref1(top_now)["topo"]], (landed, top_now)

"""A many-hole face keeps its outlines when its edge draws are combined, including hover and occlusion."""
import json
import os
from pathlib import Path
import runpy
import tempfile
import traceback

import cleancad as cc

capture = runpy.run_path(str(Path(__file__).with_name("view_pixels.py")))["capture_model_pixels"]
checks, rows = {}, {}
shots = Path(os.environ.get("CLEANCAD_SHOTS", tempfile.gettempdir()))


def pixel_difference(a, b):
    assert a[:3] == b[:3]
    stride = a[2] // 8
    aa, bb = a[3], b[3]
    changed, maximum = 0, 0
    for i in range(0, len(aa), stride):
        difference = max(abs(aa[i + k] - bb[i + k]) for k in range(3))
        changed += difference > 0
        maximum = max(maximum, difference)
    return {"pixels": changed, "max_channel_difference": maximum}


def compare(name, setup, reduced=True):
    images, stats, control = {}, {}, None
    cc.app.view("home")
    cc.app.fit()
    for mode in ("separate", "combined"):
        if mode == "separate":
            os.environ["CLEANCAD_TEST_SEPARATE_FACE_EDGES"] = "1"
        else:
            os.environ.pop("CLEANCAD_TEST_SEPARATE_FACE_EDGES", None)
        setup()
        cc.app.wait(600)
        images[mode] = capture(shots / (name + "_" + mode + ".bmp"))
        stats[mode] = cc.app.ui_state()["frame_stats"]
        if mode == "separate":
            control = pixel_difference(images[mode], capture(shots / (name + "_control.bmp")))
    difference = pixel_difference(images["separate"], images["combined"])
    # D3D11 varies a few curved-surface shades even with the unchanged edge-only path. Keep a tight numerical bound;
    # missing or moved outlines change hundreds/thousands of pixels by much more than three channel levels.
    checks[name + " pixels"] = difference["pixels"] <= 256 and difference["max_channel_difference"] <= 3
    checks[name + " control"] = control["pixels"] <= 256 and control["max_channel_difference"] <= 3
    checks[name + " triangles"] = stats["separate"]["triangles"] == stats["combined"]["triangles"]
    if reduced:
        checks[name + " fewer draws"] = stats["combined"]["draw_calls"] + 100 < stats["separate"]["draw_calls"]
    rows[name] = {"stats": stats, "pixel_difference": difference, "unchanged_control": control}
    print("CHECK", name, json.dumps(rows[name]), flush=True)


try:
    d = cc.Design("Face outlines")
    s = d.sketch("Pattern", "XY")
    with s.batch():
        s.rect((-60, -60), (60, 60))
        for x in range(-5, 6):
            for y in range(-5, 6):
                s.circle((x * 10, y * 10), d=5)
    d.extrude("Plate", s, 10)
    body = d.bodies[0]["id"]
    top = d.faces(body).normal("+Z").max("Z").first

    def selected():
        cc.app.select([])
        cc.app.mouse("move", 2, 2)
        cc.app.select([top])

    def hovered():
        cc.app.select([])
        cc.app.mouse("move", 2, 2)
        cc.app.mouse("move", *cc.app.project((5, 5, 10)))

    compare("selected", selected)
    compare("hovered", hovered)
    d.box("Occluder", length=25, width=25, height=25, center=(0, 0))
    compare("occluded", selected)

    edge = d.edges(body).type("circle").first
    def edge_selected():
        cc.app.select([])
        cc.app.mouse("move", 2, 2)
        cc.app.select([edge])
    compare("edge", edge_selected, reduced=False)
except Exception:
    traceback.print_exc()
    checks["script"] = False
finally:
    os.environ.pop("CLEANCAD_TEST_SEPARATE_FACE_EDGES", None)
print("RESULT", json.dumps({"ok": all(checks.values()), "checks": checks, "frames": rows}), flush=True)
cc.app.quit()

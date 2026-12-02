"""Distance shortcuts preserve every remeshing decision on open, closed, curved and concave meshes."""
import numpy as np
import pytest
import threading
import time

import cleancad as cc
from test_mesh_tab import box_tris, write_stl


def source(path, kind):
    if kind in ("box", "open_box", "pieces"):
        tris = box_tris(skip={2, 3} if kind == "open_box" else None)
        if kind == "pieces":
            tris += [tuple((x + 15, y + 3, z) for x, y, z in t) for t in box_tris(s=6)]
        write_stl(path, tris)
        return
    d = cc.Design("Remesh input", show=False)
    if kind == "sphere":
        d.sphere("S", 12)
    elif kind == "torus":
        d.torus("T", diameter=14, section=4)
    else:
        s = d.sketch("L", "XY")
        with s.batch():
            shift = 100000 if kind == "translated_notch" else 0
            s.polyline(*[(x + shift, y + shift) for x, y in [(0, 0), (12, 0), (12, 4), (4, 4), (4, 12), (0, 12)]], closed=True)
        d.extrude("L", s, 3)
    assert not d.errors
    d.export(path, deflection=0.15, angle=0.25)


@pytest.mark.parametrize("kind", ["box", "open_box", "pieces", "sphere", "torus", "notch", "translated_notch"])
def test_shortcuts_keep_exact_vertices_and_triangles(tmp_path, monkeypatch, kind):
    path = tmp_path / (kind + ".stl")
    source(path, kind)
    outputs = []
    for full in (True, False):
        if full:
            monkeypatch.setenv("CLEANCAD_TEST_REMESH_FULL_DISTANCES", "1")
        else:
            monkeypatch.delenv("CLEANCAD_TEST_REMESH_FULL_DISTANCES")
        d = cc.Design("Remesh comparison", show=False)
        body = d.import_file(path)["bodies"][0]
        d.mesh_remesh("R", edge_length=2, iterations=3)
        assert not d.errors
        vertices, triangles = cc.scan.arrays(d, body)
        outputs.append((vertices, triangles, d.mesh_info(body)))
    assert np.array_equal(outputs[0][0], outputs[1][0])
    assert np.array_equal(outputs[0][1], outputs[1][1])
    assert outputs[0][2] == outputs[1][2]


def test_stop_remesh_keeps_original_mesh_and_allows_a_later_edit():
    d = cc.Design("Interruptible remesh", show=False)
    d.sphere("S", 20)
    d.tessellate("Mesh", deflection=0.05)
    original = cc.scan.arrays(d, "Body1")
    stopped = []

    def stop():
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            for task in cc.progress():
                if task["stoppable"] and task["step"] == "Long remesh" and task["step_seconds"] > 0.1:
                    stopped.append((cc.stop(task["id"]), time.monotonic()))
                    return
            time.sleep(0.01)

    worker = threading.Thread(target=stop, daemon=True)
    worker.start()
    d.mesh_remesh("Long remesh", edge_length=0.4, iterations=50)
    finished = time.monotonic()
    worker.join(timeout=2)
    assert stopped and stopped[0][0]
    assert finished - stopped[0][1] < 2, "stop should not wait for all remeshing iterations"
    assert "stopped by hand" in d.errors["Long remesh"][0]
    kept = cc.scan.arrays(d, "Body1")
    assert np.array_equal(original[0], kept[0]) and np.array_equal(original[1], kept[1])
    d.edit("Long remesh", edge_length=3, iterations=1)
    assert not d.errors and d.mesh_info("Body1")["closed"]

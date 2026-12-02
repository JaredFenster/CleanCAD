"""Stop a long live remesh, retain its input, then successfully edit the stopped feature."""
import json
import threading
import time
import traceback

import cleancad as cc

checks = {}
try:
    d = cc.Design("Stop remesh")
    d.sphere("Sphere", 20)
    d.tessellate("Mesh", deflection=0.05)
    cc.app.fit()
    cc.app.wait(100)
    original = d.mesh_info("Body1")
    beats = cc.app.ui_state()["script_busy"]["beats"]
    stopped = []

    def stop():
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            for task in cc.progress():
                if task["stoppable"] and task["step"] == "Long remesh" and task["step_seconds"] > .2:
                    stopped.append((cc.stop(task["id"]), time.monotonic()))
                    return
            time.sleep(.01)

    worker = threading.Thread(target=stop, daemon=True)
    worker.start()
    d.mesh_remesh("Long remesh", edge_length=.4, iterations=50)
    finished = time.monotonic()
    worker.join(timeout=2)
    checks["stop answered promptly"] = bool(stopped) and stopped[0][0] and finished - stopped[0][1] < 2
    checks["input mesh kept"] = d.mesh_info("Body1") == original
    checks["stopped feature explained"] = "stopped by hand" in d.errors.get("Long remesh", [""])[0]
    checks["window kept running"] = cc.app.ui_state()["script_busy"]["beats"] > beats
    d.edit("Long remesh", edge_length=3, iterations=1)
    checks["later edit works"] = not d.errors and d.mesh_info("Body1")["closed"]
except Exception:
    traceback.print_exc()
    checks["exception"] = False
print("RESULT", json.dumps({"ok": all(checks.values()), "checks": checks}))
cc.app.quit()

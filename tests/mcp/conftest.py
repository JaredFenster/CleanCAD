"""Real-app tests opt in with CLEANCAD_MCP_TEST_BUILD; all state stays in pytest's private directory."""

import json
import os
from pathlib import Path
import subprocess
import signal
import sys
import time

import pytest


@pytest.fixture(scope="session")
def app_state(tmp_path_factory):
    configured = os.environ.get("CLEANCAD_MCP_TEST_BUILD")
    if not configured:
        pytest.skip("Set CLEANCAD_MCP_TEST_BUILD to test a built desktop app")
    build = Path(configured).resolve()
    root = Path(__file__).resolve().parents[2]
    win = sys.platform == "win32"
    binary = build / ("cleancad.exe" if win else "app/cleancad")
    assert binary.is_file(), binary
    folder = tmp_path_factory.mktemp("mcp-app")
    state = folder / "state"
    qt = Path(os.environ.get("QT_ROOT_DIR", os.environ.get("QT_ROOT",
              str(Path.home() / "Qt/6.11.3" / ("msvc2022_64" if win else "gcc_64")))))
    env = dict(os.environ, CLEANCAD_STATE_DIR=str(state), QT_QPA_PLATFORM="offscreen",
               CLEANCAD_TEST_MODALS="1", PYTHONIOENCODING="utf-8", PYTHONPATH=str(root / "py"),
               LIBGL_ALWAYS_SOFTWARE="1", GALLIUM_DRIVER="llvmpipe", LP_NUM_THREADS="3")
    env["PATH"] = os.pathsep.join([str(build), str(qt / "bin"), env.get("PATH", "")])
    command = [str(binary), "--no-recover", "--api", "d3d11" if win else "opengl", "--size", "1000x750"]
    if not win:
        command = ["xvfb-run", "-a", "-s", "-screen 0 1400x900x24"] + command
    with (folder / "app.log").open("wb") as log:
        proc = subprocess.Popen(command, env=env, stdout=log, stderr=log, start_new_session=not win,
                                creationflags=subprocess.CREATE_NO_WINDOW if win else 0)
        try:
            deadline = time.monotonic() + 30
            while time.monotonic() < deadline:
                assert proc.poll() is None, (folder / "app.log").read_text(errors="replace")
                try:
                    app_pid = json.loads((state / "bridge.json").read_text())["pid"]
                    if not win or app_pid == proc.pid:
                        break
                except (OSError, ValueError):
                    pass
                time.sleep(.05)
            else:
                pytest.fail("Private app did not start: " + (folder / "app.log").read_text(errors="replace"))
            yield state
        finally:
            if proc.poll() is None:
                if win:
                    proc.terminate()
                else:
                    os.killpg(proc.pid, signal.SIGTERM)
                try:
                    proc.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    if win:
                        proc.kill()
                    else:
                        os.killpg(proc.pid, signal.SIGKILL)
                    proc.wait(timeout=5)

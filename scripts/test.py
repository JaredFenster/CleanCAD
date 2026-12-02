#!/usr/bin/env python3
"""Run CleanCAD checks without touching an interactive app or its preferences.

python scripts/test.py                         # CTest + a small Python/UI smoke suite
python scripts/test.py --suite full            # all Python and self-contained UI scripts
python scripts/test.py --tests keybindings_ui joint_lock_ui
python scripts/test.py --list --suite full
Use --build-dir for a nonstandard build.
Every invocation writes a JSON report, logs, screenshots and private state under build/test-results.
"""
import argparse
import ast
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import time
import uuid

ROOT = Path(__file__).resolve().parents[1]
QUICK_UI = ("keybindings_ui", "assembly_browser_ui", "joint_lock_ui", "quick_measure_ui", "sketch_values_ui")
QUICK_PY = ("test_joint_lock", "test_assembly_files")


def result_records(output):
    records = []
    for line in output.splitlines():
        if not line.startswith("RESULT "):
            continue
        try:
            value = json.loads(line[7:])
        except json.JSONDecodeError:
            try:
                value = ast.literal_eval(line[7:])
            except (ValueError, SyntaxError):
                value = {"ok": False, "error": "Invalid RESULT record", "text": line[:500]}
        records.append(value if isinstance(value, dict) else {"ok": False, "error": "RESULT is not an object"})
    return records


def graphics_backend(output):
    match = re.search(r'viewport: (\w+) backend,', output)
    return match.group(1) if match else None


def ui_status(code, records, api=None, output=''):
    if code != 0 or not records or any(not r.get("ok", False) for r in records):
        return "failed"
    if api and api != 'auto' and (graphics_backend(output) or '').lower() != api:
        return "failed"  # a successful fallback does not validate the requested renderer
    return "skipped" if any(r.get("skipped") for r in records) else "passed"


def execute(command, folder, env, timeout):
    """Own only this child (and its private Xvfb on POSIX); never terminate other apps."""
    start = time.perf_counter()
    kwargs = {"creationflags": subprocess.CREATE_NO_WINDOW} if os.name == "nt" else {"start_new_session": True}
    with (folder / "output.log").open("w", encoding="utf-8") as log:
        child = subprocess.Popen(command, cwd=folder, env=env, stdout=log, stderr=subprocess.STDOUT, **kwargs)
        try:
            code = child.wait(timeout=timeout)
        except (subprocess.TimeoutExpired, KeyboardInterrupt) as error:
            if os.name == "nt":
                child.kill()
            else:
                os.killpg(child.pid, signal.SIGKILL)
            child.wait()
            if isinstance(error, KeyboardInterrupt):
                raise
            code = "timeout"
    return code, round(time.perf_counter() - start, 3)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--suite", choices=("quick", "full"), default="quick")
    parser.add_argument("--kind", choices=("all", "cpp", "python", "ui"), default="all")
    parser.add_argument("--tests", nargs="+", help="Named UI scripts or Python test files (implies no CTest)")
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--binary", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--timeout", type=float, help="Seconds per script (default 240; full ribbon sweep 600); also CTest's per-test limit")
    parser.add_argument("--jobs", type=int, default=2, help="CTest jobs; UI apps run one at a time")
    parser.add_argument("--mesh-cache", type=Path, help="Reusable test mesh cache (default build/test-cache/<platform>)")
    parser.add_argument("--cold-cache", action="store_true", help="Use fresh meshes as well as fresh preferences/recovery")
    parser.add_argument("--no-xvfb", action="store_true", help="Use an already configured Linux display")
    parser.add_argument("--api", choices=("auto", "opengl", "vulkan", "d3d11", "d3d12"),
                        help="Graphics backend for UI tests (default: Windows D3D11, Linux OpenGL)")
    parser.add_argument("--list", action="store_true")
    args = parser.parse_args(argv)
    if (args.timeout is not None and args.timeout <= 0) or args.jobs < 1:
        parser.error("timeout and jobs must be positive")
    win = os.name == "nt"
    build = (args.build_dir or (ROOT / "build/windows" if win else Path.home() / "build" /
             ("cleancad" + os.environ.get("CLEANCAD_BUILD_SUFFIX", "")) / "linux")).resolve()
    binary = (args.binary or (build / "cleancad.exe" if win else build / "app/cleancad")).resolve()
    ui = {p.stem: p for p in sorted((ROOT / "tests/app").glob("*_ui.py"))}
    py = {p.stem: p for p in sorted((ROOT / "tests/python").glob("test_*.py"))}
    selected = []
    if args.tests:
        for name in args.tests:
            name = Path(name).stem
            if name in ui:
                selected.append(("ui", name, ui[name]))
            elif name in py:
                selected.append(("python", name, py[name]))
            else:
                parser.error("unknown test: " + name)
    else:
        if args.kind in ("all", "cpp"):
            selected.append(("cpp", "ctest", None))
        if args.kind in ("all", "python"):
            selected.extend(("python", n, py[n]) for n in (py if args.suite == "full" else QUICK_PY))
        if args.kind in ("all", "ui"):
            selected.extend(("ui", n, ui[n]) for n in (ui if args.suite == "full" else QUICK_UI))
    if args.list:
        for kind, name, _ in selected:
            print(kind + "\t" + name)
        return 0
    if any(k == "ui" for k, _, _ in selected) and not binary.is_file():
        parser.error("Build the app first; executable not found: " + str(binary))
    stamp = datetime.now(timezone.utc).strftime("%Y%m%d-%H%M%S") + "-" + uuid.uuid4().hex[:6]
    output = (args.output or ROOT / "build/test-results" / stamp).resolve()
    # Explicit output may contain old reports; each test still gets fresh, isolated state.
    output.mkdir(parents=True, exist_ok=True)
    environment = os.environ.copy()
    environment.update(QT_QPA_PLATFORM="offscreen", PYTHONIOENCODING="utf-8", CLEANCAD_TEST_MODALS="1",
                       GALLIUM_DRIVER="llvmpipe", LIBGL_ALWAYS_SOFTWARE="1", LP_NUM_THREADS="3")
    qt = Path(environment.get("QT_ROOT", str(Path.home() / "Qt/6.11.3" / ("msvc2022_64" if win else "gcc_64"))))
    environment["PATH"] = os.pathsep.join((str(build), str(qt / "bin"), environment.get("PATH", "")))
    environment["PYTHONPATH"] = str(build / "py")
    environment["CLEANCAD_TEST_BUILD_DIR"] = str(build)
    environment["CLEANCAD_TEST_BINARY"] = str(binary)
    if args.cold_cache:
        environment.pop("CLEANCAD_MESH_CACHE_DIR", None)
    else:
        cache = (args.mesh_cache or ROOT / "build/test-cache" / sys.platform).resolve()
        cache.mkdir(parents=True, exist_ok=True)
        environment["CLEANCAD_MESH_CACHE_DIR"] = str(cache)
    ctest = shutil.which("ctest")
    if not ctest and (build / "CMakeCache.txt").exists():
        for line in (build / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
            if line.startswith("CMAKE_COMMAND:INTERNAL="):
                candidate = Path(line.split("=", 1)[1]).with_name("ctest.exe" if win else "ctest")
                if candidate.is_file():
                    ctest = str(candidate)
    if win:
        environment["QT_QPA_FONTDIR"] = str(Path(environment.get("WINDIR", "C:/Windows")) / "Fonts")
    reports = []
    print("Reports: " + str(output), flush=True)
    for kind, name, script in selected:
        folder = output / (name + "-" + stamp)
        folder.mkdir()
        env = dict(environment, CLEANCAD_STATE_DIR=str(folder / "state"), CLEANCAD_SHOTS=str(folder))
        timeout = args.timeout if args.timeout is not None else (600 if name == "sweep_ui" else 240)
        if kind == "cpp":
            command = [ctest or "ctest", "--test-dir", str(build), "--output-on-failure", "--parallel", str(args.jobs),
                       "--timeout", str(timeout), "--output-junit", str(folder / "ctest.xml")]
        elif kind == "python":
            command = [sys.executable, "-m", "pytest", "-q", "--rootdir", str(ROOT),
                       "-o", "cache_dir=" + str(folder / ".pytest_cache"), "--basetemp", str(folder / "tmp"),
                       "--junitxml", str(folder / "pytest.xml"), str(script)]
        else:
            command = [str(binary), "--no-recover", "--no-bridge-server", "--api", args.api or ("d3d11" if win else "opengl"),
                       "--size", "1400x900", "--python", str(script)]
            if not win and args.api == 'vulkan':
                # Qt's offscreen platform has no Vulkan surface. Use the private Xvfb display.
                env['QT_QPA_PLATFORM'] = 'xcb'
            if name in {"script_thread_ui", "document_concurrency_ui", "agent_reservations_ui", "assembly_inspection_ui", "workspace_agents_ui"}:
                # This test connects to its own app's loopback bridge (its private state dir supplies the port/token).
                command.remove("--no-bridge-server")
            if name == "big_scene_ui":
                # This test checks a cold pack write followed by a cache hit. Give it a private, empty cache.
                env["CLEANCAD_MESH_CACHE_DIR"] = str(folder / "meshes")
            if not win and not args.no_xvfb:
                if not shutil.which("xvfb-run"):
                    parser.error("xvfb-run is required for isolated Linux UI tests (or use --no-xvfb with a configured display)")
                command = ["xvfb-run", "-a", "-s", "-screen 0 1600x1000x24 -nolisten tcp", *command]
        print("RUN " + name, flush=True)
        try:
            code, seconds = execute(command, folder, env, None if kind == "cpp" else timeout)
            text = (folder / "output.log").read_text(encoding="utf-8", errors="replace")
            records = result_records(text) if kind == "ui" else []
            status = ui_status(code, records, args.api, text) if kind == "ui" else ("passed" if code == 0 else "failed")
            report = dict(name=name, kind=kind, status=status, exit=code, seconds=seconds, results=records, artifacts=str(folder))
            if kind == 'ui':
                report['backend'] = graphics_backend(text)
                if args.api and args.api != 'auto' and (report['backend'] or '').lower() != args.api:
                    report['error'] = 'Requested '+args.api+' but observed '+str(report['backend'])
        except OSError as error:
            report = dict(name=name, kind=kind, status="failed", error=str(error), artifacts=str(folder))
            print(str(error), flush=True)
        reports.append(report)
        (output / "report.json").write_text(json.dumps(dict(suite=args.suite, platform=sys.platform, build=str(build),
                                                           tests=reports), indent=2), encoding="utf-8")
        print(report["status"].upper() + " " + name + " " + str(report.get("seconds", "")) + "s", flush=True)
        if report["status"] == "failed" and (folder / "output.log").exists():
            print((folder / "output.log").read_text(encoding="utf-8", errors="replace")[-4000:], flush=True)
    counts = {s: sum(r["status"] == s for r in reports) for s in ("passed", "failed", "skipped")}
    print(json.dumps(counts), flush=True)
    return int(counts["failed"] > 0 or counts["skipped"] > 0)


if __name__ == "__main__":
    sys.exit(main())

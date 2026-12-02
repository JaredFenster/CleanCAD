"""Out-of-process source updater. Never changes the user's checkout or stops an app.

Requests/status/logs live in a private update directory. Git uses the installation's
existing credentials. Builds reuse one separate checkout/cache; only a completed,
verified runtime is offered for restart. Apply waits for the old process to exit.
"""
from __future__ import annotations

import contextlib
import hashlib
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


def git_environment():
    # GIT_TERMINAL_PROMPT alone does not disable an inherited VS Code/SSH
    # askpass program. An empty GIT_ASKPASS also overrides core.askPass.
    return dict(os.environ, GIT_TERMINAL_PROMPT="0", GCM_INTERACTIVE="Never",
                GIT_ASKPASS="", SSH_ASKPASS="")


def atomic_json(path, value, *, attempts=40):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    temp = path.with_name(path.name + ".tmp-" + uuid.uuid4().hex)
    temp.write_text(json.dumps(value), encoding="utf-8")
    try:
        # Windows refuses to rename over a file another process has open without delete sharing; the app polls
        # status files every 500 ms with QFile, so a write can land mid-read. Retry for up to ~2 s, then fail.
        for attempt in range(attempts):
            try:
                os.replace(temp, path)
                return
            except PermissionError:
                if attempt + 1 == attempts:
                    raise
                time.sleep(.05)
    finally:
        temp.unlink(missing_ok=True)


def digest(path):
    with Path(path).open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def inside(root, path):
    root, path = Path(root).resolve(), Path(path).resolve()
    if path == root or not path.is_relative_to(root):
        raise RuntimeError("Update path is outside its installation directory")
    return path


def relative_file(root, name):
    # Also reject Windows absolute/alternate-stream paths when testing on Linux.
    if not name or "\\" in name or ":" in name or any(p in ("", ".", "..") for p in name.split("/")):
        raise RuntimeError("Invalid update filename")
    return inside(root, Path(root) / name)


@contextlib.contextmanager
def exclusive(root):
    """OS releases the lock even if a worker crashes. No stale-lock deletion races."""
    root = Path(root)
    root.mkdir(parents=True, exist_ok=True)
    with (root / "worker.lock").open("a+b") as lock:
        if os.name == "nt":
            import msvcrt
            if os.fstat(lock.fileno()).st_size == 0:
                lock.write(b"0")
                lock.flush()
            lock.seek(0)
            try:
                msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
            except OSError as error:
                raise RuntimeError("Another CleanCAD instance is already preparing an update") from error
        else:
            import fcntl
            try:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except OSError as error:
                raise RuntimeError("Another CleanCAD instance is already preparing an update") from error
        yield


class Worker:
    def __init__(self, request):
        self.request = request
        self.root = Path(request["root"]).resolve()
        self.root.mkdir(parents=True, exist_ok=True)
        self.status_path = inside(self.root, request["status"])
        self.log_path = self.root / (request["job"] + ".log")
        self.config = request["config"]
        self.state = {key: request[key] for key in ("operation", "revision", "staged", "installed_hash") if key in request}

    def status(self, state, message, **values):
        self.state.update(state=state, message=message, job=self.request["job"], updated=time.time(),
                          log=str(self.log_path), **values)
        atomic_json(self.status_path, self.state)

    def heartbeat(self):
        # Only keeps "updated" fresh while a command runs; a missed beat must never fail the update.
        try:
            self.status(self.state["state"], self.state["message"])
        except OSError:
            pass

    @staticmethod
    def stop(child):
        """Stop this worker's own command tree; never leave compilers writing after a failed step."""
        if child.poll() is not None:
            return
        try:
            if os.name == 'nt':
                subprocess.run(['taskkill.exe', '/PID', str(child.pid), '/T', '/F'], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW, timeout=15)
            else:
                os.killpg(child.pid, signal.SIGKILL)
        except (OSError, subprocess.SubprocessError):
            child.kill()
        child.wait(timeout=15)

    def run(self, args, *, timeout=120, cwd=None, env=None):
        environment = git_environment()
        environment.update(PYTHONIOENCODING="utf-8")
        temp = self.root / 'temp'
        temp.mkdir(exist_ok=True)
        environment.update(TEMP=str(temp), TMP=str(temp), TMPDIR=str(temp))
        if env:
            environment.update(env)
        flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
        # Logs stay on disk; neither git credentials nor command output are put in the UI.
        with self.log_path.open("ab") as log:
            log.write(("\n" + str(args[0]) + "\n").encode())
            log.flush()
            child = subprocess.Popen([str(a) for a in args], cwd=cwd, env=environment,
                                     stdout=log, stderr=log, creationflags=flags, start_new_session=os.name != "nt")
            start = time.monotonic()
            try:
                while child.poll() is None:
                    low_space = shutil.disk_usage(self.root).free < 2 * 1024**3
                    if time.monotonic() - start > timeout or low_space:
                        raise RuntimeError("Not enough free disk space to continue the update." if low_space else
                                           "The update step timed out. Your installed version is unchanged.")
                    time.sleep(.5)
                    self.heartbeat()
            finally:
                # Whatever ends the wait, the command must not outlive it: an orphaned ninja kept the build
                # directory's .ninja_log open and the retry's configure failed with "failed recompaction".
                self.stop(child)
            if child.returncode:
                raise RuntimeError("The update step failed. See the update log for details; your installed version is unchanged.")

    def git_output(self, *args, cwd=None):
        env = git_environment()
        try:
            result = subprocess.run(["git", *map(str, args)], cwd=cwd, env=env, stdout=subprocess.PIPE,
                                    stderr=subprocess.PIPE, timeout=60,
                                    creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
        except FileNotFoundError as error:
            raise RuntimeError("Git is needed to update this source installation. Install Git and try again.") from error
        if result.returncode:
            with self.log_path.open("ab") as log:
                log.write(result.stderr)
            raise RuntimeError("Could not reach the GitHub repository. Check your connection and Git credentials, then retry.")
        return result.stdout.decode("utf-8", "replace").strip()

    def remote(self):
        remote = self.git_output("-C", self.config["source"], "remote", "get-url", "origin")
        # Production updates always come from this project, never an arbitrary fork or URL embedded in a file.
        if remote.lower().rstrip("/").removesuffix(".git") not in (
            "https://github.com/jaredfenster/cleancad", "git@github.com:jaredfenster/cleancad",
            "ssh://git@github.com/jaredfenster/cleancad"
        ):
            raise RuntimeError("Automatic updates are only available for the JaredFenster/CleanCAD repository.")
        return remote

    def check_source(self):
        self.status("checking", "Checking GitHub for updates…")
        remote = self.remote()
        output = self.git_output("ls-remote", "--exit-code", remote, "refs/heads/main")
        revision = output.split()[0] if output else ""
        if not re.fullmatch(r"[a-f0-9]{40}", revision):
            raise RuntimeError("GitHub returned an invalid version")
        current = self.config["revision"]
        # A developer build already containing main must not offer a downgrade.
        ahead = subprocess.run(["git", "-C", self.config["source"], "merge-base", "--is-ancestor", revision, current],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=15,
                               creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0).returncode == 0
        self.status("current" if revision == current or ahead else "available",
                    "CleanCAD is up to date." if revision == current or ahead else "A new CleanCAD update is available.",
                    revision=revision, current=current)

    def prepare_source(self):
        revision = self.request["revision"]
        if not re.fullmatch(r"[a-f0-9]{40}", revision):
            raise RuntimeError("Invalid update version")
        remote = self.remote()
        if shutil.disk_usage(self.root).free < 12 * 1024**3:
            raise RuntimeError("At least 12 GB of free space is needed on the build drive to prepare an update.")
        source = self.root / "source"
        build = self.root / "build"
        self.status("downloading", "Downloading the latest CleanCAD source…", revision=revision)
        fresh = not (source / ".git").exists()
        if fresh:
            if source.exists() and any(source.iterdir()):
                raise RuntimeError("The update checkout is not empty; it was left untouched.")
            self.run(["git", "clone", remote, source], timeout=600)
        self.run(["git", "-C", source, "fetch", "origin", "main"], timeout=600)
        # Only install commits on the trusted main history, and pin the exact version the user selected.
        self.run(["git", "-C", source, "merge-base", "--is-ancestor", revision, "origin/main"])
        if not fresh and self.git_output("-C", source, "status", "--porcelain", "--untracked-files=no"):
            raise RuntimeError("The update checkout has local edits; they were left untouched.")
        self.run(["git", "-C", source, "checkout", "--detach", revision])
        self.status("building", "Building the update in the background. You can keep working.")
        configure = build_arguments(self.config, source, build)
        if os.name == "nt":
            spec = self.root / "build-request.json"
            atomic_json(spec, {"configure": configure, "build": str(build), "cmake": self.config["cmake"]})
            self.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                      source / "scripts/prepare-update-windows.ps1", "-Request", spec], timeout=7200)
        else:
            self.run(configure, timeout=1800)
            self.run([self.config["cmake"], "--build", build, "--target", "cleancad", "_cleancad", "--parallel", "2"], timeout=7200)
        self.status("verifying", "Checking the downloaded build…")
        staged = self.root / "versions" / (revision + "-" + self.request["job"])
        package_runtime(build, source, staged, self.config)
        executable = staged / ("cleancad.exe" if os.name == "nt" else "cleancad")
        self.run([executable, "--update-worker", "--self-test"], timeout=90,
                 env={"PYTHONPATH": "", "PYTHONHOME": "", "CLEANCAD_PACKAGE_DIR": str(staged / "py")})
        self.status("ready", "Update ready. Restart CleanCAD when you are ready.", staged=str(staged),
                    installed_hash=digest(self.config["executable"]))

    def check(self):
        from ._release_updates import check
        check(self)

    def prepare(self):
        from ._release_updates import prepare
        prepare(self)


def build_arguments(config, source, build):
    cache = {}
    for line in Path(config["build"]).joinpath("CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        if line and not line.startswith(("#", "//")) and ":" in line and "=" in line:
            key, value = line.split("=", 1)
            cache[key.split(":", 1)[0]] = value
    args = [config["cmake"], "-S", str(source), "-B", str(build), "-G", "Ninja", "-DCC_BUILD_TESTS=OFF",
            "-DCMAKE_BUILD_TYPE=RelWithDebInfo", "-DVCPKG_MANIFEST_INSTALL=OFF"]
    for key in ("CMAKE_TOOLCHAIN_FILE", "CMAKE_PREFIX_PATH", "VCPKG_TARGET_TRIPLET", "VCPKG_INSTALLED_DIR", "CC_PYTHON",
                "CMAKE_MAKE_PROGRAM"):
        if cache.get(key):
            args.append("-D" + key + "=" + cache[key])
    if not cache.get("CMAKE_TOOLCHAIN_FILE") or not cache.get("CC_PYTHON"):
        raise RuntimeError("This installation has no usable build configuration. Build CleanCAD once with the documented setup.")
    return args


def package_runtime(build, source, destination, config):
    """Copy runtime files only; never ship build caches, logs, debug symbols or user data."""
    build, source, destination = map(Path, (build, source, destination))
    destination.mkdir(parents=True, exist_ok=False)
    windows = os.name == "nt"
    executable = build / "cleancad.exe" if windows else build / "app/cleancad"
    shutil.copy2(executable, destination / executable.name)
    if windows:
        for dll in build.glob("*.dll"):
            shutil.copy2(dll, destination / dll.name)
        for folder in ("platforms", "styles", "imageformats", "iconengines", "tls", "networkinformation", "generic"):
            if (build / folder).is_dir():
                shutil.copytree(build / folder, destination / folder)
    guard = build / "core/kernel" / ("cleancad-guard.exe" if windows else "cleancad-guard")
    if guard.is_file():
        shutil.copy2(guard, destination / guard.name)
    shutil.copytree(build / "py/cleancad", destination / "py/cleancad",
                    ignore=shutil.ignore_patterns("__pycache__", "*.pyc", "*.pdb", "*.ilk", "*.lib", "*.exp"))
    shutil.copytree(source / "addins", destination / "addins", ignore=shutil.ignore_patterns("__pycache__", "*.pyc"))
    # Both source-built updates and portable releases must retain project and
    # third-party notices. Include them before hashing the runtime manifest.
    licenses = destination / "licenses"
    licenses.mkdir()
    for name in ("LICENSE", "NOTICE"):
        shutil.copy2(source / name, licenses / name)
    # Optional MCP client source; its SDK installs into the user's separate Python.
    mcp = destination / "mcp"
    (mcp / "docs").mkdir(parents=True)
    for name in ("pyproject.toml", "LICENSE", "NOTICE"):
        shutil.copy2(source / name, mcp / name)
    shutil.copy2(source / "docs/mcp.md", mcp / "docs/mcp.md")
    shutil.copytree(source / "integrations/mcp/cleancad_mcp", mcp / "integrations/mcp/cleancad_mcp",
                    ignore=shutil.ignore_patterns("__pycache__", "*.pyc"))
    metadata = dict(config)
    # Keep the original dependency/toolchain configuration across successive updates.
    metadata.pop("revision", None)
    atomic_json(destination / "update-install.json", metadata)
    files = {path.relative_to(destination).as_posix(): digest(path) for path in destination.rglob("*") if path.is_file()}
    atomic_json(destination / "update-manifest.json", {"files": files, "executable": executable.name})


def verify_package(staged):
    staged = Path(staged).resolve()
    manifest = json.loads((staged / "update-manifest.json").read_text(encoding="utf-8"))
    files = manifest["files"]
    if not files or manifest["executable"] not in files or 'update-manifest.json' in files:
        raise RuntimeError("Incomplete update package")
    for name, expected in files.items():
        path = relative_file(staged, name)
        if not path.is_file() or digest(path) != expected:
            raise RuntimeError("The downloaded build failed its integrity check. Download it again.")
    return manifest


def process_alive(pid):
    if os.name == "nt":
        import ctypes
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel.OpenProcess.restype = ctypes.c_void_p
        handle = kernel.OpenProcess(0x1000, False, pid)
        if not handle:
            return ctypes.get_last_error() == 5
        code = ctypes.c_ulong()
        kernel.GetExitCodeProcess(ctypes.c_void_p(handle), ctypes.byref(code))
        kernel.CloseHandle(ctypes.c_void_p(handle))
        return code.value == 259
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True


def install(staged, target, backup, *, update_root=None):
    """Replace only verified runtime files; roll back all replacements on any error."""
    staged, target, backup = map(lambda p: Path(p).resolve(), (staged, target, backup))
    manifest = verify_package(staged)
    if target == staged or target.is_relative_to(staged) or staged.is_relative_to(target):
        raise RuntimeError("The update must be staged outside the installation")
    # Only remove files owned by the previous installation manifest. Never infer ownership
    # from a directory name: user scripts and designs may live beside the application.
    obsolete = set()
    previous = target / 'update-manifest.json'
    if previous.is_file():
        old_manifest = json.loads(previous.read_text(encoding='utf-8'))
        obsolete = set(old_manifest['files']) - set(manifest['files'])
        for name in obsolete:
            relative_file(target, name)
    # Installation-local state is deliberately outside the downloadable runtime manifest.
    # Bind it to this executable so copying an installation does not share another one's updater.
    local_name = '.cleancad-update-location.json'
    extra = {}
    if update_root is not None:
        if local_name in manifest['files']:
            raise RuntimeError('The runtime package contains installation-local update settings')
        extra[local_name] = json.dumps(dict(executable=str(target / manifest['executable']),
                                          root=str(Path(update_root).resolve()))).encode('utf-8')
        obsolete.discard(local_name)
    install_files = list(manifest['files']) + ['update-manifest.json'] + list(extra)
    sizes, old_sizes = [], []
    for name in install_files:
        sizes.append(len(extra[name]) if name in extra else relative_file(staged, name).stat().st_size)
        destination = relative_file(target, name)
        old_sizes.append(destination.stat().st_size if destination.exists() else 0)
    old_sizes.extend(relative_file(target, name).stat().st_size for name in obsolete if relative_file(target, name).is_file())
    reserve = 2 * 1024**3
    growth = sum(max(0, new - old) for new, old in zip(sizes, old_sizes))
    backup_volume = backup.parent
    while not backup_volume.exists():
        backup_volume = backup_volume.parent
    if shutil.disk_usage(target).free < reserve + growth + max(sizes) or shutil.disk_usage(backup_volume).free < reserve + sum(old_sizes):
        raise RuntimeError("Not enough free disk space to install the update and preserve its backup. The installed version is unchanged.")
    backup.mkdir(parents=True, exist_ok=False)
    replaced = []
    try:
        for name in install_files:
            src, dst, old = relative_file(staged, name), relative_file(target, name), relative_file(backup, name)
            dst.parent.mkdir(parents=True, exist_ok=True)
            old.parent.mkdir(parents=True, exist_ok=True)
            # Stage beside the destination, then rename atomically on that volume.
            temp = dst.with_name(dst.name + ".update-" + uuid.uuid4().hex)
            try:
                if name in extra:
                    temp.write_bytes(extra[name])
                else:
                    shutil.copy2(src, temp)
                existed = dst.exists()
                if existed:
                    shutil.copy2(dst, old)
                os.replace(temp, dst)
                replaced.append((dst, old, existed))
            finally:
                temp.unlink(missing_ok=True)
        for name in obsolete:
            dst, old = relative_file(target, name), relative_file(backup, name)
            if dst.is_file():
                old.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(dst, old)
                dst.unlink()
                replaced.append((dst, old, True))
    except Exception:
        for dst, old, existed in reversed(replaced):
            if existed:
                # The backup/build drive can differ from the installation drive.
                # Restore beside the destination before renaming, just as on install.
                temp = dst.with_name(dst.name + ".restore-" + uuid.uuid4().hex)
                try:
                    shutil.copy2(old, temp)
                    os.replace(temp, dst)
                finally:
                    temp.unlink(missing_ok=True)
            else:
                dst.unlink(missing_ok=True)
        raise
    return target / manifest["executable"]


def apply(worker):
    request = worker.request
    staged = inside(worker.root / "versions", request["staged"])
    verify_package(staged)
    worker.status("restarting", "Waiting for CleanCAD to close…")
    deadline = time.monotonic() + 120
    while process_alive(int(request["pid"])):
        if time.monotonic() > deadline or Path(request["cancel"]).exists():
            worker.status("ready", "Restart was cancelled. The update is still ready.", staged=str(staged))
            return
        time.sleep(.2)
    if Path(request["cancel"]).exists():
        worker.status("ready", "Restart was cancelled. The update is still ready.", staged=str(staged))
        return
    executable = Path(worker.config["executable"]).resolve()
    try:
        if digest(executable) != request["installed_hash"]:
            raise RuntimeError("The installed application changed while the update was prepared. Check for updates again.")
        worker.status("installing", "Installing the prepared update…")
        executable = install(staged, executable.parent, worker.root / "backups" / request["job"], update_root=worker.root)
        worker.status("installed", "CleanCAD was updated successfully.")
    except Exception as error:
        worker.status("error", str(error))
    # No script/bridge/recovery-suppression arguments are replayed. Normal session recovery restores open work.
    environment = os.environ.copy()
    for name in list(environment):
        if name in ("PYTHONPATH", "PYTHONHOME", "CLEANCAD_PACKAGE_DIR"):
            environment.pop(name, None)
    subprocess.Popen([str(executable)], cwd=executable.parent, env=environment,
                     creationflags=(subprocess.DETACHED_PROCESS | subprocess.CREATE_NEW_PROCESS_GROUP) if os.name == "nt" else 0,
                     start_new_session=os.name != "nt", stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def main(request_path):
    worker = None
    try:
        request = json.loads(Path(request_path).read_text(encoding="utf-8"))
        worker = Worker(request)
        with exclusive(worker.root):
            atomic_json(worker.root / 'active.json', {'status': str(worker.status_path)})
            if request["operation"] == "check":
                worker.check()
            elif request["operation"] == "prepare":
                worker.prepare()
            elif request["operation"] == "prepare_source":
                worker.prepare_source()
            elif request["operation"] == "apply":
                apply(worker)
            else:
                raise RuntimeError("Unknown updater operation")
        return 0
    except Exception as error:
        if worker:
            worker.status("error", str(error))
        return 1


def self_test():
    import cleancad as cc
    import numpy
    import encodings
    import ssl
    home = Path(sys.prefix).resolve()
    portable = (home.parent / 'update-install.json').is_file() and home.name == 'python'
    if portable:
        for module in (numpy, encodings, ssl):
            if not Path(module.__file__).resolve().is_relative_to(home):
                raise RuntimeError('The prepared application loaded Python dependencies outside its bundle')
    design = cc.Design("Update verification")
    sketch = design.sketch("base", "XY")
    sketch.rect_center((0, 0), 10, 10)
    design.extrude("block", sketch, 2)
    if abs(design.volume() - 200) > 1e-4:
        raise RuntimeError("The prepared application failed its modeling check")
    print(json.dumps(dict(ok=True, portable=portable, python_home=str(home), numpy=numpy.__version__, volume=design.volume())), flush=True)
    return 0

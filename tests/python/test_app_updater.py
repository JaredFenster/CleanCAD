"""Updater failures must never damage an installation or the user's working tree."""
import errno
import json
import os
from pathlib import Path
import subprocess
import sys

import pytest
from cleancad import _updater as u


def package(path, files=None):
    path.mkdir(parents=True)
    files = files or {"cleancad.exe": b"new application", "py/cleancad/new.py": b"new module"}
    for name, content in files.items():
        file = path / name
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_bytes(content)
    u.atomic_json(path / "update-manifest.json", {"executable": "cleancad.exe", "files": {n: u.digest(path / n) for n in files}})
    return path


def worker(tmp_path, operation="prepare"):
    root = tmp_path / "updates"
    target = tmp_path / "installation"
    target.mkdir(exist_ok=True)
    (target / "cleancad.exe").write_bytes(b"old application")
    return u.Worker(dict(operation=operation, root=str(root), status=str(root / "status.json"), job="test",
                         revision="a" * 40, config={"source": str(tmp_path / "source"), "build": str(tmp_path / "build"),
                         "revision": "b" * 40, "cmake": "cmake", "executable": str(target / "cleancad.exe")}))


def test_install_preserves_unlisted_files_and_backs_up(tmp_path):
    staged = package(tmp_path / "staged")
    target = tmp_path / "target"
    target.mkdir()
    (target / "cleancad.exe").write_bytes(b"old")
    (target / "personal.ccd").write_bytes(b"personal model")
    backup = tmp_path / "backup"
    assert u.install(staged, target, backup) == target / "cleancad.exe"
    assert (target / "cleancad.exe").read_bytes() == b"new application"
    assert (backup / "cleancad.exe").read_bytes() == b"old"
    assert (target / "personal.ccd").read_bytes() == b"personal model"


@pytest.mark.parametrize("separate_backup_volume", [False, True])
def test_partial_install_rolls_back_all_written_files(tmp_path, monkeypatch, separate_backup_volume):
    staged = package(tmp_path / "staged", {"cleancad.exe": b"new", "added.py": b"added", "blocked.dll": b"locked"})
    target = tmp_path / "target"
    target.mkdir()
    (target / "cleancad.exe").write_bytes(b"original")
    backup = tmp_path / "backup"
    replace = os.replace

    def fail(source, destination):
        if Path(destination).name == "blocked.dll":
            raise PermissionError("file in use")
        if separate_backup_volume and Path(source).is_relative_to(backup):
            raise OSError(errno.EXDEV, "Cannot rename between backup and installation volumes")
        replace(source, destination)

    monkeypatch.setattr(os, "replace", fail)
    with pytest.raises(PermissionError):
        u.install(staged, target, backup)
    assert (target / "cleancad.exe").read_bytes() == b"original"
    assert not (target / "added.py").exists()
    assert (backup / "cleancad.exe").read_bytes() == b"original"
    assert sorted(p.name for p in target.iterdir()) == ["cleancad.exe"]


def test_corrupt_download_cannot_touch_installation(tmp_path):
    staged = package(tmp_path / "staged")
    (staged / "cleancad.exe").write_bytes(b"corrupted")
    target = tmp_path / "target"
    target.mkdir()
    (target / "cleancad.exe").write_bytes(b"original")
    with pytest.raises(RuntimeError, match="integrity"):
        u.install(staged, target, tmp_path / "backup")
    assert (target / "cleancad.exe").read_bytes() == b"original"
    assert not (tmp_path / "backup").exists()


@pytest.mark.parametrize("name", ["../outside", "/absolute", "C:/Windows/file", "file:stream", "nested/../../escape", "folder\\escape"])
def test_manifest_paths_cannot_escape(tmp_path, name):
    staged = package(tmp_path / "staged")
    u.atomic_json(staged / "update-manifest.json", {"executable": name, "files": {name: "0" * 64}})
    with pytest.raises(RuntimeError):
        u.verify_package(staged)


def test_manifest_requires_executable(tmp_path):
    staged = package(tmp_path / "staged")
    u.atomic_json(staged / "update-manifest.json", {"executable": "missing.exe", "files": {"file": "hash"}})
    with pytest.raises(RuntimeError, match="Incomplete"):
        u.verify_package(staged)


def test_worker_lock_prevents_two_installs(tmp_path):
    with u.exclusive(tmp_path):
        with pytest.raises(RuntimeError, match="already preparing"):
            with u.exclusive(tmp_path):
                pass
    with u.exclusive(tmp_path):
        pass


def git(*args):
    result = subprocess.run(["git", *map(str, args)], check=True, capture_output=True)
    return result.stdout.decode().strip()


def repository(tmp_path):
    source = tmp_path / "source"
    git("init", "-b", "main", source)
    git("-C", source, "config", "user.name", "Updater Test")
    git("-C", source, "config", "user.email", "updater@example.invalid")
    (source / "tracked.txt").write_text("first")
    git("-C", source, "add", ".")
    git("-C", source, "commit", "-m", "first")
    first = git("-C", source, "rev-parse", "HEAD")
    (source / "tracked.txt").write_text("second")
    git("-C", source, "commit", "-am", "second")
    second = git("-C", source, "rev-parse", "HEAD")
    remote = tmp_path / "remote.git"
    git("clone", "--bare", source, remote)
    return source, remote, first, second


def test_check_detects_new_main_and_avoids_downgrading_developer_builds(tmp_path, monkeypatch):
    source, remote, first, second = repository(tmp_path)
    w = worker(tmp_path, "check")
    monkeypatch.setattr(w, "remote", lambda: str(remote))
    w.config["revision"] = first
    w.check_source()
    assert w.state["state"] == "available" and w.state["revision"] == second
    w.config["revision"] = second
    w.check_source()
    assert w.state["state"] == "current"
    git("--git-dir", remote, "update-ref", "refs/heads/main", first)
    w.check_source()
    assert w.state["state"] == "current"


def test_network_error_preserves_application_and_gives_retry_message(tmp_path, monkeypatch):
    w = worker(tmp_path, "check")
    monkeypatch.setattr(subprocess, "run", lambda *a, **kw: subprocess.CompletedProcess(a, 128, b"", b"network unavailable"))
    with pytest.raises(RuntimeError, match="connection and Git credentials"):
        w.check_source()
    assert Path(w.config["executable"]).read_bytes() == b"old application"


def test_untrusted_remote_is_not_used(tmp_path, monkeypatch):
    w = worker(tmp_path)
    monkeypatch.setattr(w, "git_output", lambda *a: "https://example.invalid/other/project.git")
    with pytest.raises(RuntimeError, match="only available"):
        w.remote()


def test_fresh_checkout_isolated_and_ready_only_after_verification(tmp_path, monkeypatch):
    usage = u.shutil.disk_usage(tmp_path)
    monkeypatch.setattr(u.shutil, 'disk_usage', lambda path: type(usage)(100 * 1024**3, 0, 100 * 1024**3))
    source, remote, first, second = repository(tmp_path)
    (source / "tracked.txt").write_text("user's unsaved source edit")
    w = worker(tmp_path)
    w.request["revision"] = second
    monkeypatch.setattr(w, "remote", lambda: str(remote))
    monkeypatch.setattr(u, "build_arguments", lambda *a: ["fake-cmake"])
    monkeypatch.setattr(u, "package_runtime", lambda build, source, staged, config: package(staged))
    original = w.run
    verified = []

    def run(args, **kw):
        if args[0] == "git":
            return original(args, **kw)
        if "--self-test" in args:
            assert w.state["state"] != "ready"
            verified.append(True)

    monkeypatch.setattr(w, "run", run)
    w.prepare_source()
    assert verified and w.state["state"] == "ready"
    assert (source / "tracked.txt").read_text() == "user's unsaved source edit"
    assert git("-C", w.root / "source", "rev-parse", "HEAD") == second
    assert Path(w.config["executable"]).read_bytes() == b"old application"


def test_build_failure_never_offers_restart(tmp_path, monkeypatch):
    usage = u.shutil.disk_usage(tmp_path)
    monkeypatch.setattr(u.shutil, 'disk_usage', lambda path: type(usage)(100 * 1024**3, 0, 100 * 1024**3))
    source, remote, first, second = repository(tmp_path)
    w = worker(tmp_path)
    w.request["revision"] = second
    monkeypatch.setattr(w, "remote", lambda: str(remote))
    monkeypatch.setattr(u, "build_arguments", lambda *a: ["fake-cmake"])
    original = w.run

    def run(args, **kw):
        if args[0] == "git":
            return original(args, **kw)
        raise RuntimeError("expected build failure")

    monkeypatch.setattr(w, "run", run)
    with pytest.raises(RuntimeError, match="build failure"):
        w.prepare_source()
    assert w.state["state"] != "ready"
    assert Path(w.config["executable"]).read_bytes() == b"old application"


def test_apply_waits_for_parent_and_relaunches_without_replaying_scripts(tmp_path, monkeypatch):
    w = worker(tmp_path, "apply")
    staged = package(w.root / "versions" / "prepared")
    w.request.update(staged=str(staged), pid=123, cancel=str(w.root / "cancel"),
                     installed_hash=u.digest(w.config["executable"]))
    alive = iter([True, True, False])
    monkeypatch.setattr(u, "process_alive", lambda pid: next(alive))
    slept = []
    monkeypatch.setattr(u.time, "sleep", lambda duration: slept.append(duration))
    monkeypatch.setenv("PYTHONPATH", "old package")
    launched = []
    monkeypatch.setattr(subprocess, "Popen", lambda *args, **kw: launched.append((args, kw)))
    u.apply(w)
    assert len(slept) == 2 and w.state["state"] == "installed"
    assert Path(w.config["executable"]).read_bytes() == b"new application"
    assert launched[0][0][0] == [w.config["executable"]]
    assert "PYTHONPATH" not in launched[0][1]["env"]


def test_cancelled_restart_leaves_current_app_untouched(tmp_path, monkeypatch):
    w = worker(tmp_path, "apply")
    staged = package(w.root / "versions" / "prepared")
    cancel = w.root / "cancel"
    cancel.touch()
    w.request.update(staged=str(staged), pid=123, cancel=str(cancel))
    monkeypatch.setattr(u, "process_alive", lambda pid: True)
    u.apply(w)
    assert w.state["state"] == "ready"
    assert Path(w.config["executable"]).read_bytes() == b"old application"


def test_changed_installation_is_not_overwritten(tmp_path, monkeypatch):
    w = worker(tmp_path, "apply")
    staged = package(w.root / "versions" / "prepared")
    w.request.update(staged=str(staged), pid=123, cancel=str(w.root / "cancel"), installed_hash="0" * 64)
    monkeypatch.setattr(u, "process_alive", lambda pid: False)
    launched = []
    monkeypatch.setattr(subprocess, "Popen", lambda *args, **kw: launched.append(args))
    u.apply(w)
    assert w.state["state"] == "error" and "changed" in w.state["message"]
    assert Path(w.config["executable"]).read_bytes() == b"old application"
    assert launched  # reopen the existing version after refusing the stale update


def test_build_cache_reuses_toolchain_without_mutating_user_checkout(tmp_path):
    w = worker(tmp_path)
    build = Path(w.config["build"])
    build.mkdir()
    (build / "CMakeCache.txt").write_text("CMAKE_TOOLCHAIN_FILE:FILEPATH=/deps/vcpkg.cmake\n"
                                        "CC_PYTHON:FILEPATH=/python\nVCPKG_INSTALLED_DIR:PATH=/deps/installed\n")
    arguments = u.build_arguments(w.config, w.root / "source", w.root / "build")
    assert arguments[arguments.index("-S") + 1] == str(w.root / "source")
    assert arguments[arguments.index("-B") + 1] == str(w.root / "build")
    assert "-DVCPKG_INSTALLED_DIR=/deps/installed" in arguments


def test_preparation_refuses_low_disk_space_before_downloading(tmp_path, monkeypatch):
    w = worker(tmp_path)
    monkeypatch.setattr(w, 'remote', lambda: 'https://github.com/JaredFenster/CleanCAD.git')
    usage = u.shutil.disk_usage(tmp_path)
    monkeypatch.setattr(u.shutil, 'disk_usage', lambda path: type(usage)(usage.total, usage.total - 1024, 1024))
    with pytest.raises(RuntimeError, match='12 GB'):
        w.prepare_source()
    assert not (w.root / 'source').exists()
    assert Path(w.config['executable']).read_bytes() == b'old application'


def test_install_does_not_fill_system_drive(tmp_path, monkeypatch):
    staged = package(tmp_path / 'staged')
    target = tmp_path / 'target'
    target.mkdir()
    (target / 'cleancad.exe').write_bytes(b'original')
    usage = u.shutil.disk_usage(target)
    monkeypatch.setattr(u.shutil, 'disk_usage', lambda path: type(usage)(usage.total, usage.total - 1024, 1024))
    with pytest.raises(RuntimeError, match='free disk space'):
        u.install(staged, target, tmp_path / 'backup')
    assert (target / 'cleancad.exe').read_bytes() == b'original'
    assert not (tmp_path / 'backup').exists()


def test_compiler_temporary_files_stay_on_build_drive(tmp_path):
    w = worker(tmp_path)
    w.status('building', 'Test command')
    result = w.root / 'environment.json'
    previous = os.environ.get('TEMP')
    w.run([sys.executable, '-c', 'import json, os, sys; open(sys.argv[1], "w").write(json.dumps({k: os.environ[k] for k in ("TEMP", "TMP", "TMPDIR")}))', result])
    assert set(json.loads(result.read_text()).values()) == {str(w.root / 'temp')}
    assert os.environ.get('TEMP') == previous


def test_portable_install_retains_existing_update_volume(tmp_path):
    staged = package(tmp_path / 'staged')
    target = tmp_path / 'target'
    target.mkdir()
    root = tmp_path / 'larger-drive' / 'updates' / 'installation'
    u.install(staged, target, tmp_path / 'backup', update_root=root)
    location = json.loads((target / '.cleancad-update-location.json').read_text())
    assert location == dict(executable=str((target / 'cleancad.exe').resolve()), root=str(root.resolve()))
    assert '.cleancad-update-location.json' not in u.verify_package(target)['files']
    # A later install keeps both its cache location and the runtime's verified manifest.
    u.install(staged, target, tmp_path / 'backup-two', update_root=root)
    assert json.loads((target / '.cleancad-update-location.json').read_text()) == location


@pytest.mark.parametrize('existing_location', [False, True])
def test_location_write_failure_rolls_back_runtime(tmp_path, monkeypatch, existing_location):
    staged = package(tmp_path / 'staged')
    target = tmp_path / 'target'
    target.mkdir()
    (target / 'cleancad.exe').write_bytes(b'old runtime')
    location = target / '.cleancad-update-location.json'
    if existing_location:
        location.write_bytes(b'old location')
    replace = u.os.replace
    def fail(source, destination):
        if Path(destination) == location:
            raise PermissionError('location unavailable')
        return replace(source, destination)
    monkeypatch.setattr(u.os, 'replace', fail)
    with pytest.raises(PermissionError, match='location unavailable'):
        u.install(staged, target, tmp_path / 'backup', update_root=tmp_path / 'cache')
    assert (target / 'cleancad.exe').read_bytes() == b'old runtime'
    assert not (target / 'py/cleancad/new.py').exists()
    assert not (target / 'update-manifest.json').exists()
    assert location.read_bytes() == b'old location' if existing_location else not location.exists()


def test_runtime_cannot_supply_installation_local_location(tmp_path):
    staged = package(tmp_path / 'staged', {'cleancad.exe': b'new', '.cleancad-update-location.json': b'{}'})
    target = tmp_path / 'target'
    target.mkdir()
    with pytest.raises(RuntimeError, match='installation-local'):
        u.install(staged, target, tmp_path / 'backup', update_root=tmp_path / 'cache')
    assert not list(target.iterdir())


@pytest.mark.skipif(os.name != 'nt', reason='Windows refuses to rename over a file another process holds open')
def test_status_write_waits_out_a_reader_holding_the_file(tmp_path):
    # The app reads status files with QFile (no delete sharing) every 500 ms while the worker rewrites them.
    import threading
    path = tmp_path / 'status.json'
    u.atomic_json(path, {'state': 'building'})
    reader = path.open('rb')
    threading.Timer(.3, reader.close).start()
    u.atomic_json(path, {'state': 'verifying'})
    assert json.loads(path.read_text())['state'] == 'verifying'
    assert not list(tmp_path.glob('*.tmp-*'))


def test_status_write_retries_then_fails_without_leaving_temporaries(tmp_path, monkeypatch):
    real, calls = os.replace, []

    def flaky(src, dst):
        calls.append(dst)
        if len(calls) < 3:
            raise PermissionError(errno.EACCES, 'Access is denied')
        real(src, dst)
    monkeypatch.setattr(u.time, 'sleep', lambda s: None)
    monkeypatch.setattr(os, 'replace', flaky)
    u.atomic_json(tmp_path / 'a.json', {'ok': 1})
    assert json.loads((tmp_path / 'a.json').read_text()) == {'ok': 1} and len(calls) == 3

    def denied(src, dst):
        raise PermissionError(errno.EACCES, 'Access is denied')
    monkeypatch.setattr(os, 'replace', denied)
    with pytest.raises(PermissionError):
        u.atomic_json(tmp_path / 'b.json', {'ok': 2}, attempts=3)
    assert not list(tmp_path.glob('*.tmp-*'))


def test_missed_heartbeat_does_not_fail_the_step(tmp_path, monkeypatch):
    w = worker(tmp_path)
    w.status('building', 'Test command')
    real = u.atomic_json

    def busy(path, value, **kw):
        if Path(path) == w.status_path:
            raise PermissionError(errno.EACCES, 'Access is denied')
        real(path, value, **kw)
    monkeypatch.setattr(u, 'atomic_json', busy)
    w.run([sys.executable, '-c', 'import time; time.sleep(1.2)'])


def test_a_failed_wait_never_leaves_the_command_running(tmp_path, monkeypatch):
    # The orphaned build of a failed job kept .ninja_log open; the retry's configure then failed.
    w = worker(tmp_path)
    w.status('building', 'Test command')
    pid_file = w.root / 'child.pid'

    def broken():
        if pid_file.exists():
            raise RuntimeError('status write failed')
    monkeypatch.setattr(w, 'heartbeat', broken)
    with pytest.raises(RuntimeError, match='status write failed'):
        w.run([sys.executable, '-c', 'import os, sys, time; open(sys.argv[1], "w").write(str(os.getpid())); time.sleep(120)',
               pid_file])
    assert not u.process_alive(int(pid_file.read_text()))

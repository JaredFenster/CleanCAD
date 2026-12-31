"""Real local Git operations against small generated CleanCAD designs. No network or user repositories."""
from pathlib import Path
import shutil
import subprocess

import pytest

import cleancad as cc
from cleancad import _git_panel as panel

pytestmark = pytest.mark.skipif(not shutil.which("git"), reason="requires Git")


def git(root, *args):
    return subprocess.check_output(["git", *map(str, args)], cwd=root, stderr=subprocess.STDOUT)


def configure(root):
    git(root, "config", "user.name", "CleanCAD Test")
    git(root, "config", "user.email", "test@example.invalid")
    git(root, "config", "commit.gpgsign", "false")


def run(root, action, **kwargs):
    input = {"action": action, **kwargs}
    if action not in ("init", "status", "compare"):
        input.setdefault("snapshot", panel.status(root)["snapshot"])
    return panel.operate(root, input, root.parent)


@pytest.fixture
def repo(tmp_path):
    root = tmp_path / "Test project"
    plate = cc.Design("Plate", show=False)
    plate.param("width", "20 mm")
    plate.box("Base", "width", 10, 3)
    plate.save(tmp_path / "Plate.ccd")
    plate.portable_copy(root, git_project=True)
    assert not run(root, "status")["initialized"]
    run(root, "init")
    configure(root)
    rows = run(root, "status")["changes"]
    run(root, "stage", paths=[row["path"] for row in rows])
    run(root, "commit", message="Make the plate")
    return root


def resize(root, width):
    p = cc.open(root / "parts/Plate.ccd", show=False)
    p.set(width=f"{width} mm")
    p.save(p.path)


def test_stage_unstage_validation_snapshot_and_comparison(repo):
    path = "parts/Plate.ccd"
    resize(repo, 30)
    state = run(repo, "status")
    assert state["changes"][0]["work"] == "M"
    assert run(repo, "stage", paths=[path])["changes"][0]["index"] == "M"
    with pytest.raises(ValueError, match="changed"):
        run(repo, "commit", snapshot=state["snapshot"], message="Stale view")
    assert run(repo, "unstage", paths=[path])["changes"][0]["index"] == "."
    run(repo, "stage", paths=[path])
    resize(repo, 40)
    result = run(repo, "commit", message="Increase width")
    assert len(result["history"]) == 2 and result["changes"][0]["work"] == "M"
    out = run(repo, "compare", history=True, before=state["head"], after=result["head"])
    assert out["paths"] == [path]
    assert cc.open(repo.parent / "before.ccd", show=False).params["width"] == 20
    assert cc.open(repo.parent / "after.ccd", show=False).params["width"] == 30
    (repo / path).rename(repo / "missing")
    run(repo, "stage", paths=[path])
    with pytest.raises(ValueError, match="missing or invalid design"):
        run(repo, "commit", message="Broken")
    assert panel.status(repo)["head"] == result["head"]


def test_preview_reuse_and_invalidation(repo):
    path = "parts/Plate.ccd"
    initial = run(repo, "status", quick=True)
    assert initial["scanning"] and initial["designs"] == [path]
    assert not run(repo, "references")["errors"]
    resize(repo, 30)
    query = dict(path=path, before=initial["head"], after="work")
    first = run(repo, "compare", **query)
    cached = [first["before_key"], first["after_key"]]
    before, after = (repo.parent / name for name in ("before.ccd", "after.ccd"))
    assert before.is_file() and after.is_file()
    before.unlink()
    after.unlink()
    again = run(repo, "compare", cached=cached, **query)
    assert first == again and not before.exists() and not after.exists()
    # Same path, even the same mtime, different saved definition.
    import os
    import zipfile
    stamp = (repo / path).stat().st_mtime_ns
    resize(repo, 40)
    os.utime(repo / path, ns=(stamp, stamp))
    changed = run(repo, "compare", cached=cached, **query)
    assert changed["after_key"] != first["after_key"]
    assert not before.exists() and cc.open(after, show=False).params["width"] == 40
    after.unlink()
    with zipfile.ZipFile(repo / path) as archive:
        version = panel.design_version(archive.read("design.json"))
    match = run(repo, "compare", cached=cached, versions=[version], **query)
    assert match["after_version"] == version and not after.exists()
    run(repo, "stage", paths=[path])
    staged = run(repo, "compare", path=path, before="index", after="work")
    resize(repo, 50)
    run(repo, "stage", paths=[path])
    restaged = run(repo, "compare", path=path, before="index", after="work",
                   cached=[staged["before_key"], staged["after_key"]])
    assert restaged["before_key"] != staged["before_key"]
    assert cc.open(before, show=False).params["width"] == 50


def test_local_remote_fast_forward_and_branch_guard(repo):
    remote = repo.parent / "remote.git"
    git(repo.parent, "init", "--bare", "-b", "main", remote)
    git(repo, "remote", "add", "origin", remote)
    target = dict(remote="origin", destination="main")
    updates = []
    def report(phase, percent):
        updates.append((phase, percent))
    sent = panel.operate(repo, dict(action="push", snapshot=panel.status(repo)["snapshot"], **target), repo.parent, report)
    assert sent["upstream"] == "origin/main" and sent["push_outcome"] == "pushed"
    assert updates[0] == ("connect", -1) and updates[-1] == ("refresh", -1)
    assert ("ack", -1) in updates
    assert run(repo, "push", **target)["push_outcome"] == "current"
    other = repo.parent / "second"
    git(repo.parent, "clone", remote, other)
    configure(other)
    resize(other, 28)
    run(other, "stage", paths=["parts/Plate.ccd"])
    newer = run(other, "commit", message="Widen plate")["head"]
    run(other, "push", **target)
    assert run(repo, "pull", **target)["head"] == newer
    assert run(repo, "branch", branch="alternate")["branch"] == "alternate"
    resize(repo, 29)
    with pytest.raises(ValueError, match="working changes"):
        run(repo, "switch", branch="main")
    with pytest.raises(ValueError, match="working changes"):
        run(repo, "pull", **target)
    with pytest.raises(ValueError):
        run(repo, "branch", branch="--invalid")


def test_staged_edits_remain_local_until_committed(repo):
    remote = repo.parent / "origin.git"
    git(repo.parent, "init", "--bare", "-b", "main", remote)
    git(repo, "remote", "add", "origin", remote)
    target = dict(remote="origin", destination="main")
    head = run(repo, "push", **target)["head"]
    resize(repo, 31)
    run(repo, "stage", paths=["parts/Plate.ccd"])
    state = run(repo, "push", **target)
    assert state["push_outcome"] == "current" and state["counts"] == "+0 -0"
    assert state["changes"][0]["index"] == "M"
    assert git(remote, "rev-parse", "main").decode().strip() == head
    edits = []
    committed = panel.operate(repo, dict(action="commit", message="New width", snapshot=state["snapshot"]),
                              repo.parent, lambda phase, value: edits.append((phase, value)))
    assert ("check", 100) in edits and edits[-1] == ("commit", -1)
    assert committed["counts"] == "+1 -0"
    assert run(repo, "push", **target)["push_outcome"] == "pushed"
    assert git(remote, "rev-parse", "main").decode().strip() == committed["head"]
    git(repo, "remote", "set-url", "origin", repo.parent / "missing.git")
    with pytest.raises(ValueError, match="Push failed"):
        run(repo, "push", **target)


def test_progress_percentages_are_per_phase():
    assert panel.push_progress("Counting objects:  47% (7/15)") == ("count", 47)
    assert panel.push_progress("Compressing objects: 100% (5/5), done.") == ("compress", 100)
    assert panel.push_progress("Writing objects:  21% (4/19), 2.13 MiB") == ("upload", 21)
    assert panel.push_progress("Writing objects: 100% (19/19)") == ("ack", -1)
    assert panel.push_progress("remote: Resolving deltas:  55% (11/20)") == ("resolve", 55)
    assert panel.push_progress("remote: hook message") is None
    assert panel.push_progress("Writing objects: 125%") is None


@pytest.mark.parametrize("side,width", [("ours", 24), ("theirs", 30)])
def test_compare_and_resolve_binary_conflict(repo, side, width):
    path = "parts/Plate.ccd"
    run(repo, "branch", branch="alternative")
    resize(repo, 30)
    run(repo, "stage", paths=[path])
    run(repo, "commit", message="Alternative")
    run(repo, "switch", branch="main")
    resize(repo, 24)
    run(repo, "stage", paths=[path])
    run(repo, "commit", message="Main")
    with pytest.raises(subprocess.CalledProcessError):
        git(repo, "merge", "alternative")
    assert run(repo, "status")["changes"][0]["conflict"]
    run(repo, "compare", path=path, before="ours", after="theirs")
    assert cc.open(repo.parent / "before.ccd", show=False).params["width"] == 24
    assert cc.open(repo.parent / "after.ccd", show=False).params["width"] == 30
    resize(repo, 31)
    with pytest.raises(ValueError, match="separate edits"):
        run(repo, "theirs", paths=[path])
    shutil.copyfile(repo.parent / "before.ccd", repo / path)
    resolved = run(repo, side, paths=[path])
    assert resolved["merging"]
    assert bool(resolved["changes"]) == (side == "theirs")
    assert cc.open(repo / path, show=False).params["width"] == width
    committed = run(repo, "commit", message="Resolve")
    assert not committed["changes"] and not committed["merging"]


def test_nested_folder_and_literal_paths(repo):
    sub = repo / "nested"
    cc.open(repo / "parts/Plate.ccd", show=False).portable_copy(sub, git_project=True)
    assert not run(sub, "status")["initialized"]
    with pytest.raises(ValueError, match="Initialize"):
        run(sub, "compare", before="index", after="work", path="parts/Plate.ccd")
    with pytest.raises(ValueError, match="Invalid project path"):
        run(repo, "compare", path="../outside.ccd", before="index", after="work")
    (repo / "[plate].txt").write_text("notes")
    (repo / "p.txt").write_text("other")
    run(repo, "stage", paths=["[plate].txt"])
    assert git(repo, "diff", "--cached", "--name-only").strip() == b"[plate].txt"

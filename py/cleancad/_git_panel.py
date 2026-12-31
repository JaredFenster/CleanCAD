"""One Git panel operation in a private CleanCAD worker. All paths are relative to the manifest."""
from collections import deque
import hashlib
import io
import json
import os
from pathlib import Path
import re
import subprocess
import threading
import zipfile

from ._git_project import MANIFEST, check, design_version, inspect_project, working_paths
from ._updater import git_environment


def git(root, *args, allow_failure=False):
    result = subprocess.run(["git", "--literal-pathspecs", *args], cwd=root, stdin=subprocess.DEVNULL,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120,
                            creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
    if result.returncode:
        if allow_failure:
            return None
        message = (result.stderr or result.stdout).decode("utf-8", "replace").strip()
        raise ValueError(re.sub(r"(https?://)[^/\s]+@", r"\1", message)[-1600:] or "Git operation failed.")
    return result.stdout


def push_progress(line):
    # Git reports percentages per phase, not for the whole push. A full pack
    # still needs acknowledgement from the server.
    match = re.match(r"^(?:remote:\s*)?(Counting objects|Compressing objects|Writing objects|Resolving deltas):\s*(\d+)%", line)
    if not match or int(match[2]) > 100:
        return None
    phase = {"Counting objects": "count", "Compressing objects": "compress",
             "Writing objects": "upload", "Resolving deltas": "resolve"}[match[1]]
    percent = int(match[2])
    return ("ack", -1) if percent == 100 and phase in ("upload", "resolve") else (phase, percent)


def push_branch(root, remote, source, destination, progress):
    # Drain Git's CR-delimited progress independently of porcelain stdout. Never
    # forward raw URLs, hook output or remote messages to the progress display.
    errors = deque(maxlen=12)
    read_fd, write_fd = os.pipe()

    def read_progress():
        with os.fdopen(read_fd, encoding="utf-8", errors="replace") as lines:
            for line in lines:
                step = push_progress(line)
                if step:
                    progress(*step)
                elif line.strip():
                    errors.append(line.strip()[-1600:])

    progress("connect", -1)
    with os.fdopen(write_fd, "wb") as stream:
        reader = threading.Thread(target=read_progress, daemon=True)
        reader.start()
        try:
            result = subprocess.run(
                ["git", "--literal-pathspecs", "push", "--porcelain", "--progress", "--set-upstream",
                 remote, f"refs/heads/{source}:refs/heads/{destination}"],
                cwd=root, env=dict(os.environ, LC_ALL="C"), stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE, stderr=stream, timeout=600,
                creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
        except subprocess.TimeoutExpired as exc:
            raise ValueError("Push timed out. Check the remote before retrying.") from exc
    reader.join(timeout=2)
    if result.returncode:
        message = "\n".join(errors) or result.stdout.decode("utf-8", "replace").strip()
        detail = re.sub(r"(https?://)[^/\s]+@", r"\1", message)[-1600:]
        raise ValueError("Push failed. " + detail)
    flags = [line[:1] for line in result.stdout.splitlines() if line[1:2] == b"\t"]
    progress("refresh", -1)
    return "current" if flags and all(flag == b"=" for flag in flags) else "pushed"


def project_path(root, path):
    if not path or "\\" in path or ":" in path or any(
            part.lower() in ("", ".", "..", ".git") for part in path.split("/")):
        raise ValueError(f"Invalid project path {path!r}")
    file = root / path
    if file.is_symlink() or not file.resolve().is_relative_to(root):
        raise ValueError(f"Expected a file inside the project: {path}")
    return file


def is_design(name):
    return name.lower().endswith((".ccd", ".cca"))


def repository(root):
    # Never let Git walk up to an enclosing source checkout.
    if not (root / ".git").exists():
        return False
    top = Path(git(root, "rev-parse", "--show-toplevel").decode().strip()).resolve()
    if top != root:
        raise ValueError("Open a project with its own Git repository at the manifest.")
    return True


def status(root):
    raw = git(root, "status", "--porcelain=v2", "-z", "--branch", "--no-renames", "--untracked-files=all")
    headers, changes = {}, []
    for row in raw.decode().split("\0"):
        if row.startswith("# "):
            key, _, value = row[2:].partition(" ")
            headers[key] = value
        elif row.startswith("? "):
            changes.append(dict(path=row[2:], index=".", work="?"))
        elif row.startswith(("1 ", "u ")):
            conflict = row.startswith("u ")
            fields = row.split(" ", 10 if conflict else 8)
            xy, path = fields[1], fields[-1]
            changes.append(dict(path=path, index=xy[0], work=xy[1], conflict=conflict))
    head = headers["branch.oid"]
    branch = headers["branch.head"]
    index = git(root, "ls-files", "--stage", "-z")
    return dict(head="" if head == "(initial)" else head, branch=branch,
                upstream=headers.get("branch.upstream", ""), counts=headers.get("branch.ab", ""),
                changes=changes, snapshot=hashlib.sha256(raw + index).hexdigest())


def overview(root, quick=False):
    # Let the panel select a design before decompressing the entire project. The
    # reference scan has its own worker. Staging checks still read the full index.
    if quick:
        report = dict(designs=sorted(name for name, _ in working_paths(root) if is_design(name)),
                      edges=[], errors=[], scanning=True)
    else:
        report = inspect_project(root)
    if not repository(root):
        return dict(report, initialized=False)
    report.update(status(root), initialized=True)
    report["merging"] = (root / git(root, "rev-parse", "--git-path", "MERGE_HEAD").decode().strip()).is_file()
    refs = git(root, "for-each-ref", "--format=%(refname:short)%00%(upstream:remotename)%00%(upstream:remoteref)",
               "refs/heads").decode().splitlines()
    report["branches"] = []
    report["remote"] = ""
    for row in refs:
        name, remote, target = row.split("\0")
        report["branches"].append(name)
        if name == report["branch"] and remote and remote != ".":
            report.update(remote=remote, destination=target.removeprefix("refs/heads/"))
    remotes = git(root, "remote").decode().splitlines()
    if not report["remote"] and "origin" in remotes:
        report.update(remote="origin", destination=report["branch"])
    history = []
    if report["head"]:
        log = git(root, "log", "--first-parent", "-30", "-z", "--format=%H%x00%P%x00%an%x00%as%x00%s")
        fields = log.decode("utf-8", "replace").split("\0")
        for start in range(0, len(fields) - 1, 5):
            oid, parents, author, date, subject = fields[start:start+5]
            history.append(dict(oid=oid, parent=parents.partition(" ")[0], author=author, date=date, subject=subject))
    report["history"] = history
    return report


def revision(value):
    if not re.fullmatch(r"[0-9a-f]{40}|[0-9a-f]{64}", value):
        raise ValueError("Choose a commit from history.")
    return value


def compare(root, request, folder):
    # Materialize only the two selected blobs. No checkout, staged change or document reservation.
    left, right = request["before"], request["after"]
    path = request.get("path", "")
    result = {}
    if request.get("history"):
        names = (git(root, "diff", "--no-renames", "--name-only", "-z", revision(left), revision(right), "--")
                 if left else git(root, "ls-tree", "-r", "--name-only", "-z", revision(right)))
        result["paths"] = [f for f in names.decode().split("\0") if is_design(f)]
        if not result["paths"]:
            return dict(result, path="")
        if path not in result["paths"]:
            path = result["paths"][0]
    file = project_path(root, path)
    if not is_design(path):
        raise ValueError("Select a part or assembly to preview.")
    cached = set(request.get("cached", ()))
    versions = set(request.get("versions", ()))
    # Immutable Git blobs can be reused across branches, index changes and
    # commits. Never use a branch, a path, an mtime or the word "index" as a key.
    for side, ref in (("before", left), ("after", right)):
        if not ref:
            continue
        data = None
        if ref == "work":
            if not file.is_file():
                continue
            data = file.read_bytes()
            key = "work-" + hashlib.sha256(data).hexdigest()
        else:
            stage = {"index": ":0", "ours": ":2", "theirs": ":3"}.get(ref)
            spec = (stage or revision(ref)) + ":" + path
            oid = git(root, "rev-parse", "--verify", "--quiet", spec, allow_failure=True)
            if not oid:
                continue
            key = revision(oid.decode("ascii").strip())
        result[side] = True
        result[side + "_key"] = key
        if key in cached:
            continue
        if data is None:
            data = git(root, "cat-file", "blob", key)
        # Only a proven match may borrow an immutable result from an open tab.
        if versions:
            with zipfile.ZipFile(io.BytesIO(data)) as archive:
                version = design_version(archive.read("design.json"))
            if version in versions:
                result[side + "_version"] = version
                continue
        (folder / (side + ".ccd")).write_bytes(data)
    if not result.get("before") and not result.get("after"):
        raise ValueError("This design is absent from both revisions.")
    return dict(result, path=path)


def operate(root, request, folder, progress=lambda phase, percent: None):
    action = request["action"]
    if not (root / MANIFEST).is_file() or (root / MANIFEST).is_symlink():
        raise ValueError("Open a design from a CleanCAD Git project.")
    if action == "init":
        if repository(root):
            raise ValueError("This project already has a repository.")
        check(root)
        git(root, "init", "-b", "main")
    if action == "references":
        return inspect_project(root)
    if action in ("status", "init"):
        return overview(root, request.get("quick", False))
    if not repository(root):
        raise ValueError("Initialize Git in this project first.")
    if action == "compare":
        return compare(root, request, folder)
    state = status(root)
    if state["snapshot"] != request.get("snapshot"):
        raise ValueError("The branch, index or file list changed. Refresh and review the project again.")
    changes = {c["path"]: c for c in state["changes"]}
    if action in ("stage", "unstage", "ours", "theirs"):
        paths = request["paths"]
        if not paths or any(p not in changes for p in paths):
            raise ValueError("Select changed files first.")
        for path in paths:
            project_path(root, path)
        if action == "stage":
            git(root, "add", "--", *paths)
        elif action == "unstage":
            if state["head"]:
                git(root, "restore", "--staged", "--", *paths)
            else:
                git(root, "rm", "--cached", "--", *paths)
        else:
            path = paths[0]
            if len(paths) != 1 or not changes[path].get("conflict") or not is_design(path):
                raise ValueError("Select one conflicted part or assembly.")
            file = project_path(root, path)
            current = file.read_bytes() if file.exists() else None
            sides = {side: git(root, "cat-file", "blob", f":{stage}:{path}", allow_failure=True)
                     for side, stage in (("ours", 2), ("theirs", 3))}
            if current not in sides.values() or sides[action] is None:
                raise ValueError("The working file has separate edits or the chosen revision was deleted. Resolve manually.")
            git(root, "restore", "--worktree", "--" + action, "--", path)
            git(root, "add", "--", path)
    elif action in ("commit", "validate"):
        progress("check", -1)
        check(root, staged=True, progress=lambda percent: progress("check", percent))
        if action == "commit":
            progress("commit", -1)
            message = request["message"].strip()
            if not message:
                raise ValueError("Enter a commit message.")
            if status(root)["snapshot"] != state["snapshot"]:
                raise ValueError("Staged files changed during validation. Refresh and review them.")
            git(root, "commit", "-m", message)
    elif action in ("branch", "switch"):
        name = request["branch"].strip()
        if not name or name.startswith("-") or git(root, "check-ref-format", "refs/heads/" + name, allow_failure=True) is None:
            raise ValueError("Enter a valid branch name.")
        if action == "switch":
            if changes:
                raise ValueError("Commit or set aside working changes before switching branches.")
            if git(root, "show-ref", "--verify", "--quiet", "refs/heads/" + name, allow_failure=True) is None:
                raise ValueError("Choose an existing local branch.")
            git(root, "switch", "--no-guess", name)
        else:
            git(root, "switch", "-c", name)
    elif action in ("pull", "push"):
        remote, destination = request["remote"], request["destination"]
        if not remote or remote.startswith("-") or state["branch"] == "(detached)":
            raise ValueError("Configure a remote and select a local branch.")
        if remote not in git(root, "remote").decode().splitlines():
            raise ValueError("The remote changed. Refresh the project.")
        if action == "pull":
            if changes:
                raise ValueError("Commit or set aside working changes before pulling.")
            git(root, "pull", "--ff-only", "--no-rebase", "--no-autostash", remote, "refs/heads/" + destination)
        else:
            outcome = push_branch(root, remote, state["branch"], destination, progress)
            try:
                return dict(overview(root, request.get("quick", False)), push_outcome=outcome)
            except Exception as exc:
                raise ValueError("Remote confirmed the push, but the local status could not refresh. Click Refresh.") from exc
    else:
        raise ValueError("Unknown Git action.")
    return overview(root, request.get("quick", False))


def main(request_file):
    folder = Path(request_file).parent
    def progress(phase, percent):
        try:
            print("cc-git", phase, percent, flush=True)
        except (OSError, ValueError):
            pass  # Loss of the progress display must not interrupt an upload.
    try:
        request = json.loads(Path(request_file).read_bytes())
        os.environ.update(git_environment(), GIT_LITERAL_PATHSPECS="1", GIT_OPTIONAL_LOCKS="0")
        for key in ("GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_COMMON_DIR", "GIT_OBJECT_DIRECTORY"):
            os.environ.pop(key, None)
        result = operate(Path(request["root"]).resolve(strict=True), request, folder, progress)
    except Exception as exc:
        result = dict(error=str(exc))
    (folder / "result.json").write_text(json.dumps(result), encoding="utf-8")
    return 0

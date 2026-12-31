#!/usr/bin/env python3
"""Check a CleanCAD Git project or render a native design for git diff. Python standard library only."""
import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import posixpath
import subprocess
import sys
import zipfile


MANIFEST = "cleancad.project.json"
LOCAL = {".git", ".versions", ".thumbnails"}


def relevant(name):
    return name == MANIFEST or name.lower().endswith((".ccd", ".cca"))


def working_paths(root):
    for folder, dirs, files in os.walk(root):
        dirs[:] = [d for d in dirs if d not in LOCAL and not (Path(folder) / d).is_symlink()]
        for filename in files:
            path = Path(folder) / filename
            name = path.relative_to(root).as_posix()
            if relevant(name):
                if path.is_symlink() or not path.is_file() or not path.resolve().is_relative_to(root):
                    raise ValueError(f"{name}: expected a regular project file")
                yield name, path


def working_files(root):
    for name, path in working_paths(root):
        yield name, path.read_bytes()


def staged_files(root, progress=None):
    # Read exactly the blobs in the index, including unchanged parents of staged parts.
    # Asking Git by object ID also handles file names with spaces, tabs and non-ASCII characters.
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    result = subprocess.run(["git", "ls-files", "--stage", "-z", "--", "."], cwd=root,
                            stdout=subprocess.PIPE, creationflags=flags, check=True)
    rows = result.stdout.split(b"\0")
    total = sum(bool(row) and relevant(row.split(b"\t", 1)[1].decode("utf-8")) for row in rows) if progress else 0
    processed = 0
    with subprocess.Popen(["git", "cat-file", "--batch"], cwd=root, stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, creationflags=flags) as git:
        for row in rows:
            if not row:
                continue
            header, path = row.split(b"\t", 1)
            name = path.decode("utf-8")
            mode, oid, stage = header.split()
            if stage != b"0":
                raise ValueError(f"{name}: resolve the Git conflict first")
            if LOCAL.intersection(name.split("/")):
                raise ValueError(f"{name}: remove local history and thumbnails from the index")
            if not relevant(name):
                continue
            if mode not in (b"100644", b"100755"):
                raise ValueError(f"{name}: expected a regular staged file")
            git.stdin.write(oid + b"\n")
            git.stdin.flush()
            info = git.stdout.readline().split()
            if len(info) != 3 or info[1] != b"blob":
                raise ValueError(f"{name}: cannot read staged blob")
            data = git.stdout.read(int(info[2]))
            if git.stdout.read(1) != b"\n":
                raise ValueError(f"{name}: incomplete staged blob")
            yield name, data
            if progress and total:
                processed += 1
                progress(processed * 100 // total)


def design_version(text):
    # Match Project.cpp::designVersion, including CleanCAD's initial value. Hash the exact JSON bytes.
    # Only the standalone command-line checker needs the Python loop.
    if __package__:
        from . import _native
        if hasattr(_native, "design_version"):
            return _native.design_version(text)
    h = 1469598103934665603
    for b in text:
        h = ((h ^ b) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return f"d{h:016x}"


def links(design):
    extras = design.get("extras", {})
    versions = extras.get("reference_versions", {})
    for feature in design["features"]:
        data = feature["data"]
        if feature["type"] in ("external_design", "derive") and data.get("source"):
            expected = () if data.get("pinned") else (data.get("version"), versions.get(feature["id"]))
            yield data, expected
        if feature["type"] == "sketch" and data.get("from_assembly"):
            yield data["from_assembly"], ()
    for source in extras.get("flexible_sources", {}).values():
        yield source, ()


def target(owner, path):
    if not isinstance(path, str) or not path or "\\" in path or ":" in path or path.startswith("/"):
        raise ValueError(f"expected a relative path, got {path!r}")
    name = posixpath.normpath(posixpath.join(posixpath.dirname(owner), path))
    if name == ".." or name.startswith("../") or LOCAL.intersection(name.split("/")):
        raise ValueError(f"link leaves the project or uses local history: {path}")
    return name


def inspect_project(root, staged=False, progress=None):
    versions, refs, errors, paths = {}, [], [], {}
    root = Path(root).resolve(strict=True)
    for name, data in (staged_files(root, progress) if staged else working_files(root)):
        try:
            other = paths.setdefault(name.casefold(), name)
            if other != name:
                errors.append(f"{name}: conflicts with {other} on a case-insensitive file system")
            if name == MANIFEST:
                manifest = json.loads(data)
                if manifest["format"] != "cleancad-git" or manifest["version"] != 1:
                    raise ValueError("unsupported CleanCAD Git project")
                if not isinstance(manifest["entries"], list) or not manifest["entries"]:
                    raise ValueError("expected at least one entry design")
                for entry in manifest["entries"]:
                    refs.append((name, target(name, entry), (), "entry"))
                continue
            with zipfile.ZipFile(io.BytesIO(data)) as archive:
                if archive.namelist() != ["design.json"]:
                    raise ValueError("expected only design.json, save again with Git project support")
                text = archive.read("design.json")
            design = json.loads(text)
            kind = "assembly" if name.lower().endswith(".cca") else "part"
            if design["format"] != "cleancad/1" or design.get("kind", "part") != kind:
                raise ValueError(f"expected a CleanCAD {kind}")
            for link, expected in links(design):
                if link["source"] != link.get("relative"):
                    raise ValueError(f"non-portable link to {link['source']!r}")
                kind = "pinned" if link.get("pinned") else "current" if expected else "linked"
                refs.append((name, target(name, link["source"]), expected, kind))
            versions[name] = design_version(text)
        except (KeyError, TypeError, AttributeError, ValueError, zipfile.BadZipFile, RuntimeError) as exc:
            errors.append(f"{name}: {exc}")
    if MANIFEST not in paths.values():
        errors.append(f"missing {MANIFEST}")
    edges = []
    for owner, source, expected, state in refs:
        if source not in versions:
            state = "missing"
            errors.append(f"{owner}: missing or invalid design {source}")
        elif expected and versions[source] not in expected:
            state = "stale"
            errors.append(f"{owner}: stale link to {source} (Update All, save and stage the affected designs)")
        edges.append(dict(owner=owner, path=source, state=state))
    return dict(designs=sorted(versions), edges=edges, errors=sorted(errors))


def check(root, staged=False, progress=None):
    report = inspect_project(root, staged, progress)
    errors = report["errors"]
    if errors:
        raise ValueError("\n".join(errors))
    return len(report["designs"])


def compact(value):
    """Keep feature order and parameters readable. Replace large embedded payloads with content fingerprints."""
    if isinstance(value, str) and len(value) > 256:
        return f"<{len(value)} characters, sha256 {hashlib.sha256(value.encode()).hexdigest()}>"
    if isinstance(value, list):
        return [compact(v) for v in value]
    if isinstance(value, dict):
        return {k: compact(v) for k, v in value.items()}
    return value


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    validate = commands.add_parser("check", help="validate saved designs and references")
    validate.add_argument("folder", nargs="?", default=".")
    validate.add_argument("--staged", action="store_true", help="read the Git index instead of the working directory")
    diff = commands.add_parser("textconv", help="render a native design for Git's textconv driver")
    diff.add_argument("file")
    args = parser.parse_args()
    try:
        if args.command == "check":
            count = check(args.folder, args.staged)
            print(f"Checked {count} CleanCAD designs in the {'Git index' if args.staged else 'working directory'}.")
        else:
            with zipfile.ZipFile(args.file) as archive:
                design = json.loads(archive.read("design.json"))
            print(json.dumps(compact(design), indent=2, sort_keys=True))
    except (ValueError, OSError, subprocess.CalledProcessError, KeyError, zipfile.BadZipFile, RuntimeError) as exc:
        print(exc, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

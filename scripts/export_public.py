#!/usr/bin/env python3
"""Export the current source tree without Git history, ignored files, or private-name matches.

The destination must not exist. Tracked and non-ignored new files are included, so local
changes can be reviewed before committing. Repeat --forbid for private identifiers.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def source_files(root):
    result = subprocess.check_output(['git', 'ls-files', '--cached', '--others', '--exclude-standard', '-z'], cwd=root)
    paths = []
    for name in sorted({raw.decode('utf-8') for raw in result.split(b'\0') if raw}):
        path = root / name
        if path.is_symlink():
            raise ValueError('Resolve source symlinks before export: ' + name)
        if not path.exists():  # a tracked deletion in the current working tree
            continue
        if not path.is_file() or not path.resolve().is_relative_to(root.resolve()):
            raise ValueError('Not an ordinary source file: ' + name)
        if any(part == '.git' for part in path.relative_to(root).parts):
            raise ValueError('Git metadata cannot be exported')
        paths.append((name, path))
    return paths


def export(root, output, forbidden):
    root, output = Path(root).resolve(), Path(output).resolve()
    if output.exists() or output == root or root.is_relative_to(output):
        raise ValueError('Choose a new output directory outside the source files')
    if not forbidden or any(not value.strip() for value in forbidden):
        raise ValueError('Supply at least one non-empty private identifier with --forbid')
    patterns = [value.lower().encode(encoding) for value in forbidden
                for encoding in ('utf-8', 'utf-16-le', 'utf-16-be')]
    files = source_files(root)
    manifest = {}
    # Check every byte before creating the destination. Names and binary metadata count too.
    for name, path in files:
        data = path.read_bytes()
        if any(pattern in data.lower() for pattern in patterns) or any(value.lower() in name.lower() for value in forbidden):
            raise ValueError('Private identifier found in ' + name)
        manifest[name] = hashlib.sha256(data).hexdigest()
    if '.public-source.json' in manifest:
        raise ValueError('Reserved export manifest already exists in the source')
    output.mkdir(parents=True)
    for name, path in files:
        target = output / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, target)
        if hashlib.sha256(target.read_bytes()).hexdigest() != manifest[name]:
            raise RuntimeError('Source changed during export; discard this export and try again: ' + name)
    (output / '.public-source.json').write_text(json.dumps({'format': 1, 'files': manifest}, indent=2) + '\n', encoding='utf-8')
    return len(files)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--forbid', required=True, action='append', help='Private identifier to reject, case-insensitively')
    args = parser.parse_args()
    try:
        count = export(ROOT, args.output, args.forbid)
    except (ValueError, RuntimeError) as error:
        parser.exit(1, str(error) + '\n')
    print(f'Exported {count} files to {args.output.resolve()} (no Git metadata or history).')


if __name__ == '__main__':
    main()

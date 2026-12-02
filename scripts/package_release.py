#!/usr/bin/env python3
"""Build a relocatable x86-64 runtime from a completed build, then verify it.

Run with the same Python used by CMake. Linux needs patchelf and strip. Nothing
in the source build or interpreter is modified; all patching uses private copies.
"""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import sysconfig
import zipfile

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('updater', ROOT / 'py/cleancad/_updater.py')
u = importlib.util.module_from_spec(spec)
spec.loader.exec_module(u)
WINDOWS = os.name == 'nt'
KEY = 'windows-x86_64' if WINDOWS else 'linux-x86_64'


def run(*args, **kwargs):
    return subprocess.check_output(list(map(str, args)), text=True, **kwargs).strip()


def copytree(source, target):
    shutil.copytree(source, target, dirs_exist_ok=True, ignore=shutil.ignore_patterns(
        '__pycache__', '*.pyc', '*.pdb', '*.a', '*.lib', '*.exp', 'test', 'tests', 'idlelib', 'tkinter', '_tkinter*', '_test*', 'ensurepip'))


def bundle_python(destination):
    import numpy
    import truststore
    home, target = Path(sys.base_prefix), destination / 'python'
    stdlib = Path(sysconfig.get_path('stdlib'))
    lib = target / ('Lib' if WINDOWS else 'lib/python3.12')
    # Do not accidentally copy an entire development environment's site-packages.
    lib.mkdir(parents=True)
    ignore = {'site-packages', '__pycache__', 'test', 'tests', 'idlelib', 'tkinter', 'ensurepip', 'config-3.12-x86_64-linux-gnu'}
    for child in stdlib.iterdir():
        if child.name in ignore or child.suffix in ('.pyc', '.a'):
            continue
        if child.is_dir():
            copytree(child, lib / child.name)
        else:
            shutil.copy2(child, lib / child.name)
    site = lib / 'site-packages'
    site.mkdir(exist_ok=True)
    numpy_parent = Path(numpy.__file__).parent.parent
    for child in numpy_parent.glob('numpy*'):
        if child.is_dir():
            copytree(child, site / child.name)
    for child in Path(truststore.__file__).parent.parent.glob('truststore*'):
        if child.is_dir():
            copytree(child, site / child.name)
    if WINDOWS:
        copytree(home / 'DLLs', target / 'DLLs')
        for child in home.glob('*.dll'):
            shutil.copy2(child, destination / child.name)
            shutil.copy2(child, target / child.name)
        shutil.copy2(home / 'python.exe', target / 'python.exe')
    else:
        (target / 'bin').mkdir()
        shutil.copy2(Path(sys.executable).resolve() if sys.prefix == sys.base_prefix else home / 'bin/python3.12',
                     target / 'bin/python3.12')
        for child in (home / 'lib').glob('libpython3.12.so*'):
            shutil.copy2(child, target / 'lib' / child.name)
    licenses = destination / 'licenses/python'
    licenses.mkdir(parents=True)
    for child in home.glob('LICENSE*'):
        if child.is_file():
            shutil.copy2(child, licenses / child.name)
    if not any(licenses.iterdir()):
        # CPython exposes its license in every supported distribution.
        (licenses / 'LICENSE.txt').write_text(run(sys.executable, '-c', 'license._Printer__setup(); print("\\n".join(license._Printer__lines))'), encoding='utf-8')


def elf(path):
    with path.open('rb') as stream:
        return stream.read(4) == b'\x7fELF'


def bundle_msvc(destination):
    # windeployqt may silently omit the CRT when packaging outside a developer shell.
    # Copy the app-local redistribution files, never a machine-wide installer.
    candidates = []
    if os.environ.get('VCToolsRedistDir'):
        candidates.append(Path(os.environ['VCToolsRedistDir']))
    vswhere = Path(os.environ.get('ProgramFiles(x86)', 'C:/Program Files (x86)')) / 'Microsoft Visual Studio/Installer/vswhere.exe'
    if vswhere.is_file():
        visual_studio = run(vswhere, '-latest', '-products', '*', '-requires',
                            'Microsoft.VisualStudio.Component.VC.Tools.x86.x64', '-property', 'installationPath')
        if visual_studio:
            candidates += sorted((Path(visual_studio) / 'VC/Redist/MSVC').glob('*'), reverse=True)
    for candidate in candidates:
        folders = list(candidate.glob('x64/Microsoft.VC*.CRT'))
        if folders:
            for dll in folders[0].glob('*.dll'):
                shutil.copy2(dll, destination / dll.name)
            break
    for name in ('msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll'):
        if not (destination / name).is_file():
            raise RuntimeError('Missing app-local Visual C++ runtime: ' + name)


def bundle_linux(destination, qt):
    if not shutil.which('patchelf'):
        raise RuntimeError('patchelf is required to create a portable Linux release')
    for folder in ('platforms', 'styles', 'imageformats', 'iconengines', 'tls', 'networkinformation', 'xcbglintegrations', 'wayland-graphics-integration-client', 'wayland-shell-integration'):
        source = qt / 'plugins' / folder
        if source.is_dir():
            copytree(source, destination / 'plugins' / folder)
    (destination / 'qt.conf').write_text('[Paths]\nPrefix=.\nPlugins=plugins\n', encoding='utf-8')
    libraries = destination / 'lib'
    libraries.mkdir()
    queue = [p for p in destination.rglob('*') if p.is_file() and elf(p)]
    system = re.compile(r'^(ld-linux|lib(c|m|pthread|dl|rt|resolv|util|anl|nss_[^.]*)\.so|lib(GL|EGL|GLX|GLdispatch|OpenGL|drm|vulkan)[^.]*\.so)')
    processed = set()
    sources = {}
    discovery_env = dict(os.environ, LD_LIBRARY_PATH=str(qt / 'lib') + ':' + str(Path(sys.base_prefix) / 'lib'))
    while queue:
        binary = queue.pop()
        if binary in processed:
            continue
        processed.add(binary)
        deps = subprocess.run(['ldd', str(binary)], capture_output=True, text=True, env=discovery_env)
        if 'not found' in deps.stdout:
            raise RuntimeError('Unresolved runtime dependencies for ' + str(binary) + '\n' + deps.stdout)
        for line in deps.stdout.splitlines():
            match = re.match(r'\s*(\S+) => (/\S+)', line)
            if not match or system.match(match[1]):
                continue
            name, source = match[1], Path(match[2])
            target = libraries / name
            if target.exists():
                if u.digest(target) != u.digest(source):
                    raise RuntimeError('Conflicting runtime libraries: ' + name)
                continue
            shutil.copy2(source, target)
            sources[name] = str(source)
            queue.append(target)
    for binary in processed:
        # All dynamic dependencies are gathered before replacing build-machine RPATHs.
        relative = os.path.relpath(libraries, binary.parent).replace(os.sep, '/')
        run('patchelf', '--set-rpath', '$ORIGIN:$ORIGIN/' + relative, binary)
        run('strip', '--strip-debug', binary)
    u.atomic_json(destination / 'licenses/linux-library-origins.json', sources)
    # Debian/Ubuntu runtime license texts, with their package paths retained.
    for name, source in sources.items():
        if not source.startswith(('/lib/', '/usr/lib/')):
            continue
        result = subprocess.run(['dpkg-query', '-S', source], capture_output=True, text=True)
        for row in result.stdout.splitlines():
            package = row.split(': ', 1)[0].split(':')[0]
            license_file = Path('/usr/share/doc') / package / 'copyright'
            if license_file.is_file():
                shutil.copy2(license_file, destination / 'licenses' / (package + '-copyright'))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--revision', required=True)
    args = parser.parse_args()
    if not re.fullmatch('[a-f0-9]{40}', args.revision):
        parser.error('revision must be a full commit SHA')
    build, output = args.build.resolve(), args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    destination = output / ('CleanCAD-' + KEY)
    cache = {}
    for line in (build / 'CMakeCache.txt').read_text(encoding='utf-8').splitlines():
        if line and not line.startswith(('#', '//')) and ':' in line and '=' in line:
            key, value = line.split('=', 1)
            cache[key.split(':', 1)[0]] = value
    qt = Path(cache['Qt6_DIR']).parents[2]
    u.package_runtime(build, ROOT, destination, {'portable': True, 'repository': 'JaredFenster/CleanCAD', 'source': '', 'build': '', 'cmake': ''})
    bundle_python(destination)
    licenses = destination / 'licenses'
    copytree(ROOT / 'packaging/licenses/Qt', licenses / 'Qt')
    if (qt / 'sbom').is_dir():
        copytree(qt / 'sbom', licenses / 'Qt/sbom')
    # package_runtime already included LICENSE and NOTICE for this release.
    deps = Path(cache['VCPKG_INSTALLED_DIR']) / cache['VCPKG_TARGET_TRIPLET'] / 'share'
    for copyright_file in deps.glob('*/copyright'):
        shutil.copy2(copyright_file, licenses / (copyright_file.parent.name + '-copyright'))
    # Qt's SDK includes component licenses; keep them with the dynamically linked libraries.
    for license_dir in (qt / 'licenses', qt.parent.parent / 'Licenses'):
        if license_dir.is_dir():
            copytree(license_dir, licenses / 'Qt')
    if not WINDOWS:
        bundle_linux(destination, qt)
    else:
        # Include the redistributable runtime app-locally; no machine-wide installation.
        deploy = qt / 'bin/windeployqt.exe'
        subprocess.run([str(deploy), '--no-translations', '--compiler-runtime', str(destination / 'cleancad.exe')], check=True)
        bundle_msvc(destination)
    executable = 'cleancad.exe' if WINDOWS else 'cleancad'
    manifest = dict(format=1, revision=args.revision, platform=KEY, executable=executable,
                    baseline='Windows 10 x64' if WINDOWS else 'Ubuntu 24.04 x86-64 / glibc 2.39',
                    files={p.relative_to(destination).as_posix(): u.digest(p) for p in destination.rglob('*')
                           if p.is_file() and p.name != 'update-manifest.json'})
    u.atomic_json(destination / 'update-manifest.json', manifest)
    u.verify_package(destination)
    environment = dict(os.environ, PYTHONPATH='', PYTHONHOME='', CLEANCAD_PYTHONHOME='', CLEANCAD_PACKAGE_DIR='',
                       QT_PLUGIN_PATH='', QT_QPA_PLATFORM_PLUGIN_PATH='', LD_LIBRARY_PATH='')
    subprocess.run([str(destination / executable), '--update-worker', '--self-test'], env=environment, cwd=output, check=True, timeout=120)
    # Python's cache files created during verification are not release payload.
    archive = output / ('CleanCAD-' + KEY + '.zip')
    with zipfile.ZipFile(archive, 'w', compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zipped:
        for name in sorted(manifest['files']) + ['update-manifest.json']:
            zipped.write(destination / name, name)
    u.atomic_json(output / ('CleanCAD-' + KEY + '.json'), dict(revision=args.revision, platform=KEY,
                  sha256=u.digest(archive), size=archive.stat().st_size, files=len(manifest['files'])))
    print(json.dumps(dict(archive=str(archive), size=archive.stat().st_size, files=len(manifest['files']))), flush=True)


if __name__ == '__main__':
    main()

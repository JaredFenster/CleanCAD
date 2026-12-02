#!/usr/bin/env python3
"""Extract a release elsewhere and exercise its embedded Python and real headless UI."""
import argparse
import json
import os
import re
from pathlib import Path
import subprocess
import sys
import zipfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--archive', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--revision', required=True)
    parser.add_argument('--without-vulkan', action='store_true', help='Verify Linux startup with no Vulkan ICD available')
    args = parser.parse_args()
    if args.without_vulkan and os.name == 'nt':
        parser.error('--without-vulkan is a Linux check')
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    # The producer is local/CI; the production downloader has its own stricter extractor.
    runtime = output / 'relocated runtime'
    runtime.mkdir(exist_ok=False)
    with zipfile.ZipFile(args.archive) as archive:
        assert json.loads(archive.read('update-manifest.json'))['revision'] == args.revision
        for info in archive.infolist():
            archive.extract(info, runtime)
            if info.external_attr >> 16 & 0o111:
                (runtime / info.filename).chmod(0o755)
    script = output / 'verify.py'
    result = output / 'validation.json'
    script.write_text('''import json, os, sys, traceback
from pathlib import Path
import cleancad as cc
from cleancad import _updater
try:
    _updater.self_test()
    d = cc.Design("Portable runtime")
    s = d.sketch("base", "XY")
    s.rect_center((0,0), 20, 10)
    d.extrude("solid", s, 3)
    d.appearance("Body1", "#c03030")
    cc.app.show(d)
    cc.app.theme("light")
    cc.app.view("home")
    cc.app.fit()
    cc.app.wait(100)
    screenshot = str(Path(os.environ["VERIFY_OUTPUT"]).parent / "portable.png")
    cc.app.screenshot(screenshot)
    x, y = cc.app.project((0, 0, 3))
    width, height = cc.app.view_size()
    pixel = cc.app.image_pixel(screenshot, x / width, y / height)
    assert pixel[0] > pixel[1] + 40, pixel
    state = cc.app.ui_state()
    assert state["app_update"]["current"] == os.environ["VERIFY_REVISION"], state["app_update"]
    assert abs(d.volume() - 600) < 1e-5
    assert Path(sys.prefix).resolve() == Path(os.environ["VERIFY_RUNTIME"]).resolve() / "python"
    libraries = []
    if Path("/proc/self/maps").exists():
        libraries = sorted({line.split(maxsplit=5)[-1] for line in Path("/proc/self/maps").read_text().splitlines() if ".so" in line})
        for path in libraries:
            if any(name in Path(path).name for name in ("libQt6", "libpython", "libTK", "libopenblas")):
                assert Path(path).is_relative_to(Path(os.environ["VERIFY_RUNTIME"])), path
    elif os.name == 'nt':
        import ctypes
        from ctypes import wintypes
        psapi, kernel = ctypes.WinDLL('psapi'), ctypes.WinDLL('kernel32')
        modules = (ctypes.c_void_p * 2048)()
        needed = wintypes.DWORD()
        psapi.EnumProcessModules.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p), wintypes.DWORD, ctypes.POINTER(wintypes.DWORD)]
        kernel.GetModuleFileNameW.argtypes = [ctypes.c_void_p, wintypes.LPWSTR, wintypes.DWORD]
        assert psapi.EnumProcessModules(ctypes.c_void_p(-1), modules, ctypes.sizeof(modules), ctypes.byref(needed))
        for module in modules[:needed.value // ctypes.sizeof(ctypes.c_void_p)]:
            name = ctypes.create_unicode_buffer(32768)
            if kernel.GetModuleFileNameW(module, name, len(name)):
                libraries.append(name.value)
        for path in libraries:
            if Path(path).name.lower().startswith(('qt6', 'python3', 'msvcp140', 'vcruntime140')):
                assert Path(path).resolve().is_relative_to(Path(os.environ['VERIFY_RUNTIME']).resolve()), path
    result = dict(ok=True, revision=state["app_update"]["current"], python=sys.prefix, libraries=libraries, volume=d.volume(), rendered_pixel=pixel)
except Exception:
    result = dict(ok=False, error=traceback.format_exc())
Path(os.environ["VERIFY_OUTPUT"]).write_text(json.dumps(result, indent=2))
cc.app.quit()
''', encoding='utf-8')
    environment = dict(os.environ)
    for name in ('PYTHONPATH', 'PYTHONHOME', 'CLEANCAD_PYTHONHOME', 'CLEANCAD_PACKAGE_DIR', 'LD_LIBRARY_PATH', 'QT_PLUGIN_PATH',
                 'QT_QPA_PLATFORM_PLUGIN_PATH'):
        environment.pop(name, None)
    environment.update(CLEANCAD_STATE_DIR=str(output / 'state'), CLEANCAD_NO_RECOVERY='1', CLEANCAD_TEST_MODALS='1',
                       VERIFY_OUTPUT=str(result), VERIFY_RUNTIME=str(runtime), VERIFY_REVISION=args.revision,
                       QT_QPA_PLATFORM='offscreen', LIBGL_ALWAYS_SOFTWARE='1')
    # Drop Qt/Python/build directories from the loader search path. Keep only OS tools.
    environment['PATH'] = (os.environ.get('SystemRoot', 'C:/Windows') + '/System32') if os.name == 'nt' else '/usr/bin:/bin'
    command = [str(runtime / ('cleancad.exe' if os.name == 'nt' else 'cleancad')), '--python', str(script)]
    if os.name != 'nt':
        # Exercise the native Linux default, even when validation runs from WSL.
        environment.pop('WSL_DISTRO_NAME', None)
        environment.update(GALLIUM_DRIVER='llvmpipe', LP_NUM_THREADS='3')
        environment['QT_QPA_PLATFORM'] = 'xcb'
        icds = sorted(Path('/usr/share/vulkan/icd.d').glob('lvp_icd*.json'))
        if not icds and not args.without_vulkan:
            raise RuntimeError('Mesa Vulkan software driver is required for release verification')
        icd = output / 'intentionally-missing-vulkan-icd.json' if args.without_vulkan else icds[0]
        environment['VK_DRIVER_FILES'] = environment['VK_ICD_FILENAMES'] = str(icd)
        command = ['xvfb-run', '-a', *command]
    with (output / 'output.log').open('w', encoding='utf-8') as log:
        subprocess.run(command, env=environment, cwd=output, stdout=log, stderr=subprocess.STDOUT, timeout=150, check=True,
                       creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0)
    report = json.loads(result.read_text())
    if not report['ok']:
        raise RuntimeError(report['error'])
    backend = re.search(r'viewport: (\S+) backend, driver:', (output / 'output.log').read_text(encoding='utf-8'))
    report['backend'] = backend[1] if backend else None
    if os.name != 'nt':
        expected = 'OpenGL' if args.without_vulkan else 'Vulkan'
        if report['backend'] != expected:
            raise RuntimeError('Expected ' + expected + ', got ' + str(report['backend']))
    result.write_text(json.dumps(report, indent=2), encoding='utf-8')
    print(json.dumps(report), flush=True)


if __name__ == '__main__':
    main()

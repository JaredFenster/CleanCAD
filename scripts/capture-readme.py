#!/usr/bin/env python3
"""Capture actual README screenshots in a private headless app, without touching an open app.

Use the app's Python 3.12 environment:
  python scripts/capture-readme.py --binary <path/to/cleancad> --artifacts <scratch-directory>
On Linux, run under xvfb-run -a. Output defaults to docs/images.
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, required=True)
    parser.add_argument('--output', type=Path, default=ROOT / 'docs/images')
    parser.add_argument('--artifacts', type=Path, required=True)
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    args.artifacts.mkdir(parents=True, exist_ok=True)
    state = Path(tempfile.mkdtemp(prefix='readme-', dir=args.artifacts.resolve()))
    os.environ['CLEANCAD_STATE_DIR'] = str(state)
    os.environ['QT_QPA_PLATFORM'] = 'offscreen'
    os.environ['CLEANCAD_MSAA'] = '4'
    if sys.platform == 'win32':
        os.environ['QT_QPA_FONTDIR'] = str(Path(os.environ.get('WINDIR', 'C:/Windows')) / 'Fonts')
    sys.path.insert(0, str(ROOT / 'py'))
    from cleancad_bridge import Bridge
    bridge = Bridge(exe=str(args.binary.resolve()), log=str(state / 'capture.log'))

    def capture(name, widget=None):
        # End the preceding entry before taking a screenshot so the script-busy veil is absent.
        time.sleep(0.6)
        path = str(output / (name + '.png'))
        source = f'cc.app.grab_widget({widget!r}, {path!r})' if widget else f'cc.app.screenshot({path!r}, -1)'
        bridge.run_source(source)

    try:
        example = (ROOT / 'examples/parametric_mount.py').read_text(encoding='utf-8')
        bridge.run_source(example, filename=str(ROOT / 'examples/parametric_mount.py'))
        bridge.run_source(f"d.save({str(state / 'example.ccd')!r}); assert not d.errors")
        bridge.run_source("cc.app.theme(preset='carbon'); cc.app.hide('origin'); cc.app.hide('construction'); cc.app.view('iso', zoom=0.9)")
        capture('workspace-carbon')
        bridge.run_source("cc.app.theme(preset='graphite')")
        capture('workspace-graphite')
        bridge.run_source("cc.app.theme(preset='carbon'); cc.app.hide('bodies'); cc.app.edit_sketch(outline); cc.app.view('top', zoom=0.85)")
        capture('constrained-sketch')
        bridge.run_source("cc.app.finish_sketch(); cc.app.show('bodies'); cc.app.view('iso', zoom=0.9); cc.app.preferences('Keybindings'); cc.app.set_widget('keybindings:search', 'mirror'); cc.app.click_row('keybindings:tree', 'mirror'); cc.app.set_widget('keybindings:primary', 'Shift+X'); cc.app.mouse('click', 6, 6, widget='keybindings:replace'); cc.app.click_row('keybindings:tree', 'mirror')")
        capture('keybindings', 'preferences')
        bridge.run_source("cc.app.preferences('Theme')")
        capture('themes', 'preferences')
    finally:
        bridge.w.close()  # This app belongs to our unique state directory, never to the user.
        try:
            code = bridge.proc.wait(timeout=30)
        except subprocess.TimeoutExpired:
            bridge.proc.kill()
            bridge.proc.wait()
            raise
        if code:
            raise RuntimeError(f'Screenshot app exited with code {code}; see {state}')
    print(f'Screenshots: {output}\nPrivate state and log: {state}')


if __name__ == '__main__':
    main()

"""A small saved model to try navigation without touching an open assembly."""
import json
from pathlib import Path
import cleancad as cc
root = Path(__file__).resolve().parents[1] / 'build' / 'spacemouse-preview'
root.mkdir(parents=True, exist_ok=True)
d = cc.Design('SpaceMouse navigation sample')
d.box('Base', length=50, width=35, height=8)
d.box('Upright', length=12, width=35, height=30, center=(-19, 0), op='join')
d.save(str(root / 'Navigation sample.ccd'))
cc.app.view('iso')
cc.app.wait(5000)
(root / 'startup-state.json').write_text(json.dumps(cc.app.ui_state(), indent=2))
cc.app.status('SpaceMouse WASD: hold the forward side button and move the mouse. WASD pans; Shift/Ctrl zoom. Preferences → SpaceMouse.')

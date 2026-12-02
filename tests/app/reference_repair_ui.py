"""Reference Manager locate/search and File > Save Portable Copy, headless with generated files."""
import json
from pathlib import Path
import shutil
import sys
import tempfile
import traceback
import cleancad as cc

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "fixtures"))
from assemblies import nested

checks, failed = [], []
def check(name, ok):
    checks.append(name)
    if not ok: failed.append(name)

def settle():
    for _ in range(200):
        cc.app.wait(30)
        if "Looking" not in cc.app.widget_text("refs:message"): return
    raise RuntimeError("reference search did not finish")

try:
    folder = Path(tempfile.mkdtemp(prefix="reference_repair_"))
    f = nested(folder / "original")
    d = f["mid"]
    cc.app.show(d)
    elsewhere = folder / "elsewhere"
    elsewhere.mkdir()
    source = Path(f["paths"]["Sub"])
    replacement = elsewhere / source.name
    shutil.move(source, replacement)
    cc.app.command("reference_manager")
    cc.app.next_file(str(elsewhere))
    cc.app.mouse("click", 6, 6, widget="refs:find_missing")
    settle()
    check("folder search repairs unique missing reference", not any(r["state"] == "missing" for r in d.references))
    d.undo()
    check("repair is undoable", any(r["state"] == "missing" for r in d.references))
    # The first row is Sub; direct Locate chooses its replacement explicitly.
    cc.app.next_file(str(replacement))
    cc.app.mouse("click", 6, 6, widget="refs:locate")
    settle()
    check("Locate File repairs selected row", not any(r["state"] == "missing" for r in d.references))
    cc.app.mouse("click", 6, 6, widget="refs:close")
    cc.app.next_file(str(folder / "portable"))
    cc.app.command("save_portable_copy")
    for _ in range(400):
        cc.app.wait(30)
        if (folder / "portable/manifest.json").is_file(): break
    check("File command writes complete portable copy", (folder / "portable/manifest.json").is_file())
except Exception:
    failed.append(traceback.format_exc())
print("RESULT", json.dumps({"ok": not failed, "checks": len(checks), "failed": failed}), flush=True)
cc.app.quit()

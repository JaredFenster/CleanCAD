"""Read-only M650 discovery, plus automatic helper shutdown; no button diversion."""
import json
import subprocess
import sys
from pathlib import Path
root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / 'ui/input'))
from logitech_native import LogitechButtonReader, device_paths
reader = LogitechButtonReader()
reader.button = 2
try:
    candidates = len(device_paths())
    reader._find_mouse()
    found = reader._connection is not None
    print(json.dumps({'candidate_interfaces': candidates, 'm650_identity_verified': found,
                      'hidpp_button_feature': reader._feature, 'error': reader.last_error}), flush=True)
finally:
    reader._disconnect()
p = subprocess.Popen([sys.executable, '-u', str(root / 'ui/input/logitech_worker.py')],
                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
out, err = p.communicate('{"button": 0}\n', timeout=6)
print(json.dumps({'helper_eof_exit': p.returncode, 'stderr': err, 'stdout': out}), flush=True)
assert p.returncode == 0

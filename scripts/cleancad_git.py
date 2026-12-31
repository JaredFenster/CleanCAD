#!/usr/bin/env python3
"""The packaged project validator, usable without Qt, CleanCAD or its native module."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "py" / "cleancad"))
from _git_project import check, main

if __name__ == "__main__":
    sys.exit(main())

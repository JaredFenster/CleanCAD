"""CleanCAD from Python.

    import cleancad as cc
    d = cc.Design("bracket")
    d.param("w", "40 mm", "plate width")
    d.param("h", "24 mm"); d.param("t", "5 mm")
    s = d.sketch("base", "XY")
    s.rect_center((0, 0), "w", "h")
    s.circle((0, 0), d="8 mm")
    d.extrude("plate", s, "t")
    d.set(w="60 mm")            # everything follows (live in the window, when there is one)
    d.timeline(); d.info(); d.errors

Every call is an op on the document (the same ops the UI uses), so it is journaled, undoable
(d.undo()), and shows up live in the CleanCAD window when running inside it.
"""

import os
import sys


def _windows_dll_dirs():
    """Windows Pythons ignore PATH for an extension's DLLs: point them at the build's OCCT and
    friends (vcpkg_installed/x64-windows/bin next to the build), plus CLEANCAD_DLL_DIRS."""
    here = os.path.dirname(os.path.abspath(__file__))
    dirs = [d for d in os.environ.get("CLEANCAD_DLL_DIRS", "").split(os.pathsep) if d]
    build = os.path.dirname(os.path.dirname(here))   # <build>/py/cleancad -> <build>
    dirs += [os.path.join(build, "vcpkg_installed", "x64-windows", "bin"), build]
    for d in dirs:
        if os.path.isdir(d):
            os.add_dll_directory(d)


if "_cleancad" in sys.builtin_module_names:   # inside the CleanCAD app
    import _cleancad as _native
else:                                          # headless: the extension next to this file
    if sys.platform == "win32":
        _windows_dll_dirs()
    from . import _cleancad as _native

# An Update writes the sub-assemblies it brought up to date in the background (Document::saveInBackground): a script that ends
# right after one still leaves them written.
import atexit as _atexit
if hasattr(_native, "wait_for_writes"):
    _atexit.register(_native.wait_for_writes)


def progress():
    """What's computing now (any design; the progress board's cards): [{"id", "label", "step", "kind", "done", "total",
    "seconds", "step_seconds", "slowest", "slowest_seconds", "stoppable", "stopping"}]."""
    import json as _json
    return _json.loads(_native.progress_tasks())


def stop(task_id):
    """Stop the step a job is on (a rebuild's runaway feature: left out with an error, the rest goes on), as the board's
    Stop does. False: no such job, or it can't be stopped."""
    return bool(_native.progress_stop(int(task_id)))


from .design import (Project, describe_design, Design, Sketch, OpError, open_design as open, Selection, Element, Placed,  # noqa: E402,F401
                     Point, Line, Circle, Arc, Ellipse, Spline, Conic, Text, ORIGIN, X_AXIS, Y_AXIS, strict, FeatureFailed,
                     FeatureSummary, ClashList, SHEET_CHECK_RULES, SheetFindings)
from .variants import fork, grid, optimize, variants  # noqa: E402,F401
from . import app, fusion, view  # noqa: E402,F401
from .jobs import job, jobs, report, JobCancelled  # noqa: E402,F401


def feature_types():
    """Every feature type the kernel can build; each has a friendly method (cleancad.design.FEATURE_METHODS)."""
    return list(_native.feature_types())


def drawing_layers(path):
    """A DXF's layers and how many curves each holds, in the order first met: {"OUTER_PROFILES": 32, "BEND": 1, ...}
    (an SVG's curves are all on "")."""
    import json as _json
    return dict(_json.loads(_native.drawing_layers(str(path))))


def __getattr__(name):
    # numpy only when asked for: "import cleancad" stays quick.
    if name in ("scan", "tendon", "deformation"):
        import importlib
        module = importlib.import_module("." + name, __name__)
        globals()[name] = module
        return module
    raise AttributeError(name)

__all__ = ["Project", "describe_design", "Design", "Sketch", "OpError", "open", "app", "Selection", "Element", "Placed", "Point", "Line", "Circle", "Arc", "Ellipse",
           "Spline", "Conic", "Text", "strict", "FeatureFailed", "FeatureSummary", "ClashList", "SHEET_CHECK_RULES", "SheetFindings",
           "ORIGIN", "X_AXIS", "Y_AXIS"]

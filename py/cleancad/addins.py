"""Scripts and add-ins (Utilities > Scripts and Add-ins), in the add-ins folder.

A script is a .py file there, run once when asked. An add-in is a .py file or a package with run(context) and optionally
stop(context): it stays loaded, and usually adds commands:

    import cleancad as cc

    def run(context):
        cc.app.add_command("my_box", "My Box", lambda: cc.app.design().box("B", 10, 10, 10))

    def stop(context):
        cc.app.remove_command("my_box")

A file whose first line is "# add-in" or that defines run() counts as an add-in. A C++ plugin (cc/ui/Plugin.h) is a DLL or
shared library there. Nothing here raises to its caller from the panel: failures come back as a message.
"""
import importlib.util
import os
from pathlib import Path
import runpy
import sys
import traceback

from . import _native

_commands = {}    # id: callable
_running = {}     # name: module
_forms = {}       # id: callback; all invoked on the script thread


def form(id, title, fields, callback, *, note="", buttons=None, image=None):
    """A nonmodal compact form; callback(action, values). Esc calls cancel.

    Fields have key, label, string value, optional choices or multiline/readonly.
    Buttons have id and label. The callback closes/updates the form explicitly.
    """
    import json
    _forms[id] = callback
    spec = dict(id=id, title=title, fields=fields, note=note)
    if image:
        spec["image"] = os.fspath(image)
    if buttons is not None:
        spec["buttons"] = buttons
    _native.app_addin_form(json.dumps(spec))


def close_form(id):
    import json
    _forms.pop(id, None)
    _native.app_addin_form(json.dumps(dict(id=id, close=True)))


def _form_event(id, data):
    import json
    callback = _forms.get(id)
    if callback is None:
        return
    try:
        event = json.loads(data)
        callback(event["action"], event["values"])
    except Exception as error:
        traceback.print_exc()
        _native.app_status("%s: %s" % (id, error))


def folder():
    """Where scripts and add-ins live: $CLEANCAD_ADDINS_DIR, or the app's data folder."""
    env = os.environ.get("CLEANCAD_ADDINS_DIR")
    path = env if env else os.path.join(_native.app_data_dir(), "addins")
    os.makedirs(path, exist_ok=True)
    return path


def _is_addin(path):
    if os.path.isdir(path):
        return True
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            text = f.read()
    except OSError:
        return False
    return text.startswith("# add-in") or "\ndef run(" in "\n" + text


def _listing(base):
    out = []
    for entry in sorted(os.listdir(base)):
        path = os.path.join(base, entry)
        stem, ext = os.path.splitext(entry)
        if entry.startswith((".", "_")):
            continue
        if ext.lower() in (".dll", ".so", ".dylib"):
            out.append({"name": stem, "kind": "plugin", "path": path, "running": _native.app_plugin_loaded(path)})
        elif ext == ".py":
            kind = "addin" if _is_addin(path) else "script"
            out.append({"name": stem, "kind": kind, "path": path, "running": stem in _running})
        elif os.path.isfile(os.path.join(path, "__init__.py")):
            out.append({"name": entry, "kind": "addin", "path": path, "running": entry in _running})
    return out


def listing():
    """User scripts/add-ins plus bundled add-ins; a user name takes precedence."""
    out = _listing(folder())
    bundled = Path(__file__).resolve().parents[2] / "addins"
    if bundled.is_dir():
        names = {row["name"] for row in out}
        out.extend(row for row in _listing(bundled) if row["name"] not in names)
    return sorted(out, key=lambda row: row["name"])


def _find(name):
    for item in listing():
        if item["name"] == name:
            return item
    raise KeyError("no script or add-in %r in %s" % (name, folder()))


def run_script(name):
    """Runs a script once, as __main__ would run it."""
    return runpy.run_path(_find(name)["path"], run_name="__main__")


def start(name):
    """Loads an add-in (or C++ plugin) and calls its run(context)."""
    item = _find(name)
    if item["kind"] == "plugin":
        _native.app_load_plugin(item["path"])
        return
    if name in _running:
        return
    path = item["path"]
    file = os.path.join(path, "__init__.py") if os.path.isdir(path) else path
    spec = importlib.util.spec_from_file_location("cleancad_addin_" + name, file,
                                                  submodule_search_locations=[path] if os.path.isdir(path) else None)
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    if hasattr(module, "run"):
        module.run({"name": name, "folder": os.path.dirname(file)})
    _running[name] = module


def stop(name):
    """Calls its stop(context) and forgets it. Commands it left behind go too if it says so itself."""
    module = _running.pop(name, None)
    if module is None:
        return
    if hasattr(module, "stop"):
        module.stop({"name": name})
    sys.modules.pop(getattr(module, "__name__", ""), None)


def add_command(id, label, fn, icon="scripts", key=None, group=""):
    """A command of your own on the Utilities tab (and the S key's search). fn takes no arguments; it runs on the app's script thread (or, clicked by a script, where that script waits)."""
    _commands[id] = fn
    _native.app_add_command(str(id), str(label), str(icon), str(key or ""), str(group))


def remove_command(id):
    _commands.pop(id, None)
    _native.app_remove_command(str(id))


def _fire(id):
    fn = _commands.get(id)
    if fn is None:
        return
    try:
        fn()
    except Exception as e:
        traceback.print_exc()
        _native.app_status("%s: %s" % (id, e))


def _panel(action, name):
    """What the panel calls: says how it went in its message."""
    try:
        if action == "run":
            item = _find(name)
            if item["kind"] == "script":
                run_script(name)
                message = "Ran %s" % name
            else:
                start(name)
                message = "Started %s" % name
        else:
            stop(name)
            message = "Stopped %s" % name
    except BaseException as e:
        traceback.print_exc()
        message = "%s: %s" % (name, e)
    _native.app_widget_input("scripts:message", "set", 0.0, 0.0, message, "")


def _autostart(names):
    for name in names:
        try:
            start(name)
        except Exception:
            traceback.print_exc()

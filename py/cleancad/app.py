"""The running CleanCAD window, when Python runs inside it (worker bootstrap, or --python).

    import cleancad as cc
    cc.app.available()            # False when headless
    d = cc.app.design()           # the design shown in the window
    cc.app.show(d)                # show another one
    cc.app.screenshot("/tmp/view.png")   # what the viewport shows, as a PNG (then Read it)
    cc.app.fit()
"""

import json

import json as _json
import os

from . import _native

_ask_serial = 0


def available():
    return _native.app_available()


def design(name=None):
    """This entry/REPL's target design. A user switching tabs never redirects an agent's work.

    On a new connection, starts with the shown design. Pass an open design's name to explicitly target another file,
    without activating its tab. REPL reservations persist between entries until release() or disconnect.
    """
    from .design import Design
    if name is not None:
        matches = [d for d in designs() if d.name == str(name)]
        if len(matches) != 1:
            raise ValueError("expected one open design named %r, found %d" % (name, len(matches)))
        _native.app_document_context(matches[0]._doc, True, True)
    return Design(_doc=_native.app_document(), show=False)


def show(design):
    """Target this design and show its tab if the agent still owns the view; otherwise open it in the background."""
    _native.app_show(design._doc)


def inspect(name=None):
    """Read-only snapshot of an open design, without reserving it or changing this REPL's editing target.

    Omit name for this REPL's current target (the visible design on a new connection). Another agent may own the source.
    Uses its last completed rebuild, including unsaved model changes, at captured assembly positions. Reads never change
    beneath you. snapshot_info reports the generation and whether a newer rebuild was pending when captured.
    Call inspect again for a fresh snapshot. Editing, saving, driving or showing the snapshot is refused.
    """
    from .design import Design
    return Design(_doc=_native.app_inspect("" if name is None else str(name)), show=False)


def designs():
    """Every open design across all editor panes and windows, grouped in tab order."""
    from .design import Design
    return [Design(_doc=d, show=False) for d in _native.app_documents()]


def assembly_agents(name=None):
    """Inspect an open assembly's linked files, owners and saved/unsaved status without reserving it or switching tabs."""
    return inspect(name).assembly_agents()


def agent(name=None):
    """Name/query this REPL: {id, name, documents}. None outside a REPL. Names are display labels, IDs own reservations."""
    if name is not None:
        _native.agent_name(str(name))
    info = _json.loads(_native.agent_session())
    if info is not None and available():
        info["markup_inbox"] = _json.loads(_native.app_agent_markup('{"op":"state"}'))
    return info


def _markup_wait():
    """Wait on the calling script thread while inbox I/O runs on its own worker."""
    import time
    deadline = time.monotonic() + 30
    while True:
        state = _json.loads(_native.app_agent_markup('{"op":"state"}'))
        if not state["busy"]:
            return state
        if time.monotonic() >= deadline:
            raise TimeoutError("The markup inbox is still loading or saving")
        wait(20)


def markups(document=None, status="pending"):
    """User drawings/instructions for agents, without reserving or retargeting any design.

    Filter by document name, UUID or exact path. status=None includes resolved requests.
    Each entry includes image_path, message, strokes, captured camera/document generation,
    and body/occurrence/face references from the captured display. Inspect current geometry
    before using those references: later edits can change topology. This inbox is local to
    this CleanCAD installation and survives restarts; it is not saved inside CAD files.
    """
    _markup_wait()
    return _json.loads(_native.app_agent_markup(_json.dumps({"op": "list", "document": str(document or ""), "status": status or ""})))


def markup(id):
    """Read one saved request and its image path; does not acquire a document reservation."""
    _markup_wait()
    return _json.loads(_native.app_agent_markup(_json.dumps({"op": "get", "id": str(id)})))


def resolve_markup(id, reply=""):
    """Mark a user request resolved and save an optional reply. Do this after verifying the requested changes."""
    _markup_wait()
    _native.app_agent_markup(_json.dumps({"op": "resolve", "id": str(id), "reply": str(reply)}))
    state = _markup_wait()
    if state.get("error"):
        raise RuntimeError(state["error"])
    return markup(id)


def reopen_markup(id):
    """Return a resolved request to pending without changing the design."""
    _markup_wait()
    _native.app_agent_markup(_json.dumps({"op": "reopen", "id": str(id)}))
    state = _markup_wait()
    if state.get("error"):
        raise RuntimeError(state["error"])
    return markup(id)


def reserve(design=None):
    """Reserve a design for this REPL (default its target). Normal Design access reserves automatically too."""
    doc = design._doc if design is not None else _native.app_document()
    _native.agent_reserve(doc)
    return agent()


def release(design=None):
    """Release one design, or all this REPL's designs. Finish transactions/batches first; later access reserves again.

    Agents must call release() in their own REPL after their final save/inspection and before waiting for user input
    or a new prompt. The REPL may stay connected. agent()['documents'] verifies release without reserving again.
    """
    _native.agent_release(design._doc if design is not None else None)


def close(design=None, answer=""):
    """Closes a design's tab (default the one shown). Modified, answer says what to do with it: "save", "discard" or "cancel"; without one, it asks.
    False if it stayed open."""
    doc = design._doc if design is not None else _native.app_document()
    return _native.app_close_document(doc, answer)


def next_answer(text):
    """What the next question answers, for a script that can't click in one: "save" | "discard" | "cancel" | "yes" | "no", or a name asked for."""
    _native.app_next_answer(str(text))


def selection():
    """What the user has selected in the window: [{'body', 'kind': 'body'|'face'|'edge', 'index',
    'topo'}]. 'body' is the body id (see Design.bodies); 'topo' is the face's / edge's index in
    the body's B-rep."""
    import json
    return json.loads(_native.app_selection())


def select(items):
    """Sets the selection shown in the window: items like those selection() returns
    ({'body', 'kind', 'index'}), reference picks ({'kind': 'reference', 'id': 'plane:f4' | 'joint:<feature>' | ...}: a
    joint's glyph, which shows its jog handles), or [] to clear it. Handy for showing the user what you mean. A query's
    Elements and Selections (d.faces()..., d.edges()...) go as they are."""
    import json
    if isinstance(items, dict):
        items = [items]
    out = []
    for it in items:
        if isinstance(it, dict) and "topo" in it and "index" not in it and it.get("kind") in ("face", "edge", "vertex"):
            row = {"body": it["body"], "kind": it["kind"], "index": int(it["topo"]), "topo": int(it["topo"])}
            if it.get("occurrence"):
                row["occurrence"] = it["occurrence"]
            it = row
        out.append(dict(it) if isinstance(it, dict) else it)
    _native.app_select(json.dumps(out))


def pick(x, y):
    """What is under a point of the view (logical pixels from its top-left), as the mouse would
    pick it (an edge near the point wins): {'body', 'kind', 'index', 'topo', 'point': [x, y, z]}
    or None."""
    import json
    return json.loads(_native.app_pick(float(x), float(y)))


def pick_list(x, y, mode="all"):
    """Everything under a point of the view (logical pixels), in the order a click looks through it (SolidCraft's: handles,
    sketch points, construction points, sketch curves, vertices, edges, axes, then by depth profiles, faces, planes), hidden
    things too: [{'hit': 'sketch_point' | 'sketch_curve' | 'vertex' | 'edge' | 'axis' | 'profile' | 'face' | 'plane' | ...,
    'kind': 'vertex' | 'edge' | 'face' | 'body' | 'reference', 'body', 'index', 'topo' (the model's) or 'id' (reference
    geometry's), 'point': [x, y, z], 'pixels', 'depth', 'hidden', 'accepted' (the context takes it: the open dialog's field,
    else the selection filter)}]. mode="other": Select Other's list there (what the context takes, each once); "candidate":
    [what a click would take] or []."""
    import json
    return json.loads(_native.app_pick_list(float(x), float(y), str(mode)))


def hover():
    """What the view shows hovered now: {'model': an item as selection() gives them, or None, 'reference': an id or ''}."""
    import json
    return json.loads(_native.app_hover())


def edit_sketch(sketch):
    """Sketch mode on a sketch (name, id or Sketch), as double-clicking it in Fusion."""
    _native.app_edit_sketch(getattr(sketch, "id", str(sketch)))


def finish_sketch():
    _native.app_edit_sketch("")


def sketch_tool(tool):
    """The active sketch tool: select, line, midpoint_line, rectangle, center_rectangle, circle, arc3, point,
    dimension, or a constraint (coincident, pierce, horizontal_vertical, parallel, perpendicular,
    tangent, equal, concentric, midpoint, collinear, symmetric, fix)."""
    _native.app_sketch_tool(str(tool))


def mouse(action, x, y, button="left", modifiers="", widget=None, delta=120):
    """Mouse input to the view, as the user would give it: action press | move | release |
    click | double | drag (a move with `button` held) | wheel (`delta`: 120 a notch, + towards the screen: zooms in);
    x, y in logical pixels from the view's top-left; modifiers like "ctrl" or "ctrl+shift". widget="timeline": to the
    timeline's strip instead (x, y in it)."""
    if action == "wheel" and not widget:
        button = str(int(delta))
    if widget:
        _native.app_widget_input(str(widget), action, float(x), float(y), button, modifiers)
    else:
        _native.app_mouse(action, float(x), float(y), button, modifiers)


def post_input(events):
    """Input delivered later from the event loop, as a user's would come while a script's call waits (for tests of the
    busy window: only the 3D view's navigation gets through then). events: a list of dicts {"at": ms from now, "kind":
    "wheel" | "press" | "release" | "move" | "double" | "key", "x", "y" (logical px in the view, or in the widget),
    "button": "left" | "middle" | "right", "buttons": the same for a move, "delta": a wheel's (120 a notch), "key": a key's
    name ("Delete", "E"), "widget": a named widget instead of the view}; "read": that widget's text then (widget_text),
    "state": ui_state() then. Optional "pane" selects an editor id from ui_state()["workspace"]["panes"], including
    another editor while the agent owns this one. "close_window" closes that editor's top-level window normally;
    "activate_window" focuses it, and "move_window" moves it to global desktop coordinates x,y.
    Returns at once, with what the reads and states posted before it found: [{"at", "kind",
    "widget", "text"}] (post_input([]) collects them)."""
    import json
    return json.loads(_native.app_post_input(json.dumps(list(events))))


def set_widget(name, value):
    """Sets a field of the window by its name: a command dialog's are "command:<label>"
    (lower case, "_" between words), e.g. set_widget("command:quantity_across", 2).
    Coordinate tables take zero-based "row|column|text", e.g. set_widget("command:positions", "0|0|25 mm")."""
    if isinstance(value, bool):
        value = "1" if value else "0"
    _native.app_widget_input(str(name), "set", 0.0, 0.0, str(value), "")


def visible_widget(name):
    """Whether a widget of the window (by its name, as set_widget's) is there and shown."""
    try:
        _native.app_widget_input(str(name), "visible", 0.0, 0.0, "", "")
        return True
    except RuntimeError:
        return False


def widget_text(name):
    """A label's or field's text; a tree's rows, a line each: its depth, then its cells by tabs."""
    try:
        _native.app_widget_input(str(name), "text", 0.0, 0.0, "", "")
    except RuntimeError as e:
        m = str(e)
        if m.startswith("text:"):
            return m[5:]
        raise
    raise RuntimeError("no text for '%s'" % name)


def click_cell(name, row, column):
    """Clicks a tree's cell: the row by its name, the column by its heading."""
    _native.app_widget_input(str(name), "cell", 0.0, 0.0, "%s|%s" % (row, column), "")


def double_click_row(name, row):
    """Double-clicks a tree's row, by its key ("pose:Open", as cc.app.rows gives them) or its text: the browser's pose
    switches to it, a sketch's opens, ..."""
    _native.app_widget_input(str(name), "double_row", 0.0, 0.0, str(row), "")


def expand_row(name, row, open=True):
    """Opens out (or closes) a tree's row, by its key or its text, as its arrow does (the browser makes a part's rows when it's
    opened out)."""
    _native.app_widget_input(str(name), "expand_row", 0.0, 0.0, "%s|%d" % (row, 1 if open else 0), "")


def click_row(name, row, modifiers=""):
    """Clicks a tree's row on its name, by its key or its text, as the mouse does (the rows above it opened out first): the
    browser's part row selects its bodies, a joint's shows its handles."""
    _native.app_widget_input(str(name), "click_row", 0.0, 0.0, str(row), str(modifiers))


def grab_panel(name, path):
    """A picture of just that widget, as drawn."""
    _native.app_widget_input(str(name), "grab_self", 0.0, 0.0, os.fspath(path), "")


def grab_widget(name, path):
    """Saves the window a widget is in, as drawn, to a PNG (a dialog, by itself)."""
    _native.app_widget_input(str(name), "grab", 0.0, 0.0, str(path), "")


def widget_rect(name):
    """A shown widget's (x, y, width, height) in the view's logical pixels (as mouse() takes)."""
    try:
        _native.app_widget_input(str(name), "geometry", 0.0, 0.0, "", "")
    except RuntimeError as e:
        m = str(e)
        if m.startswith("geometry "):
            return tuple(int(v) for v in m.split()[1:5])
        raise
    raise RuntimeError("no geometry for '%s'" % name)


def arrow(widget="command:value_box"):
    """A dialog's arrow in the view: ((x, y) its start, (x, y) its head), logical px;
    None when it isn't shown."""
    try:
        _native.app_widget_input(str(widget), "geometry", 0.0, 0.0, "", "")
    except RuntimeError as e:
        v = str(e).split()
        if v[0] == "geometry" and len(v) == 9:
            return ((int(v[5]), int(v[6])), (int(v[7]), int(v[8])))
    return None


def key(name, widget=None):
    """A key press in the view: "Escape", "Delete", "L", ... (widget="timeline": to it)."""
    if widget:
        _native.app_widget_input(str(widget), "key", 0.0, 0.0, str(name), "")
    else:
        _native.app_key(str(name))


def type(text):
    """Typing, into the open value box (a dimension) or the view."""
    _native.app_key("\x01" + str(text))


def dimension_label(dimension):
    """Where a dimension's value is drawn in the view, while its sketch is edited: (x, y)
    logical pixels, or None. (dimension: its id, as in s.dimensions)"""
    import json
    r = json.loads(_native.app_dimension_label(str(dimension)))
    return tuple(r) if r else None


def project(point):
    """Where a world point (x, y, z) appears in the view: (x, y) logical pixels, or None."""
    import json
    r = json.loads(_native.app_project(float(point[0]), float(point[1]), float(point[2])))
    return tuple(r) if r else None


def save_view(name):
    """Saves where the window's camera is, with the design, by name. cc.app.view(name) goes back to it."""
    _native.app_save_view(str(name))


def projection(to=None):
    """The view's camera: "orthographic" (the default) or "perspective"; to= sets it, as the Display menu's Camera does
    (remembered). Returns which it is."""
    return _native.app_projection(str(to or ""))


def view_size():
    """The view's (width, height) in logical pixels, what project() and mouse() count in. So a world point's place in a screenshot, as
    image_pixel wants it: x / width, y / height."""
    import json
    return tuple(json.loads(_native.app_view_size()))


def screenshot(path, width=0, height=0):
    """Saves the viewport as a PNG and returns its path (waits for the current result first).
    width=-1: the whole window (its dialogs, browser and timeline too)."""
    return _native.app_screenshot(str(path), width, height)


def screenshots(shots, folder=None, zoom=1.0):
    """Several views of the window in one call: the result waited for once, each view set at once (no flight) and saved, the
    camera put back as it was. shots: view names ("iso", "top", a named view), (yaw, pitch) pairs, or dicts {"view" | "yaw" /
    "pitch", "zoom"?, "path"?}. A shot without a path is saved in `folder` (default the temp folder) as <view>.png. Returns the
    paths, in order. (cc.view.render_many draws pictures without the window at all.)"""
    import json
    import os
    import tempfile
    folder = folder or tempfile.gettempdir()
    spec = []
    for i, s in enumerate(shots):
        if isinstance(s, str):
            s = {"view": s}
        elif isinstance(s, (tuple, list)):
            s = {"yaw": float(s[0]), "pitch": float(s[1])}
        else:
            s = dict(s)
        if isinstance(s.get("view"), (tuple, list)):
            direction = s.pop("view")
            if len(direction) != 2:
                raise ValueError("view must be a (yaw, pitch) pair in degrees")
            s["yaw"], s["pitch"] = map(float, direction)
        s.setdefault("zoom", float(zoom))
        if "path" not in s:
            tag = s.get("view") or "yaw%g_pitch%g" % (s.get("yaw", -45), s.get("pitch", 35.264))
            s["path"] = os.path.join(folder, "%s.png" % tag)
        s["path"] = str(s["path"])
        spec.append(s)
    return json.loads(_native.app_screenshots(json.dumps(spec)))


def view(name="home", zoom=1.0):
    """A standard view of the whole design: home/iso, top, bottom, front, back, left, right;
    zoom > 1 magnifies about the centre (close-ups get finer meshes by themselves)."""
    _native.app_view(name, float(zoom))


def wait(ms):
    """Lets the app run for ms milliseconds (frames drawn, timers and background previews
    done), as between a user's actions."""
    _native.app_wait(int(ms))


def play(joint=None, wait=True, **spec):
    """Plays a motion in the window a step per frame, as Fusion's Motion Study: d.motion's
    arguments (joint=, value=, from_=, to=, drives=, duration=, mode=), or drag=<occurrence> with
    track=[(seconds, (x, y, z)), ...] and grab=(x, y, z). Nothing is committed (d.commit_pose()
    keeps where it ends). wait: until it ends, then what it took (see play_stats); False: at once."""
    if joint is not None:
        spec["joint"] = joint
    if "from_" in spec:
        spec["from"] = spec.pop("from_")
    if "drag" in spec and "track" in spec:
        spec["track"] = [[t, list(p)] for t, p in spec["track"]]
        if "grab" in spec:
            spec["grab"] = list(spec["grab"])
    _native.app_play(json.dumps(spec))
    if not wait:
        return None
    while not play_stats()["done"]:
        _native.app_wait(16)
    return play_stats()


def play_stats():
    """How the playing went so far: {'frames', 'fps', 'frame_ms_mean', 'frame_ms_p99',
    'frame_ms_max', 'solve_ms_mean', 'solve_ms_max', 'apply_ms_mean', 'stuck', 'limited', 'done'}."""
    return json.loads(_native.app_play_stats())


def stop():
    """Stops what's playing, where it is."""
    _native.app_play_stop()


def fit():
    _native.app_fit()


def reset_graphics():
    """Start the view's graphics device again, as the view does by itself when the driver resets (a lost device):
    {"ok", "restarts"}."""
    return json.loads(_native.app_reset_graphics())


def notifications():
    """What the app bar's bell says: references out of date or missing, features in error."""
    return json.loads(_native.app_notifications())


def next_folder(path):
    """What the next folder dialog answers, for scripts."""
    _native.app_next_folder(os.fspath(path))


def image_pixel(path, x=0.5, y=0.5):
    """(r, g, b) at a place in a picture file (x, y from 0 to 1), for scripts checking what a screenshot shows."""
    return tuple(json.loads(_native.app_image_pixel(os.fspath(path), float(x), float(y))))


def add_command(id, label, fn, icon="scripts", key=None, group=""):
    """A command of your own on the Utilities tab, found by the S key too. fn takes no arguments. (cleancad.addins)"""
    from . import addins
    addins.add_command(id, label, fn, icon=icon, key=key, group=group)


def remove_command(id):
    from . import addins
    addins.remove_command(id)


def load_plugin(path):
    """A C++ plugin (cc/ui/Plugin.h). Raises saying why it won't load."""
    _native.app_load_plugin(os.fspath(path))


def autostart_addins():
    """The add-ins that start with the app."""
    return json.loads(_native.app_autostart_addins())


def command_specs():
    """Every command in the window: [{"id", "label", "pending", "shortcuts"?, "feature_type"?, "fields"?: [{"key", "label", "kind", ...}]}]. What a dialog asks
    for is what its feature takes: d.feature(feature_type, name, **data)."""
    return json.loads(_native.app_command_specs())


def rows(tree):
    """A tree's shown rows: [{"text", "key", "kind", "depth", "tip"}] (the browser's: "browser:tree"; "tip": the row's tooltip)."""
    try:
        _native.app_widget_input(str(tree), "rows", 0.0, 0.0, "", "")
    except RuntimeError as e:
        if str(e).startswith("text:"):
            return json.loads(str(e)[5:])
        raise
    return []


def next_menu(entry):
    """The next menu that comes up is answered with this entry (its text; "Move to Folder > Holes" for one in a submenu), or closed
    untouched with "". A context menu waits for a click, which a script can't give: say first what it's to be."""
    _native.app_next_menu(str(entry))


def menus():
    """The menus answered since last asked: [{"name", "items": [{"text", "enabled", "checked"}], "answered", "found"}]."""
    return json.loads(_native.app_menus())


def context_menu(widget, row=None, x=0, y=0, entry=""):
    """Right-click: a widget's context menu at (x, y), or at a row of a tree, list or tab bar ("row:<n>", its key or its text), answered
    with `entry` ("" just looks). Returns what it offered: [{"text", "enabled", "checked"}]."""
    next_menu(entry)
    _native.app_widget_input(str(widget), "context", float(x), float(y), "" if row is None else str(row), "")
    seen = menus()
    return seen[-1]["items"] if seen else []


def triggered():
    """The commands that ran since last asked, by id, oldest first: a key's, a menu's, a button's or command()'s."""
    return json.loads(_native.app_triggered())


def ui_state():
    """What's open just now: {"feature", "tool", "sketch", "panels": [names], "kind": the design's ("part" | "assembly"), "ribbon": the toolbar's tabs shown, "ribbon_tab": the current one}."""
    return json.loads(_native.app_ui_state())


def modals():
    """The dialogs that have come up since last asked, each closed unanswered: [{"title", "text"}]. Only with CLEANCAD_TEST_MODALS=1, which is for a script that can't click in one."""
    return json.loads(_native.app_modals())


def pending_commands():
    """Ribbon commands that aren't real yet (their ids)."""
    return json.loads(_native.app_pending_commands())


def theme(name=None, *, preset=None, body=None, accent=None, usage=None):
    """The window's theme, everything in the app follows it. theme("dark"), theme(body="brass", accent="teal"),
    theme(usage="kind"). body: steel graphite stone slate brass copper teal sage. accent: blue teal green citron
    amber orange coral magenta violet. usage (where the icons' accent changes): cad one kind does. Unknown names keep
    what's there. preset: studio, drafting, graphite or carbon selects a complete neutral workspace theme;
    explicit body/accent/usage overrides still apply. Model appearances are preserved.
    With nothing, the name of light or dark; else what it's now, as a dict."""
    if name is not None and name not in ("light", "dark"):
        raise ValueError("theme is 'light' or 'dark'")
    if preset is not None and preset not in ("studio", "drafting", "graphite", "carbon"):
        raise ValueError("theme preset is studio, drafting, graphite or carbon")
    if body is None and accent is None and usage is None and preset is None:
        out = _json.loads(_native.app_theme(name or ""))
        return out["mode"] if name is None or name else out
    spec = {k: v for k, v in (("mode", name), ("preset", preset), ("body", body), ("accent", accent), ("usage", usage)) if v is not None}
    return _json.loads(_native.app_theme(_json.dumps(spec)))


def next_file(path):
    """The next file dialog answers this, without opening (a script can't click in one). "" answers Cancel."""
    _native.app_next_file(str(path))


def preferences(tab=""):
    """Opens Preferences (a tab by its name: "theme", "general", ...)."""
    _native.app_preferences(tab)


_KINDS = ("origin", "bodies", "sketches", "components", "construction", "doc", "joints")


def _browser_key(item):
    """A browser key for a name or id: a sketch, body, folder, construction feature, an origin
    item (O, X, Y, Z, XY, XZ, YZ), or one of the browser's own folders ("sketches", "origin", ...)."""
    item = getattr(item, "id", item)
    if isinstance(item, dict):
        item = item.get("id", item.get("name"))
    item = str(item)
    if ":" in item or item in _KINDS:
        return item
    if item in ("O", "X", "Y", "Z", "XY", "XZ", "YZ"):
        return "origin:" + item
    d = design()
    for f in d._definition()["features"]:
        if item in (f["id"], f["name"]) and f["type"] in ("sketch", "plane", "axis", "point", "helix", "projected_curve", "curve"):
            return f["type"] + ":" + f["id"]
        if item in (f["id"], f["name"]) and f["type"] in ("canvas", "decal"):
            return "picture:" + f["id"]
        if item in (f["id"], f["name"]) and f["type"] == "joint_origin":
            return "jointorigin:" + f["id"]
    for f in d.folders:
        if item in (f["id"], f["name"]):
            return "folder:" + f["id"]
    return "body:" + d.body(item)["id"]


def command(name):
    """Runs a toolbar command as clicking it does: its name, lower case, with "_" between words
    ("create_sketch", "extrude"). False if there is none (or it is greyed out)."""
    return _native.app_command(str(name).lower().replace(" ", "_"))


def show(*items):
    """Turns on the browser's eye of each item (a sketch, body, folder, construction feature,
    "XY", "origin", "sketches", ...), as clicking it does. A design goes in the window."""
    for it in items:
        if hasattr(it, "_doc"):   # a design: it goes in the window
            _native.app_show(it._doc)
        else:
            _native.app_visibility(_browser_key(it), 1)


def hide(*items):
    """Turns off the browser's eye of each item (see show)."""
    for it in items:
        _native.app_visibility(_browser_key(it), 0)


def visible(item):
    """Whether the item is shown (its eye and the folders it is in)."""
    return _native.app_visibility(_browser_key(item), -1)


def ask(message, pick=None, choices=None, default=None, count=None):
    """Asks the user something in the Agent Activity panel and waits for the answer (the entry
    waits; the app stays live; an interrupt request stops it). Typed text by default; choices=[...]: one of
    them; pick="face" | "edge" | "vertex" | "body" | "any": what they select in the view, as
    selection() gives it (count= exactly that many). None if they skip it."""
    global _ask_serial
    _ask_serial += 1
    ask_id = _ask_serial
    event = {"event": "ask", "id": ask_id, "message": str(message)}
    if pick:
        event["pick"] = str(pick)
    if choices:
        event["choices"] = list(choices)
    if default is not None:
        event["default"] = str(default)
    if count:
        event["count"] = int(count)
    _native.app_activity(_json.dumps(event))
    try:
        while True:
            answer = _json.loads(_native.app_activity_answer(ask_id))
            if answer is not None:
                break
            wait(25)   # (Python runs between waits: an interrupt lands here)
    except BaseException:
        _native.app_activity(_json.dumps({"event": "cancel", "id": ask_id}))
        raise
    if answer.get("cancelled"):
        return None
    if answer.get("picked"):
        return selection()
    return answer.get("answer")


def note(text):
    """A line for the user in the Agent Activity panel's feed."""
    _native.app_activity(_json.dumps({"event": "note", "text": str(text)}))


def picks(clear=False):
    """What the user has set aside in the Agent Activity panel: items as selection() gives them."""
    return _json.loads(_native.app_activity_picks(bool(clear)))


def status(message):
    """A message in the window's status bar."""
    _native.app_status(str(message))


def quit():
    """Closes the app (unsaved work is kept in its journal and comes back next start)."""
    _native.app_quit()

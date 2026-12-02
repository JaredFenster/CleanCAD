"""Seeing a design from a script (cc.view). render works anywhere, in the app or headless with no GPU; ask and picks talk to the user at
the window; annotate calls places out, in the window and on rendered pictures alike.

    cc.view.render(d, "part.png", view="iso", size=(1000, 750))
    cc.view.annotate(d, (10, 0, 5), "this boss")
    face = cc.view.ask("Which face?", pick="face")
"""
import json

from . import _native

_VIEWS = {"home": (-45, 35.264), "iso": (-45, 35.264), "top": (-90, 89.9), "bottom": (-90, -89.9), "front": (-90, 0), "back": (90, 0), "left": (180, 0), "right": (0, 0)}
_annotations = {}   # a design's uuid: [{"point", "text", "color"}]. For this session; not saved in the design.


def _uuid(d):
    return d._definition()["uuid"]


def _rgb(color):
    if isinstance(color, str):
        c = color.lstrip("#")
        if len(c) != 6:
            raise ValueError("a colour is '#rrggbb': %r" % (color,))
        return [int(c[i:i + 2], 16) / 255 for i in (0, 2, 4)]
    return [float(v) for v in color]


def render(d, path=None, view="iso", size=(1000, 750), bodies=None, edges=True, zoom=1.0, background=None, annotations=True):
    """A picture of the design, drawn on the CPU: nothing to do with the window, so it works headless. Writes a PNG to `path` and returns
    the path; path=None returns the PNG's bytes. view: home / iso, top, bottom, front, back, left, right, or (yaw, pitch) in degrees,
    where the eye is. bodies: which (default all of them, placed as the assembly places them). background: "#rrggbb" for a flat one."""
    if isinstance(view, str):
        if view.lower() not in _VIEWS:
            raise ValueError("view: %s, or (yaw, pitch)" % ", ".join(sorted(_VIEWS)))
        yaw, pitch = _VIEWS[view.lower()]
    else:
        yaw, pitch = float(view[0]), float(view[1])
    spec = {"width": int(size[0]), "height": int(size[1]), "yaw": yaw, "pitch": pitch, "zoom": float(zoom), "edges": bool(edges)}
    if background is not None:
        spec["background"] = _rgb(background)
    if bodies is not None:
        spec["bodies"] = [d.body(b if isinstance(b, str) else b["id"])["id"] for b in bodies]
    if annotations:
        spec["marks"] = [{"point": list(a["point"]), "text": a["text"], "color": _rgb(a["color"])} for a in _annotations.get(_uuid(d), [])]
    png = d._doc.render_png(json.dumps(spec))
    if path is None:
        return png
    with open(path, "wb") as out:
        out.write(png)
    return str(path)


def render_many(d, views, folder=None, size=(1000, 750), bodies=None, edges=True, zoom=1.0, background=None, annotations=True):
    """Several pictures from one gathering of the design's bodies (meshed once, each view drawn on the CPU): views is a list of
    names or (yaw, pitch) pairs, or dicts {"view" | "yaw" / "pitch", "zoom"?, "size"?, "path"?}. With a folder (or paths in
    the dicts) writes PNGs (<view>.png) and returns their paths; else returns the PNGs' bytes, in order."""
    import os
    shots = []
    for v in views:
        v = {"view": v} if isinstance(v, (str, tuple, list)) else dict(v)
        name = v.get("view")
        if name is None:
            yaw, pitch = float(v.get("yaw", -45)), float(v.get("pitch", 35.264))
        elif isinstance(name, str):
            if name.lower() not in _VIEWS:
                raise ValueError("view: %s, or (yaw, pitch)" % ", ".join(sorted(_VIEWS)))
            yaw, pitch = _VIEWS[name.lower()]
        else:
            yaw, pitch = float(name[0]), float(name[1])
        shot = {"yaw": yaw, "pitch": pitch, "zoom": float(v.get("zoom", zoom))}
        if "size" in v:
            shot["width"], shot["height"] = int(v["size"][0]), int(v["size"][1])
        tag = name if isinstance(name, str) else "yaw%g_pitch%g" % (yaw, pitch)
        shot["_path"] = v.get("path") or (os.path.join(str(folder), "%s.png" % tag) if folder is not None else None)
        shots.append(shot)
    spec = {"width": int(size[0]), "height": int(size[1]), "zoom": float(zoom), "edges": bool(edges),
            "views": [{k: s[k] for k in s if k != "_path"} for s in shots]}
    if background is not None:
        spec["background"] = _rgb(background)
    if bodies is not None:
        spec["bodies"] = [d.body(b if isinstance(b, str) else b["id"])["id"] for b in bodies]
    if annotations:
        spec["marks"] = [{"point": list(a["point"]), "text": a["text"], "color": _rgb(a["color"])} for a in _annotations.get(_uuid(d), [])]
    pngs = d._doc.render_png(json.dumps(spec))
    if all(s["_path"] is None for s in shots):
        return list(pngs)
    out = []
    for s, png in zip(shots, pngs):
        path = s["_path"]
        if path is None:
            out.append(png)
            continue
        with open(path, "wb") as f:
            f.write(png)
        out.append(str(path))
    return out


def _show(d):
    if _native.app_available():
        _native.app_annotations(_uuid(d), json.dumps(_annotations.get(_uuid(d), [])))


def annotate(d, point, text="", color="#d8342c"):
    """Calls out a place, (x, y, z): a dot and a label over the model in the window, and on what render draws. For this session only, and
    in no one's undo history. Returns its index, for clear(d, index)."""
    items = _annotations.setdefault(_uuid(d), [])
    if hasattr(point, "get") and point.get("center") is not None:
        point = point["center"]
    items.append({"point": [float(v) for v in point], "text": str(text), "color": str(color)})
    _show(d)
    return len(items) - 1


def annotations(d):
    return list(_annotations.get(_uuid(d), []))


def clear(d, index=None):
    """Takes a design's annotations away: one by its index, or all of them."""
    if index is None:
        _annotations.pop(_uuid(d), None)
    else:
        del _annotations.get(_uuid(d), [])[int(index)]
    _show(d)


def ask(message, pick=None, choices=None, default=None, count=None):
    """Asks the user at the window, and waits (cc.app.ask): text, choices=[...], or pick="face" | "edge" | "vertex" | "body" | "any". None if
    they skip it. Needs the app."""
    from . import app
    return app.ask(message, pick=pick, choices=choices, default=default, count=count)


def picks(clear=False):
    """What the user has set aside in the Agent Activity panel. Needs the app."""
    from . import app
    return app.picks(clear=clear)

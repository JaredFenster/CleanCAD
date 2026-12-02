"""Portable tendon-only parts, with their current world geometry and saved routes."""
from .geometry import world_elements
from .model import create, transforms


def length_reference(design, *, pose=None, tendons="all", capstan_radius=None, scale=10):
    """Save a length reference and enable live colours/readout, in one undo step.

    pose=None captures the current pose, including pending moves; a saved pose
    is evaluated on a private copy. scale is the colour range, +/- mm. Optional
    capstan_radius is the effective winding radius in mm, or a tendon name/ID
    to radius mapping. Otherwise a single capstan zone supplies travel per turn
    (including helix pitch); routes without one show unknown turns.
    """
    import math
    from .geometry import positive
    from .analysis import selected, private_copy
    from .model import _state, KEY
    scale = positive(scale, "colour range (mm)")
    state = _state(design)
    source = design
    if pose is not None:
        source = private_copy(design)
        result = source.pose(str(pose))
        if not result.ok or result.limited:
            raise ValueError("reference pose could not be reached: " + str(pose))
    poses = transforms(source)
    references = {}
    for t in selected(source, tendons):
        row = t.data
        radius = (capstan_radius.get(t.id, capstan_radius.get(t.name))
                  if isinstance(capstan_radius, dict) else capstan_radius)
        travel = None
        if radius is not None:
            travel = 2 * math.pi * positive(radius, "capstan radius (mm)")
        else:
            zones = [p for p in row["path"] if p["kind"] == "capstan"]
            if len(zones) == 1:
                travel = math.hypot(2 * math.pi * zones[0]["radius"], zones[0].get("pitch", 0))
        references[t.id] = dict(length_mm=t.solve(poses).length, travel_per_turn_mm=travel)
    if not references:
        raise ValueError("choose at least one tendon")
    state["display"] = dict(enabled=True, scale_mm=scale, reference=str(pose) if pose is not None else "Captured pose",
                            references=references)
    design._op("design.extra", key=KEY, value={k: v for k, v in state.items() if k != "tendons"}, label="Tendon length reference")
    return length_changes(design)


def length_display(design, enabled=True, *, scale=None):
    """Show/hide saved length colours and the live table; scale is +/- mm."""
    from .geometry import positive
    from .model import _state, KEY
    state = _state(design)
    settings = state.setdefault("display", {})
    if enabled and not settings.get("references"):
        raise ValueError("capture a tendon length_reference first")
    settings["enabled"] = bool(enabled)
    if scale is not None:
        settings["scale_mm"] = positive(scale, "colour range (mm)")
    design._op("design.extra", key=KEY, value={k: v for k, v in state.items() if k != "tendons"}, label="Tendon length display")


def length_changes(design):
    """Live analytic length (mm), signed change (mm) and capstan turns.

    Positive change needs more cable paid out. Turns are signed payout equivalents;
    motor shaft direction is not assigned. Missing reference/radius is None.
    """
    import json
    from .analysis import Table
    return Table(json.loads(design._doc.tendon_readout_json()))


def snapshot(design, tendons="all", name="Tendon snapshot"):
    """Return a headless part of swept bodies at this pose, suitable for STEP export.

    The copy retains contact data and materials. Occurrence attachments are
    resolved to world coordinates; future source motion does not move the copy.
    """
    import cleancad as cc
    from .analysis import selected
    out = cc.Design(name, show=False)
    poses = transforms(design)
    with out.transaction("Tendon snapshot"):
        for tendon in selected(design, tendons):
            row = tendon.data
            path = world_elements(row["path"], poses)
            for element in path:
                element.pop("occurrence", None)
            create(out, row["name"], path=path, material=row["material"], group=row["group"],
                   color=row["color"], closed=row["closed"])
    return out

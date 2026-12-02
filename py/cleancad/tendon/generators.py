"""Editable tendon hardware, built from constrained sketches and true arcs."""
import math

from .geometry import positive


def _design(design, name):
    import cleancad as cc
    return design if design is not None else cc.Design(name, show=False)


def _finish(d, feature, color, material):
    if feature.status == "error":
        raise ValueError("; ".join(feature.messages))
    ids = [b["id"] for b in feature.bodies if b.get("after") is not None]
    for body in ids:
        d.appearance(body, color, name=material)
    return ids


def roller(design=None, name="Cable roller", *, grooves=2, pitch=1, diameter=9.8,
           width=2, groove_radius=.25, root_diameter=9, bearing_diameter=8,
           profile="half-round", color="#ece6d3"):
    """Revolved roller in XY, axis Z. Defaults match the v3 two-groove roller.

    pitch is groove spacing within one roller (1 mm), not shaft stack spacing
    (2.2 mm). Half-round grooves use exact semicircles; U uses a semicircular
    root and straight sides, V uses straight sides. The bore is the bearing seat.
    """
    for k, v in locals().copy().items():
        if k in ("pitch", "diameter", "width", "groove_radius", "root_diameter", "bearing_diameter"):
            positive(v, k + " (mm)")
    if int(grooves) != grooves or grooves < 1:
        raise ValueError("grooves must be a positive integer")
    if profile not in ("half-round", "U", "V"):
        raise ValueError("profile must be half-round, U or V")
    r, root, bore, g = diameter / 2, root_diameter / 2, bearing_diameter / 2, groove_radius
    if bore >= root or root + g > r or (grooves - 1) * pitch + 2 * g >= width or pitch <= 2 * g:
        raise ValueError("seat, grooves and flanges must fit inside the roller (mm)")
    d = _design(design, name)
    with d.transaction("Generate " + name):
        s = d.sketch(name + " section", "XZ")
        with s.batch():
            p = (bore, -width / 2)
            def line(q):
                nonlocal p
                s.line(p, q, hold=True)
                p = q
            line((r, -width / 2))
            for i in range(int(grooves)):
                z = (i - (grooves - 1) / 2) * pitch
                edge = root + g if profile == "half-round" else r
                line((r, z - g))
                if edge != r:
                    line((edge, z - g))
                if profile == "V":
                    line((root, z))
                    line((edge, z + g))
                else:
                    if profile == "U" and edge != root + g:
                        line((root + g, z - g))
                    a = s.arc3(p, (root, z), (root + g, z + g), hold=True)
                    s.fix(a.center)
                    p = (root + g, z + g)
                    if p[0] != edge:
                        line((edge, z + g))
                if edge != r:
                    line((r, z + g))
            line((r, width / 2))
            line((bore, width / 2))
            line((bore, -width / 2))
        _finish(d, d.revolve(name, s, "Z", 360), color, "POM")
    return d


def _ring(d, name, x, y, z, outer, inner, height, color, join=None):
    plane = d.plane(name + " plane", base="XY", offset=z)
    s = d.sketch(name + " section", plane)
    with s.batch():
        s.circle((x, y), d=outer, hold=True)
        if inner:
            s.circle((x, y), d=inner, hold=True)
    return _finish(d, d.extrude(name, s, height, op="join" if join else "new", bodies=join), color, "Steel" if color == "#a8afb7" else "Aluminium")


def post_kit(design=None, name="Tendon post", *, bearing="MF63", sites=((0, 0, 0),), plate=None):
    """V3 stepped spacer, two flanged bearings, washers and shoulder screw.

    Sites are (x, y, plate_top_z) mm. With plate=<body>, each site also cuts its
    M2 or M1.6 tapped hole. The bought screw thread is represented cosmetically.
    """
    if bearing not in ("MF63", "MF52"):
        raise ValueError("bearing must be MF63 or MF52")
    from .geometry import vector
    sites = [vector(site, "post site (mm)").tolist() for site in sites]
    if not sites:
        raise ValueError("provide at least one post site")
    shoulder, foot, neck, mid, head, hh, thread = (3, 7, 3.8, 4.5, 5.5, 2.5, 2) if bearing == "MF63" else (2, 5, 3, 3.2, 3.8, 1.6, 1.6)
    d = _design(design, name)
    with d.transaction("Generate " + name):
        for i, site in enumerate(sites):
            x, y, z = map(float, site)
            prefix = name + " " + str(i + 1)
            if plate is not None:
                p = d.plane(prefix + " tap plane", base="XY", offset=z)
                s = d.sketch(prefix + " tap location", p)
                point = s.point((x, y), hold=True)
                h = d.hole(prefix + " tap", s, points=[point], tap="tapped", size="M%g" % thread,
                           depth=1.8, tip="flat", bodies=[plate])
                if h.status == "error":
                    raise ValueError("; ".join(h.messages))
            # Separate machining features keep every height and diameter editable.
            base = _ring(d, prefix + " Foot", x, y, z, foot, shoulder, .8, "#c4c9cd")
            _ring(d, prefix + " Neck", x, y, z + .8, neck, shoulder, .25, "#c4c9cd", join=base)
            _ring(d, prefix + " Middle spacer", x, y, z + 4, mid, shoulder, 3.55, "#c4c9cd")
            for k, bottom in enumerate((1.05, 7.55)):
                p = d.plane(prefix + " bearing plane " + str(k), base="XY", offset=z + bottom + (.6 if k == 0 else 1.9), flip=k == 0)
                _finish(d, d.standard_part(prefix + " Bearing " + str(k + 1), "flanged_bearing",
                                          bearing + "ZZ", op="new", plane=p, center=(x, y)), "#a8afb7", "Steel")
                _ring(d, prefix + " Washer " + str(k + 1), x, y, z + bottom + 2.5, foot - 1, shoulder, .45, "#a8afb7")
            screw = _ring(d, prefix + " Shoulder", x, y, z, shoulder, 0, 10.5, "#a8afb7")
            _ring(d, prefix + " Head", x, y, z + 10.5, head, 0, hh, "#a8afb7", join=screw)
            _ring(d, prefix + " Thread", x, y, z - 1.8, thread, 0, 1.8, "#a8afb7", join=screw)
    return d


def capstan_part(design=None, name="Capstan", *, radius=6, zone_width=6, zones=2,
                 bore=3, lip=1, tendon_diameter=.8, travel=90, entry_diameter=1.2):
    """Ungrooved winding zones, lips, shaft bore and axial threading holes.

    travel is required storage per zone in mm; the capacity check assumes one
    layer with pitch equal to tendon diameter. Holes accept a knot termination.
    """
    for label, value in (("radius", radius), ("zone width", zone_width), ("bore", bore),
                         ("lip", lip), ("tendon diameter", tendon_diameter), ("entry diameter", entry_diameter)):
        positive(value, label + " (mm)")
    if int(zones) != zones or zones < 1 or bore / 2 + entry_diameter >= radius:
        raise ValueError("invalid winding zones or shaft/entry geometry")
    capacity = math.floor(zone_width / tendon_diameter) * 2 * math.pi * (radius + tendon_diameter / 2)
    if positive(travel, "travel (mm)", zero=True) > capacity:
        raise ValueError("zone holds only %.3f mm of tendon" % capacity)
    d = _design(design, name)
    with d.transaction("Generate " + name):
        s = d.sketch(name + " section", "XZ")
        height = zones * zone_width + (zones + 1) * lip
        pts = [(bore / 2, 0), (radius + lip, 0)]
        for i in range(int(zones)):
            z = i * (zone_width + lip) + lip
            pts += [(radius + lip, z), (radius, z), (radius, z + zone_width), (radius + lip, z + zone_width)]
        pts += [(radius + lip, height), (bore / 2, height)]
        s.polyline(*pts, closed=True, hold=True)
        ids = _finish(d, d.revolve(name, s, "Z", 360), "#c4c9cd", "Aluminium")
        p = d.plane(name + " entry plane", base="XY", offset=height)
        sk = d.sketch(name + " entries", p)
        with sk.batch():
            for i in range(int(zones)):
                a = i * 2 * math.pi / zones
                sk.point(((radius - entry_diameter) * math.cos(a), (radius - entry_diameter) * math.sin(a)), hold=True)
        h = d.hole(name + " threading holes", sk, diameter=entry_diameter, extent="all", tip="flat", bodies=ids)
        if h.status == "error":
            raise ValueError("; ".join(h.messages))
    return d


def termination(design, body, *, at=(0, 0, 0), name="Knot termination", kind="knot",
                tendon_diameter=.8, pocket_diameter=3, pocket_depth=2):
    """Cut a knot pocket or a set-screw tapped clamp at a plate's top face."""
    if kind not in ("knot", "set-screw"):
        raise ValueError("supported terminations: knot, set-screw")
    x, y, z = at
    with design.transaction("Cut " + name):
        p = design.plane(name + " plane", base="XY", offset=z)
        s = design.sketch(name + " location", p)
        point = s.point((x, y), hold=True)
        if kind == "knot":
            h = design.hole(name, s, points=[point], diameter=positive(tendon_diameter, "diameter (mm)") + .2,
                            type="counterbore", cbore_diameter=pocket_diameter, cbore_depth=pocket_depth,
                            extent="all", bodies=[body])
        else:
            h = design.hole(name, s, points=[point], tap="tapped", size="M3", depth=pocket_depth, bodies=[body])
        if h.status == "error":
            raise ValueError("; ".join(h.messages))
    return {"feature": str(h), "kind": kind, "allowance_mm": 2 * pocket_depth + pocket_diameter}

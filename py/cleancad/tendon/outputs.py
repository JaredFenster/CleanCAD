"""Cut lists, printable SVG routing drawings and pre-build checks."""
import html
import math
from pathlib import Path
import re

import numpy as np

from .analysis import Table, selected, private_copy, clearance
from .geometry import positive


def cut_list(design, tendons="all", *, allowance=40, spare=0):
    """Lengths in mm. allowance is per cable, in addition to saved end allowances."""
    allowance = positive(allowance, "extra termination allowance (mm)", zero=True)
    spare = positive(spare, "spare length (mm)", zero=True)
    rows = []
    for t in selected(design, tendons):
        ends = sum(positive(e.get("allowance", 0), "end allowance (mm)", zero=True)
                   for e in t.data["path"] if e["kind"] == "anchor")
        length = t.length()
        rows.append(dict(tendon=t.name, material=t.material.name, diameter_mm=t.material.diameter,
                         route_length_mm=length, termination_allowance_mm=allowance + ends,
                         spare_mm=spare, cut_length_mm=length + allowance + ends,
                         recommended_cut_mm=math.ceil(length + allowance + ends + spare)))
        rows[-1]["cut_length_mm"] += spare
    return Table(rows, units="mm", pose="current", material_properties="saved material record")


def routing_card(tendon, path):
    """Printable, numbered vector drawing with XY and YZ views and threading order."""
    solution = tendon.solve()
    points = np.asarray(solution.polyline(.03))
    elements = solution.elements
    height = max(800, 470 + 30 * len(elements))
    out = ['<svg xmlns="http://www.w3.org/2000/svg" width="210mm" height="%gmm" viewBox="0 0 800 %d">' % (height * 210 / 800, height),
           '<rect width="800" height="%d" fill="white"/>' % height,
           '<style>text{font-family:Arial,sans-serif;fill:#17212c} .small{font-size:12px}</style>',
           '<text x="30" y="38" font-size="22">%s — routing card</text>' % html.escape(tendon.name),
           '<text x="30" y="64" font-size="13">%s · diameter %.3f mm · route %.3f mm</text>' % (html.escape(tendon.material.name), tendon.material.diameter, solution.length)]
    for view, axes, left in (("XY (mm)", (0, 1), 30), ("YZ (mm)", (1, 2), 420)):
        projected = points[:, axes]
        low, high = projected.min(axis=0), projected.max(axis=0)
        scale = min(330 / max(high[0] - low[0], 1), 290 / max(high[1] - low[1], 1))
        def screen(p):
            p = np.asarray(p)[list(axes)]
            return left + 20 + (p[0] - low[0]) * scale, 400 - (p[1] - low[1]) * scale
        out.append('<text x="%d" y="93" font-size="13">%s · scale 1 mm = %.3f drawing units</text>' % (left, view, scale))
        coords = " ".join("%.2f,%.2f" % screen(p) for p in points)
        out.append('<polyline points="%s" fill="none" stroke="%s" stroke-width="2.5"/>' % (coords, tendon.data["color"]))
        for i, e in enumerate(elements):
            x, y = screen(e.get("point", e.get("center")))
            out.append('<circle cx="%.2f" cy="%.2f" r="9" fill="white" stroke="#17212c"/><text x="%.2f" y="%.2f" text-anchor="middle" class="small">%d</text>' % (x, y, x, y + 4, i + 1))
    out.append('<text x="30" y="450" font-size="16">Thread in numbered order. CW/CCW viewed from +axis.</text>')
    for i, e in enumerate(elements):
        text = "%d. %s — %s" % (i + 1, e.get("name", e["kind"]), e["kind"])
        if "side" in e:
            text += " · " + e["side"].upper() + " · groove " + str(e.get("groove", "—"))
        if e["kind"] == "anchor":
            text += " · termination: " + e.get("termination", "unspecified") + " · allowance %.2f mm" % e.get("allowance", 0)
        out.append('<text x="30" y="%d" font-size="12">%s</text>' % (480 + i * 30, html.escape(text)))
    out.append('</svg>')
    Path(path).write_text("\n".join(out), encoding="utf-8")
    return str(path)


def routing_cards(design, folder, tendons="all"):
    folder = Path(folder)
    folder.mkdir(parents=True, exist_ok=True)
    return [routing_card(t, folder / ("%03d-%s.svg" % (i + 1, re.sub(r"[^\w.-]+", "_", t.name))))
            for i, t in enumerate(selected(design, tendons))]


def prebuild(design, *, margin=1.5, poses="all", background=True):
    """Check the current and saved poses as a cancellable job, without moving the source.

    Designed contacts remain in clearance results until explicitly reviewed by
    the designer. Sharp free-point turns are flagged as zero bend radius. No
    interpolation between saved poses is implied by this report.
    """
    import cleancad as cc
    d = private_copy(design)
    saved = [p["name"] if isinstance(p, dict) else p for p in d.poses] if poses == "all" else list(poses)
    def run():
        # Clearance evaluates these routes as tubes. Avoid redundant B-rep
        # rebuilds when switching poses on the private analysis document.
        from .model import _features, transforms
        with d.transaction("Hide analysis display solids"):
            for feature in _features(d):
                d._op("feature.suppress", feature=feature["id"], suppressed=True)
        rows = []
        for i, pose in enumerate([None] + saved):
            cc.report("Pre-build " + (pose or "current"), done=i, total=len(saved) + 1)
            if pose is not None:
                result = d.pose(pose)
                if not result.ok or result.limited or result:
                    rows.append(dict(pose=pose, check="pose", passed=False,
                                     detail=result.message or "saved pose has missing or limited joints"))
                    continue
            invalid = False
            placements = transforms(d)
            for t in selected(d):
                route = t.data
                try:
                    solution = t.solve(placements)
                except (ValueError, KeyError) as error:
                    rows.append(dict(pose=pose or "current", tendon=t.name, check="route", passed=False, detail=str(error)))
                    invalid = True
                    continue
                if not route["closed"]:
                    for at in (0, -1):
                        e = route["path"][at]
                        if e["kind"] != "anchor" or e.get("termination", "unspecified") in ("unspecified", "unknown", ""):
                            rows.append(dict(pose=pose or "current", tendon=t.name, check="termination", element=at, passed=False, detail="end termination unspecified"))
                for contact in solution.contacts:
                    if contact["radius_mm"] < t.material.min_bend_radius:
                        rows.append(dict(pose=pose or "current", tendon=t.name, check="bend", element=contact["element"] + 1,
                                         passed=False, radius_mm=contact["radius_mm"], minimum_radius_mm=t.material.min_bend_radius))
                for a, b in zip(solution.segments, solution.segments[1:]):
                    if a.kind == b.kind == "line" and np.dot(a.tangent(True), b.tangent()) < 1 - 1e-7:
                        rows.append(dict(pose=pose or "current", tendon=t.name, check="sharp guide", element=b.element + 1,
                                         passed=False, radius_mm=0, minimum_radius_mm=t.material.min_bend_radius))
            if invalid:
                rows.append(dict(pose=pose or "current", check="clearance", passed=False, detail="unresolved routes prevent a complete clearance check"))
                continue
            for hit in clearance(d, margin=margin, report_progress=False):
                rows.append(dict(pose=pose or "current", tendon=hit["a"], check="clearance", passed=False,
                                 other=hit["b"], gap_mm=hit["gap_mm"], margin_mm=margin))
        return Table(rows, passed=not rows, scope="current and selected saved poses; contacts require review", units="mm, deg")
    return cc.job(run, name="Tendon pre-build checks") if background else run()

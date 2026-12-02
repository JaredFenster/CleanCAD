"""Tendon modelling, analyses and build outputs on the Utilities tab."""
import json
from pathlib import Path
import tempfile

import cleancad as cc
from cleancad import addins, tendon as td

_commands = []
_jobs = []
_forms = set()
_scratch = None


def field(key, label, value="", **options):
    return dict(key=key, label=label, value=str(value), **options)


def form(id, title, fields, callback, **options):
    _forms.add(id)
    addins.form(id, title, fields, callback, **options)


def close(id):
    _forms.discard(id)
    addins.close_form(id)


def xyz(text):
    values = [float(x.strip()) for x in text.split(",")]
    if len(values) != 3:
        raise ValueError("enter x, y, z in mm")
    return values


def picked(design):
    selection = cc.app.selection()
    if len(selection) != 1:
        raise ValueError("select one vertex, circular edge or cylindrical face in the view")
    pick = selection[0]
    pick["topo"] = pick.get("topo", pick.get("index"))
    row = design.measure({k: v for k, v in pick.items() if k != "occurrence"})
    point = row.get("center", row.get("position", row.get("centroid")))
    if point is None:
        raise ValueError("selection has no centre; choose a vertex or circular edge")
    return point, row.get("axis", [0, 0, 1]), row.get("radius"), pick.get("occurrence")


class Editor:
    def __init__(self, design, tendon=None):
        self.design, self.tendon = design, tendon
        row = tendon.data if tendon else {}
        self.path = row.get("path", [])
        self.values = dict(name=row.get("name", "Tendon %d" % (len(td.all_tendons(design)) + 1)),
                           material=row.get("material", {}).get("name", "Dyneema 0.8"), group=row.get("group") or "",
                           color=row.get("color", "#e27a30"), kind="anchor", point="0, 0, 0", axis="0, 0, 1",
                           radius="5", side="ccw", groove="1", turns="1", pitch="1", termination="crimp")
        self.values["index"] = "1"
        self.preview = None
        self.show()

    def show(self, note="Pick a contact in the view, then Add Pick. Or enter coordinates and Add Point. Side is viewed from +axis."):
        v = self.values
        names = list(td.MATERIALS)
        if v["material"] not in names:
            names.append(v["material"])
        fields = [field("name", "Name", v["name"]), field("group", "Group", v["group"]),
                  field("material", "Material", v["material"], choices=names), field("color", "Colour", v["color"]),
                  field("kind", "Element", v["kind"], choices=["anchor", "roller", "pulley", "post", "bearing", "eyelet", "capstan", "free"]),
                  field("point", "Centre / point (mm)", v["point"]), field("axis", "Axis direction", v["axis"]),
                  field("radius", "Centreline radius (mm)", v["radius"]), field("side", "Wrap side", v["side"], choices=["ccw", "cw"]),
                  field("groove", "Groove", v["groove"]), field("turns", "Capstan turns", v["turns"]),
                  field("pitch", "Helix pitch (mm/turn)", v["pitch"]), field("termination", "End termination", v["termination"], choices=["crimp", "knot", "set-screw", "clamp", "unspecified"]),
                  field("index", "Element to edit", v["index"]),
                  field("route", "Threading order", "\n".join("%d. %s (%s) %s" % (i+1, e.get("name", e["kind"]), e["kind"], e.get("side", "")) for i,e in enumerate(self.path)), multiline=True, readonly=True)]
        form("tendon_editor", "Edit Tendon" if self.tendon else "New Tendon", fields, self.event, note=note, image=self.preview,
             buttons=[dict(id=k, label=l) for k,l in (("pick", "Add Pick"), ("add_point", "Add Point"), ("load", "Load Element"), ("replace", "Replace Element"), ("remove", "Remove Element"), ("preview", "Preview"), ("ok", "OK"))])

    def event(self, action, values):
        if action == "cancel":
            close("tendon_editor")
            return
        self.values.update(values)
        v = self.values
        if action in ("load", "replace", "remove") and not 1 <= int(v["index"]) <= len(self.path):
            raise ValueError("choose an element number in the threading order")
        if action == "load":
            e = self.path[int(v["index"]) - 1]
            v.update(kind=e["kind"], point=", ".join(map(str, e.get("point", e.get("center")))),
                     axis=", ".join(map(str, e.get("axis", [0, 0, 1]))), radius=str(e.get("radius", 5)),
                     side=e.get("side", "ccw"), groove=str(e.get("groove", 1)), turns=str(e.get("turns", 1)),
                     pitch=str(e.get("pitch", 0)), termination=e.get("termination", "unspecified"))
        elif action in ("add_point", "pick", "replace"):
            point, axis, radius, occurrence = (xyz(v["point"]), xyz(v["axis"]), float(v["radius"]), None)
            if action == "pick":
                point, axis, picked_radius, occurrence = picked(self.design)
                # Surface radius is not the tendon centreline radius.
                if picked_radius is not None:
                    mat = self.tendon.material if self.tendon and self.tendon.material.name == v["material"] else td.MATERIALS[v["material"]]
                    radius = picked_radius + mat.diameter / 2
            kwargs = dict(occurrence=occurrence, name=v["kind"].title() + " " + str(len(self.path) + 1))
            old = self.path[int(v["index"]) - 1] if action == "replace" else None
            if old:
                kwargs.update(occurrence=old.get("occurrence"), name=old.get("name", kwargs["name"]))
            kind = v["kind"]
            if kind == "anchor":
                element = td.anchor(point, kind=v["termination"], **kwargs)
            elif kind in ("free", "eyelet"):
                element = getattr(td, kind)(point, **kwargs)
            elif kind == "capstan":
                element = td.capstan(point, radius, float(v["turns"]), pitch=float(v["pitch"]), axis=axis, side=v["side"], **kwargs)
            else:
                element = td.wrap(point, radius, axis=axis, side=v["side"], groove=int(v["groove"]), kind=kind, **kwargs)
            if action == "pick" and kind in ("pulley", "roller", "bearing", "post", "capstan", "eyelet"):
                element["contact_body"] = cc.app.selection()[0]["body"]
            if old:
                self.path[int(v["index"]) - 1] = dict(old, **element) if old["kind"] == kind else element
            else:
                self.path.append(element)
                v["index"] = str(len(self.path))
        elif action == "remove":
            if self.path:
                self.path.pop(int(v["index"]) - 1)
                v["index"] = str(max(1, min(int(v["index"]), len(self.path))))
        elif action in ("preview", "ok"):
            material = self.tendon.material if self.tendon and self.tendon.material.name == v["material"] else v["material"]
            params = dict(path=self.path, material=material, group=v["group"] or None, color=v["color"])
            if action == "ok":
                if self.tendon:
                    self.tendon.edit(name=v["name"], **params)
                else:
                    td.create(self.design, v["name"], **params)
                close("tendon_editor")
                return
            from cleancad.tendon.geometry import world_elements
            from cleancad.tendon.model import transforms
            preview = cc.Design("Tendon preview", show=False)
            params["path"] = world_elements(self.path, transforms(self.design))
            # world_elements has already transformed the geometry.
            for element in params["path"]:
                element.pop("occurrence", None)
            tendon = td.create(preview, v["name"], **params)
            self.preview = str(Path(_scratch.name) / "preview.png")
            cc.view.render(preview, self.preview, size=(600, 300))
            self.show("Preview: %.3f mm. OK saves one undo step; Esc discards the draft." % tendon.length())
            return
        self.show()


def choose_edit():
    d = cc.app.design()
    names = [t.name for t in td.all_tendons(d)]
    if not names:
        return Editor(d)
    def event(action, values):
        close("tendon_choose")
        if action == "ok":
            Editor(d, td.get(d, values["tendon"]))
    form("tendon_choose", "Edit Tendon", [field("tendon", "Tendon", names[0], choices=names)], event)


def report_job(job, apply=None):
    _jobs.append(job)
    id = "tendon_job_" + str(job.id)
    output = str(Path.home() / "Documents/CleanCAD/Tendon outputs" / (id + ".csv"))
    def show():
        if job.done:
            if job.status == "done":
                result = job.result()
                text = str(result) + "\n\n" + json.dumps(result.metadata, indent=2)
            else:
                text = job.status + ": " + str(job.error or "cancelled")
        else:
            text = json.dumps(job.progress, indent=2)
        buttons = [dict(id="refresh", label="Refresh"), dict(id="export", label="Save CSV"), dict(id="stop", label="Cancel job")]
        if apply and job.status == "done":
            buttons.append(dict(id="colour", label="Colour Tendons"))
        form(id, job.name, [field("report", "Results (mm, deg, N, N mm, A)", text, multiline=True, readonly=True),
                           field("output", "CSV file", output)], event,
             buttons=buttons)
    def event(action, values):
        nonlocal output
        output = values.get("output", output)
        if action in ("cancel", "stop"):
            if not job.done:
                job.cancel()
            if action == "cancel":
                close(id)
                return
        elif action == "export":
            Path(output).parent.mkdir(parents=True, exist_ok=True)
            job.result(0).to_csv(output)
        elif action == "colour" and apply:
            apply(job.result(0))
        show()
    show()


def analyse():
    d = cc.app.design()
    def event(action, v):
        if action == "cancel":
            close("tendon_analyse")
            return
        from cleancad.tendon.analysis import private_copy
        copy = private_copy(d)
        from cleancad.tendon.model import _state, transforms
        original = (_state(d), transforms(d))
        kind = v["kind"]
        if kind == "Clearance":
            job = cc.job(td.clearance, copy, margin=float(v["margin"]),
                         include_designed_contacts=v["contacts"] == "Include", name="Tendon clearance")
        elif kind == "Coupling":
            job = cc.job(td.jacobian, copy, joints=[x.strip() for x in v["joints"].split(",")], name="Tendon coupling (mm/rad)")
        elif kind == "Tension":
            job = cc.job(td.tension, copy, force=float(v["force"]), mu=float(v["mu"]), name="Tendon tension (N)")
        elif kind == "Joint excursion":
            joints = [name.strip() for name in v["joints"].split(",") if name.strip()]
            job = td.joint_excursion(copy, ranges={name: (-45, 45) for name in joints})
        else:
            job = td.prebuild(copy, margin=float(v["margin"]))
        close("tendon_analyse")
        def colour(result):
            if (_state(d), transforms(d)) != original:
                raise ValueError("the routing or pose changed; run the analysis again before colouring")
            ts = td.all_tendons(d)
            with d.transaction("Colour tendons by " + kind.lower()):
                if kind == "Clearance":
                    bad = {r[k] for r in result if r["under_margin"] for k in ("a", "b")}
                    for t in ts:
                        t.edit(color="#db4a45" if t.name in bad else "#309d65")
                else:
                    peaks = {t.name: max((r.get("tension_N", r.get("tension_in_N", 0)) for r in result if r["tendon"] == t.name), default=0) for t in ts}
                    maximum = max(peaks.values(), default=1) or 1
                    for t in ts:
                        fraction = peaks[t.name] / maximum
                        t.edit(color="#%02x%02x45" % (int(48 + 171*fraction), int(157 - 83*fraction)))
        report_job(job, colour if kind in ("Clearance", "Tension") else None)
    form("tendon_analyse", "Analyse Tendons", [field("kind", "Analysis", "Clearance", choices=["Clearance", "Coupling", "Tension", "Joint excursion", "Pre-build"]),
         field("margin", "Clearance margin (mm)", 1.5), field("joints", "Coupling joints", "Pivot Angle, Roll"),
         field("contacts", "Designed guide contacts", "Include", choices=["Include", "Exclude"]),
         field("force", "Source tension (N)", 87), field("mu", "Friction coefficient", .08)], event,
         note="Friction uses the sliding loss bound. This force-only report leaves motor current unknown.")


def rebind_references():
    d = cc.app.design()
    names = d.rebind_references(dry_run=True)
    def event(action, values):
        if action == "ok":
            d.rebind_references()
        close("tendon_rebind")
    form("tendon_rebind", "Rebind Joint References", [], event,
         note=("Accept exact, unique geometry matches for: " + ", ".join(names) + ". One undo step." if names else
               "No exact geometry matches need rebinding. Near or ambiguous matches remain warnings."))


def display():
    d = cc.app.design()
    from cleancad.tendon.model import _state
    state = _state(d)
    choices = ["All tendons"] + ["Group: " + g for g in state["groups"]] + ["Tendon: " + t["name"] for t in state["tendons"]]
    references = ["Current pose", "Keep reference"] + ["Pose: " + p["name"] for p in d.poses]
    def event(action, v):
        if action == "cancel":
            close("tendon_display")
            return
        scope = v["scope"]
        ts = [t for t in td.all_tendons(d) if scope == "All tendons" or scope == "Group: " + str(t.data["group"]) or scope == "Tendon: " + t.name]
        # A view-only op preserves an uncommitted drag. Opening a modelling
        # transaction first would settle it before capturing its reference.
        if v["mode"] == "Length change":
            if v["visibility"] != "Keep":
                raise ValueError("Keep visibility when enabling length change; use Show/Hide separately")
            if v["reference"] == "Keep reference":
                td.length_display(d, scale=float(v["scale"]))
            else:
                td.length_reference(d, pose=v["reference"][6:] if v["reference"].startswith("Pose: ") else None,
                                    tendons=[t.id for t in ts], scale=float(v["scale"]),
                                    capstan_radius=float(v["capstan_radius"]) if v["capstan_radius"].strip() else None)
            close("tendon_display")
            return
        with d.transaction("Tendon display"):
            if v["mode"] in ("Set colour", "Group colours", "Stop length display"):
                td.length_display(d, False)
            for t in ts:
                changes = {}
                if v["visibility"] != "Keep":
                    changes["visible"] = v["visibility"] == "Show"
                if v["mode"] == "Set colour":
                    changes["color"] = v["color"]
                elif v["mode"] == "Group colours" and t.data["group"]:
                    changes["color"] = state["groups"][t.data["group"]]["color"]
                if changes:
                    t.edit(**changes)
            if scope.startswith("Group: "):
                td.group(d, scope[7:], color=v["color"] if v["mode"] == "Set colour" else None,
                         visible=None if v["visibility"] == "Keep" else v["visibility"] == "Show")
        close("tendon_display")
    form("tendon_display", "Tendon Display", [field("scope", "Apply to", choices[0], choices=choices),
         field("visibility", "Visibility", "Keep", choices=["Keep", "Show", "Hide"]),
         field("mode", "Colour by", "Keep", choices=["Keep", "Set colour", "Group colours", "Length change", "Stop length display"]),
         field("color", "Colour", "#e27a30"), field("reference", "Length reference", references[0], choices=references),
         field("scale", "Colour range ± (mm)", 10), field("capstan_radius", "Winding radius (mm)", "")], event,
         note="Length change opens a live table. Blank winding radius uses the route's capstan zone; if absent, turns stay unknown. Positive change means more cable paid out.")


def sweep():
    d = cc.app.design()
    names = [j["name"] for j in d.joints if j["type"] in ("revolute", "cylindrical")]
    if not names:
        raise ValueError("add a rotational joint before sweeping tendons")
    def event(action, v):
        close("tendon_sweep")
        if action == "ok":
            report_job(td.sweep(d, joint=v["joint"], range=(float(v["from"]), float(v["to"])), samples=int(v["samples"])))
    form("tendon_sweep", "Tendon Sweep", [field("joint", "Joint", names[0], choices=names),
         field("from", "From (deg)", -45), field("to", "To (deg)", 45), field("samples", "Samples", 19)], event,
         note="Sampled length and clearance study. Progress and cancellation remain available while it runs.")


def outputs(kind):
    d = cc.app.design()
    def event(action, v):
        if action == "cancel":
            close("tendon_output")
            return
        folder = Path(v["folder"])
        folder.mkdir(parents=True, exist_ok=True)
        if kind == "Cut List":
            result = td.cut_list(d, allowance=float(v["allowance"]), spare=float(v["spare"]))
            result.to_csv(folder / "tendons.csv")
        else:
            td.routing_cards(d, folder)
        close("tendon_output")
    form("tendon_output", kind, [field("folder", "Output folder", Path.home() / "Documents/CleanCAD/Tendon outputs"),
         field("allowance", "Extra allowance per tendon (mm)", 40), field("spare", "Spare per tendon (mm)", 0)], event)


def hardware():
    design = cc.app.design()
    values = dict(kind="Roller", diameter="9.8", root="9", width="2", grooves="2", pitch="1", groove_radius="0.25", seat="8",
                  profile="half-round", bearing="MF63", sites="0, 0, 0", plate="", radius="6", zone_width="6", zones="2",
                  bore="3", lip="1", cable="0.8", travel="90", entry="1.2")
    def make(v, target=None):
        if v["kind"] == "Roller":
            return td.roller(diameter=float(v["diameter"]), root_diameter=float(v["root"]), width=float(v["width"]),
                             grooves=int(v["grooves"]), pitch=float(v["pitch"]), groove_radius=float(v["groove_radius"]),
                             bearing_diameter=float(v["seat"]), profile=v["profile"])
        if v["kind"] == "Post kit":
            return td.post_kit(target, bearing=v["bearing"], sites=[xyz(line) for line in v["sites"].splitlines() if line.strip()],
                               plate=v["plate"].strip() or None)
        return td.capstan_part(radius=float(v["radius"]), zone_width=float(v["zone_width"]), zones=int(v["zones"]),
                               bore=float(v["bore"]), lip=float(v["lip"]), tendon_diameter=float(v["cable"]),
                               travel=float(v["travel"]), entry_diameter=float(v["entry"]))
    def event(action, incoming):
        if action == "cancel":
            close("tendon_hardware")
            return
        values.update(incoming)
        v = values
        if action == "fields":
            show()
            return
        target = None
        if v["kind"] == "Post kit" and v["plate"].strip():
            from cleancad.tendon.analysis import private_copy
            target = design if action == "ok" else private_copy(design)
        part = make(v, target)
        if action == "ok":
            if target is None:
                cc.app.show(part)
            close("tendon_hardware")
        else:
            image = str(Path(_scratch.name) / "hardware.png")
            cc.view.render(part, image, size=(600, 300))
            show(image)
    def show(image=None):
        v = values
        fields = [field("kind", "Part", v["kind"], choices=["Roller", "Post kit", "Capstan"])]
        if v["kind"] == "Roller":
            fields += [field(k, label, v[k]) for k,label in (("diameter", "Outer diameter (mm)"), ("root", "Root diameter (mm)"),
                       ("width", "Width (mm)"), ("grooves", "Grooves"), ("pitch", "Groove pitch (mm)"),
                       ("groove_radius", "Groove radius (mm)"), ("seat", "Bearing seat diameter (mm)"))]
            fields.append(field("profile", "Groove profile", v["profile"], choices=["half-round", "V", "U"]))
        elif v["kind"] == "Post kit":
            fields += [field("bearing", "Bearing", v["bearing"], choices=["MF63", "MF52"]),
                       field("sites", "Sites: x, y, plate top z (mm)", v["sites"], multiline=True),
                       field("plate", "Plate body name (optional)", v["plate"])]
        else:
            fields += [field(k, label, v[k]) for k,label in (("radius", "Winding radius (mm)"), ("zone_width", "Zone width (mm)"),
                       ("zones", "Zones"), ("bore", "Shaft bore (mm)"), ("lip", "Lip (mm)"), ("cable", "Tendon diameter (mm)"),
                       ("travel", "Required storage per zone (mm)"), ("entry", "Entry hole diameter (mm)"))]
        form("tendon_hardware", "Tendon Hardware", fields, event, image=image,
             note="Choose a part and press Fields. A named plate places the post kits and cuts tap holes in the current design; otherwise OK opens a new part.",
             buttons=[dict(id="fields", label="Fields"), dict(id="preview", label="Preview"), dict(id="ok", label="OK")])
    show()


def run(context):
    global _scratch
    if _commands:
        return
    _scratch = tempfile.TemporaryDirectory(prefix="cleancad-tendon-")
    for id, label, fn in (("new", "New Tendon", lambda: Editor(cc.app.design())), ("edit", "Edit Tendon", choose_edit),
                          ("analyse", "Analyse", analyse), ("sweep", "Sweep", sweep),
                          ("display", "Display", display),
                          ("rebind", "Rebind Joint References", rebind_references),
                          ("cut_list", "Cut List", lambda: outputs("Cut List")), ("routing_card", "Routing Card", lambda: outputs("Routing Card")),
                          ("hardware", "Hardware", hardware)):
        command = "tendon_" + id
        cc.app.add_command(command, label, fn, group="Tendons")
        _commands.append(command)


def stop(context):
    for job in _jobs:
        if not job.done:
            job.cancel()
    for id in list(_forms):
        close(id)
    for id in _commands:
        cc.app.remove_command(id)
    _commands.clear()
    _jobs.clear()
    if _scratch:
        _scratch.cleanup()

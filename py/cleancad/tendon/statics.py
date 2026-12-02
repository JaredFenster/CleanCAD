"""Quasistatic cable loads. Capstan friction is a sliding-limit bound, not equilibrium."""
import math

import numpy as np

from .analysis import Table, selected, private_copy, _drive, jacobian
from .geometry import positive
from .model import _state, get


def tension(design, tendons="all", *, force=None, motor_torque=None, motors=None, mu=None,
            direction="loss", supply_limit=30):
    """Span tensions and support loads in N; torque inputs are N mm.

    Specify a source force (scalar or tendon-name map), or motor torque and a
    motors map containing radius_mm and torque_constant_Nmm_per_A. Current is
    unknown without those motor constants. direction='loss' follows a pulling
    source, T_out=T_in exp(-mu theta); 'raise' gives the opposite sliding bound.
    A freely rotating bearing needs its measured effective friction input.
    """
    if (force is None) == (motor_torque is None):
        raise ValueError("provide either force (N) or motor_torque (N mm)")
    if direction not in ("loss", "raise"):
        raise ValueError("friction direction must be loss or raise")
    supply_limit = positive(supply_limit, "supply limit (A)")
    motors = motors or {}
    rows, currents, stretches = [], {}, {}
    for tendon in selected(design, tendons):
        motor = motors.get(tendon.name, {})
        radius = motor.get("radius_mm")
        torque = None
        if motor_torque is not None:
            if radius is None:
                raise ValueError("motor radius_mm missing for " + tendon.name)
            torque = positive(motor_torque[tendon.name], "motor torque (N mm)", zero=True)
            current = torque / positive(radius, "motor radius (mm)")
        else:
            current = positive(force[tendon.name] if isinstance(force, dict) else force, "source force (N)", zero=True)
            if radius is not None:
                torque = current * positive(radius, "motor radius (mm)")
        kt = motor.get("torque_constant_Nmm_per_A")
        currents[tendon.name] = torque / positive(kt, "torque constant (N mm/A)") if kt is not None and torque is not None else None
        solution = tendon.solve()
        contacts = {id(c["segment"]): c for c in solution.contacts}
        stretch = 0
        for i, segment in enumerate(solution.segments):
            before = current
            contact = contacts.get(id(segment))
            if contact is not None:
                element = tendon.data["path"][contact["element"]]
                friction = mu if mu is not None else element.get("mu")
                if friction is None:
                    counterface = element.get("counterface")
                    if counterface not in tendon.material.friction:
                        raise ValueError("specify mu or a known counterface for " + contact["name"])
                    friction = tendon.material.friction[counterface]
                friction = positive(friction, "friction coefficient", zero=True)
                exponent = friction * abs(segment.angle) * (1 if direction == "raise" else -1)
                current *= math.exp(exponent)
                incoming = solution.segments[i - 1].tangent(True) if i else segment.tangent()
                outgoing = solution.segments[i + 1].tangent() if i + 1 < len(solution.segments) else segment.tangent(True)
                load = -before * incoming + current * outgoing
                magnitude = float(np.linalg.norm(load))
                rows.append(dict(tendon=tendon.name, kind="contact", element=contact["element"] + 1,
                                 name=contact["name"], wrap_deg=contact["angle_deg"], mu=friction,
                                 tension_in_N=before, tension_out_N=current, load_N=magnitude,
                                 load_vector_N=load.tolist(), load_direction=(load / magnitude).tolist() if magnitude else [0, 0, 0]))
                # T varies exponentially with contact distance under this model.
                average = before * math.expm1(exponent) / exponent if abs(exponent) > 1e-10 else before
            else:
                average = current
                rows.append(dict(tendon=tendon.name, kind="span", element=segment.element + 1,
                                 length_mm=segment.length, tension_N=current,
                                 strength_ratio=tendon.material.breaking_load / current if current else None))
            stretch += average * segment.length / tendon.material.ea
        stretches[tendon.name] = stretch
    known = all(value is not None for value in currents.values())
    total = sum(currents.values()) if known else None
    return Table(rows, friction_model="sliding limit, " + direction, current_A=currents,
                 total_current_A=total, supply_limit_A=supply_limit,
                 supply_exceeded=(total > supply_limit) if known else None,
                 elastic_extension_mm=stretches, creep="not characterised")


def force_balance(design, joint_torques, *, tendons="all", step_deg=.05):
    'CleanCAD force balance.'
    ts = selected(design, tendons)
    joints = list(joint_torques)
    table = jacobian(design, [t.id for t in ts], joints, step_deg)
    matrix = np.array([[-next(r["moment_arm_mm_per_rad"] for r in table if r["tendon"] == t.name and r["joint"] == j)
                        for t in ts] for j in joints])
    target = np.asarray([joint_torques[j] for j in joints], float)
    if not np.isfinite(target).all():
        raise ValueError("joint torques must be finite (N mm)")
    values = np.linalg.lstsq(matrix, target, rcond=None)[0]
    residual = float(np.linalg.norm(matrix @ values - target))
    if np.any(values < -1e-8) or residual > 1e-6 * max(1, np.linalg.norm(target)):
        raise ValueError("target cannot be supported by the minimum-norm nonnegative cable solution; choose active tendons/pretension")
    return Table([dict(tendon=t.name, tension_N=max(0, float(v))) for t, v in zip(ts, values)],
                 residual_Nmm=residual, method="minimum norm; friction neglected")


def endpoint_force(design, force_N, *, point_jacobian, tendons="all", step_deg=.05):
    """Resolve an endpoint force in N using a supplied mm/rad point Jacobian."""
    from .geometry import vector
    force = vector(force_N, "endpoint force (N)")
    torques = {joint: -float(np.dot(vector(column, "point Jacobian (mm/rad)"), force))
               for joint, column in point_jacobian.items()}
    if not torques:
        raise ValueError("point Jacobian needs at least one rotational joint")
    return force_balance(design, torques, tendons=tendons, step_deg=step_deg)


def antagonist_check(design, *, joint, range=(-45, 45), samples=19, pretension=None, background=True):
    """Fixed motor payout and linear EA: slack and breaking-load excess in N."""
    import cleancad as cc
    if samples < 2 or int(samples) != samples:
        raise ValueError("at least two samples required")
    if len(range) != 2 or not np.isfinite(range).all() or range[0] >= range[1]:
        raise ValueError("joint range must be two increasing finite angles (deg)")
    d = private_copy(design)
    pairs = _state(d)["pairs"]
    def run():
        rows = []
        for i, angle in enumerate(np.linspace(*range, int(samples))):
            cc.report("Antagonists: %.3f deg" % angle, done=i, total=samples)
            _drive(d, joint, float(angle))
            for pair in pairs:
                preload = positive(pair["pretension"] if pretension is None else pretension, "pretension (N)", zero=True)
                for id in (pair["a"], pair["b"]):
                    tendon = get(d, id)
                    rest = pair["reference_mm"][id] / (1 + preload / tendon.material.ea)
                    raw = tendon.material.ea * (tendon.length() / rest - 1)
                    rows.append(dict(pair=pair["name"], tendon=tendon.name, joint=joint, angle_deg=float(angle),
                                     tension_N=max(0, raw), slack_mm=max(0, rest - tendon.length()),
                                     over_tension_N=max(0, raw - tendon.material.breaking_load), pretension_N=preload))
        return Table(rows, sampled=True, assumption="fixed payout; linear EA; no creep")
    return cc.job(run, name="Tendon antagonist check") if background else run()

# Cable routing add-in

Run the bundled `tendon` add-in from **Utilities > Scripts and Add-ins**. It adds saved cable routes,
moving assembly attachments, guide geometry, clearance checks, length studies, tension estimates, and routing outputs.
Its Python API is `from cleancad import tendon as td`.

```python
import cleancad as cc
from cleancad import tendon as td

d = cc.Design("Cable example")
cable = td.create(d, "Cable", path=[td.anchor((0, 0, 0)), td.anchor((40, 0, 0))])
print(cable.length())
```

Routes can use anchors, free stations, circular guides, capstans and occurrence-local attachments. Edit them through
their handles; changes use the normal document undo and saved history. `td.import_routes` imports user-provided routes.
Hardware generators create editable rollers and cable hardware. Set dimensions for the actual application.

Use `td.clearance`, `td.sweep`, `td.jacobian`, and `td.joint_excursion` for geometric studies. Joint excursion requires
explicit joint names and angular ranges, for example `ranges={"Hinge": (-30, 30)}`. The add-in's Joint excursion action
uses its selected joint names and a -45 to 45 degree interval. Background jobs operate on copies; inspect their results
before applying changes to a design.

`td.tension` estimates sliding-friction losses. `td.force_balance` and `td.endpoint_force` use supplied load information;
endpoint force requires an explicit Cartesian joint Jacobian. Motor-current estimates require motor data. These are
bounded engineering calculations, not a full contact, elasticity or dynamic simulation.

`td.cut_list`, `td.routing_cards`, and `td.prebuild` report material lengths, routing instructions and checks. Unknown
terminations and unsupported geometry remain warnings; review outputs before manufacturing.

See [live deformation](../../docs/live-deformation.md) for native moving springs and spline cable envelopes,
and [physical deformation](../../docs/physical-deformation.md) for fixed-length hanging cables and spring readouts.

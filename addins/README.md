# CleanCAD add-ins

This folder contains add-ins shipped with CleanCAD. They appear in **Utilities >
Scripts and Add-ins** after building the app. Select an add-in and press **Run**;
use **Stop** to remove its commands, or the startup checkbox to load it next time.

| Add-in | Description |
| --- | --- |
| [tendon](tendon/README.md) | Saved tendon routes, moving assembly attachments, clearance, coupling, tension, hardware generators and build outputs |

For a small starting point, see [examples/addins](../examples/addins/README.md).
An add-in is a Python file or a directory with `__init__.py`, defining
`run(context)` and `stop(context)`. Commands are registered with
`cc.app.add_command(id, label, callback)` and removed in `stop`.

Personal add-ins live in the folder returned by `cleancad.addins.folder()`.
They take precedence over bundled add-ins with the same name. The environment
variable `CLEANCAD_ADDINS_DIR` can select another personal add-ins folder.

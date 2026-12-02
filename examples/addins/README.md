# Example add-ins

[hello_box.py](hello_box.py) is a complete, small CleanCAD add-in. It registers
**Utilities > Examples > Example Block**, creates a new coloured 40 x 24 x 8 mm
part in one undo step, and removes the command when stopped. It does not modify
an existing design or save files.

To try it:

1. In CleanCAD's Python REPL, run `from cleancad import addins; print(addins.folder())`.
2. Copy `hello_box.py` into that folder.
3. Open **Utilities > Scripts and Add-ins**, refresh, select **hello_box**, then
   press **Run**. Use **Example Block** on the Utilities tab.
4. Press **Stop** in Scripts and Add-ins to unregister the command.

For a development session, set `CLEANCAD_ADDINS_DIR` to this directory before
starting CleanCAD instead of copying the file. `addins.start("hello_box")` and
`addins.stop("hello_box")` provide the same lifecycle from Python.

Copy the file and change its command ID, label and modelling function to make
your own add-in. A directory with `__init__.py` uses the same `run(context)` /
`stop(context)` interface. Register callbacks in `run`; keep document edits inside
the callbacks, grouped with `d.transaction(...)` when they should undo together.

For a larger example with forms, picking, jobs and saved design data, see the
[Tendon add-in](../../addins/tendon/README.md) and its
[Python library](../../py/cleancad/tendon).

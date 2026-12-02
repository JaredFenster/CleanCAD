# Surfaces and solid bodies

The browser represents surfaces with an open-sheet icon and default names such as **Surface1**.
Solid bodies have a cube icon and names such as **Body1**. Custom names are preserved.
The geometry folder reads **Surfaces**, **Bodies**, or **Bodies and Surfaces**, according to its contents.
Existing folders, visibility choices and selected-object identities survive a change of geometry type.
The same icons and labels apply to geometry inside components and linked parts.

**Patch** closes an opening with a surface. **Stitch** joins selected surfaces at matching edges.
When the result encloses a valid closed volume, it becomes a solid automatically: its browser icon and generated
name change, and solid operations such as Fillet, Chamfer and extrusion from a planar face become available.
An open stitch remains a surface and reports that its open boundaries still need patching.
For an open sheet that needs wall thickness, use **Thicken** instead.
This closed-volume rule also applies in [Fusion's Stitch workflow](https://help.autodesk.com/cloudhelp/ENU/Fusion-Patch/files/SFC-STITCH.htm).

Disconnected stitch results remain separate objects. A closed box and a detached open sheet do not become one
nominal solid. Each region retains an input object's identity where the sewing history permits, so its name and
folder remain associated with that region. Consumed surfaces disappear from the browser. Undo restores them;
redo and save/reopen preserve the resulting types.

Python's `d.bodies` collection continues to include all geometry, with `kind` equal to `surface`, `solid`, or `mesh`.
Generated surface names work in selections and commands. Legacy `BodyN` references for unnamed surfaces remain
accepted for existing scripts; an explicit rename takes precedence. Saved files from earlier builds display their
surface labels immediately. Old Stitch caches rebuild to apply the separate-region behavior.

```python
d.patch("Top", [sketch.ref(curve) for curve in outline])
d.stitch("Closed housing", [b["id"] for b in d.bodies if b["kind"] == "surface"])
solid = next(b for b in d.bodies if b["kind"] == "solid")
d.fillet("Round edge", [d.edges(solid["id"]).first], 1)
```

Stitch does not infer missing caps or add thickness. Surfaces must meet within the selected tolerance and form
a valid enclosing shell. Invalid or non-manifold shells are never promoted to solids.

See the [release validation](validation.md) for regression coverage and platform scope.

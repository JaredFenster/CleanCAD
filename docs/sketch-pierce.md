# Pierce sketch constraint

Pierce holds a sketch point at the intersection of its sketch plane with an earlier spatial
curve, model edge or construction axis. It is useful for placing sweep and loft profiles on
guide curves. The point follows changes to the source and to captured occurrence placements.

While editing a sketch, choose **Constraints > Pierce**, then pick a point in the active sketch
and a visible curve, model edge or axis. Either pick order works; a point selected before starting
the command is retained. A Pierce marker appears beside the constrained point. Select and delete
the marker to remove the relation. Escape cancels unfinished picks. Conflicting constraints are
refused without changing the sketch.

```python
guide = d.sketch("Guide", "XZ")
line = guide.line((4, -10), (12, 10))
profile = d.sketch("Profile", "XY")
circle = profile.circle((6, 3), r=2)
relation = profile.pierce(circle.center, guide.ref(line))
# The circle center is now at (8, 0) in the XY sketch.
```

The second argument also accepts a generated curve handle, a helix, an edge from `d.edges()`,
or a construction axis. For a generated curve with several branches, choose one with `.ref(index)`.
The source must precede the target sketch in the same design; derive external geometry first.

For multiple crossings, Pierce initially chooses the one nearest the sketch point. Optional
`near=(u, v)` selects a different crossing using sketch-local coordinates. Subsequent rebuilds
choose the crossing nearest its stored normalized curve parameter, so translating a source does
not select a different crossing simply because it becomes closer in space. Changes to source
topology or the number of crossings may require deleting and reapplying the relation.

Curves and edges use their finite extents; construction axes are infinite. Coplanar curves have
no isolated Pierce point and are rejected: use Coincident for those. A source that no longer
meets the sketch plane reports a feature error and recovers when the intersection is restored.
Pierce supports native editing, undo/redo, save/reopen and the Python API.

Regression coverage: `tests/python/test_pierce.py` and `tests/app/pierce_ui.py`.
See [release validation](validation.md) for the public snapshot test scope and results.
The [SOLIDWORKS relation reference](https://help.solidworks.com/2026/english/solidworks/sldworks/c_Description_of_Sketch_Relations.htm)
describes the corresponding sketch relation.

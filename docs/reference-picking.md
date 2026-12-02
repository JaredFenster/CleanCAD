# Reference planes and hidden feature sources

When a tool asks for a plane, visible origin and construction planes take priority through bodies. The closest plane
under the cursor wins; hover and the click use the same ordered candidates. Clicking again in that plane field does
not cycle to a plane behind it. Select Other still provides deliberate access to overlapping candidates.

This applies to Mirror's plane fields, construction tools that request a plane, and Create Sketch's plane selection.
Fields that accept several kinds of targets, such as Extrude's Up To Object, retain normal depth ordering so a face
in front of a plane remains easy to select. Closing the tool restores ordinary selection. Origin-plane interiors now
use their actual depth instead of being marked hidden whenever any body is under the cursor.

Editing a feature temporarily shows its source sketches, with their browser eyes reflecting that visibility. Clicking
an eye or choosing Hide immediately removes the sketch's curves, points and profiles from drawing and picking, even
while the feature dialog stays open. Its existing profile selection remains part of the feature definition. You can
then pick an underlying face, body or plane. Folder visibility applies too.

Temporary visibility ends with the tool. Explicit Show/Hide choices made during the tool remain afterward. It does not
change the sketch definition, regenerate features or leak into another document's browser state.

The headless `reference_plane_picking_ui.py` script exercises real plane-field clicks, overlapping planes, native browser
eyes and an Extrude edited down to a face beneath its hidden source sketch. Existing pick-list, extrusion, mirror,
assembly-selection and quick-measure scripts cover the surrounding behavior.

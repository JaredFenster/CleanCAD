# CleanCAD Open CASCADE overlay

This is the OCCT 8.0.1 port from vcpkg baseline
`af839a44c17a927468f35c7a65e200aeba337da4`, with port revision 1 and
`0006-native-shell-openings.patch` added. The first five patches and port recipe
are unchanged from that baseline except for registering this additional patch.
The copied vcpkg files retain their MIT license in `LICENSE-vcpkg.txt`.

The additional patch changes the native `TKOffset` implementation:

- Unwrap an open periodic intersection around the original edge's interior
  before choosing its range, preserving the intended arc across a seam.
- Complete bounded 3D curves and pcurves when an extended edge's final range
  exceeds their domains. Use the existing offset-surface representation and
  retain the shared edge identity and periodic UV branch.

It does not cut opening prisms, reconstruct a shell with booleans, suppress
validity errors, or change wall surfaces. Existing application fallbacks remain
for other offset limitations; the periodic five-opening regression calls the
native public API directly.

`vcpkg-configuration.json` selects this overlay for ordinary and release builds.
Reconfigure with manifest installation enabled after pulling this change;
reusing an unpatched dependency directory with `VCPKG_MANIFEST_INSTALL=OFF`
does not install the repair. CI cache keys include the overlay files.

See [native shell validation](../../../docs/benchmarks/native-shell-kernel-validation.json)
and [shell behavior](../../../docs/fillet-edges-and-shell.md).

# SpaceMouse WASD

Preferences → SpaceMouse enables mouse-and-keyboard navigation inside CleanCAD.
No separate SpaceMouse WASD controller window or UDP connection is required.

Hold the forward mouse side button **over the model** and move the mouse to orbit.
W/S pan up/down, A/D pan left/right, Shift/Ctrl zoom in/out. Release to stop;
Escape cancels immediately. The wheel zooms by default, or can adjust speed.
Preferences also offers the back side button, keyboard activation, hold/toggle,
speed, and movement-key bindings. The keyboard trigger defaults to I.

On first use, Windows imports the existing `%APPDATA%/SpaceMouseWASD/config.json`
without changing that file. Other users must enable the feature in Preferences.
Normal CAD shortcuts work when navigation is inactive. Text fields, dialogs,
sketch editing and active modelling tools keep their normal input. Focus loss,
a document/pane change, disabling navigation or closing the application releases
input and restores the cursor. Camera motion never regenerates or edits geometry.

## Logitech M650

Enable **Read Logitech M650 physical side button directly** for Options+ setups
that turn a held button into a brief click. This supports the M650 through the
Bolt receiver and Bluetooth vendor interfaces identified by the original reader.
Other mice use ordinary Qt side-button input or an Options+ keyboard mapping.

CleanCAD starts a hidden, bundled HID reader automatically using its Python
runtime. There is no separate controller to open. Only blocking HID I/O runs in
that worker; camera motion and input filtering stay in CleanCAD's GUI thread.
The reader restores temporary button diversion when CleanCAD loses foreground
focus, when disabled, and when its parent pipe closes. It preserves remapping
and persistent flags. Disconnects release held navigation and reconnect later.
Close the old SpaceMouse controller before using the direct reader: two owners
of temporary diversion can interfere with one another.

The helper is currently Windows-only. Mouse/keyboard navigation is cross-platform;
Windows is the validation platform for this change. Headless tests suppress HID
access. `CLEANCAD_DISABLE_NATIVE_INPUT=1` also explicitly suppresses the reader.

## Implementation and attribution

`ui/src/SpaceMouse.cpp` integrates native camera navigation and preferences.
Motion is time-based, exponentially smoothed and bounded after event-loop stalls.
`ui/input/logitech_native.py` provides the M650 reader, with recorded-report and
disconnect regression tests. Its MIT copyright and permission notice is included
beside the reader and in the compiled resources.

Tests: `[spacemouse]` in `cc_keybinding_tests`; `tests/test_spacemouse_logitech.py`.
A hardware button press still requires a physical interaction; replaying recorded
M650 reports checks protocol handling, not the feel of the physical mouse.

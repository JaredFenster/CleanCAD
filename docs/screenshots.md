# Screenshots

Click the camera button in the top bar, or choose **Inspect > Screenshot**.

- **Background:** Pure white (RGB 255, 255, 255), Pure black (RGB 0, 0, 0), or Current background.
- **Capture:** Active view, or All views to include the four-view layout.
- **Include visible grid:** Include the ground or sketch grid when it is visible. Off by default.
- **Refresh preview:** Capture again after adjusting the camera or model.
- **Save PNG:** Save the preview at the viewport's full pixel resolution, including high-DPI pixels.
- **Copy Image:** Copy the same image to paste into another application.

The export contains the rendered model view, without the application's panels or view controls.
Visible geometry, annotations and selection highlights are retained; clear selections or hide unwanted
geometry before refreshing. Solid backgrounds are rendered behind the model, so antialiased edges blend
into the chosen color. The viewport theme, grid settings, camera framing and model are not changed.

The dialog remembers its background, grid and view choices and the last successful save folder.
It saves or copies exactly the preview shown. If you switch documents, close and reopen Screenshot
to capture the new document. PNG encoding and file writing run in the background; a failed save
leaves an existing destination file intact.

The command ID is `screenshot`. It and the dialog controls can be assigned in Preferences > Keybindings.
The existing Python `cc.app.screenshot()` keeps its current behavior.

## Validation

On Windows/D3D11, `tests/app/screenshot_ui.py` passes 35 checks at both 100% and 150% display
scaling. Checks cover exact white/black background samples, unchanged opaque model colors,
grid inclusion, multi-view output, save cancellation/failure/retry, preference reuse, graphics
reset, document switching and unchanged workspace pixels, undo depth and rebuild count.
The actual white/black dialog previews were also visually inspected.

The Windows build and all 141 CTest cases pass, as do `display_controls_ui`, `view_navigation_ui`,
`graphics_reset_ui` and `keybindings_ui`. Reports are in `build/validation/screenshots-windows`,
`screenshots-windows-final` and `screenshots-hidpi`. The initial screenshot test had a grid-mismatched
comparison and an invalid REPL-release call in its isolated `--python` teardown; both were corrected
before the final runs. The optional Windows headless OpenGL runs could not create a graphics device,
including for the existing graphics-reset test (`build/validation/screenshots-opengl`). Linux/Vulkan
and native clipboard pasting into another application were not tested in this change.

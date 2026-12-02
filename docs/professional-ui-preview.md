# Professional interface and workspace themes

Preferences → **Interface** changes the toolbar and workspace immediately:

- 24 px tool icons by default; 20, 28 and 32 px are also available.
- Tool names below icons, with an option to turn labels off. Existing pins, command menus and shortcuts remain available.
- **Workbench** places command properties below the browser; **Precision** places them on the right.
- Context cursor badges identify faces, edges, vertices, navigation and active feature tools. Sketch tools use a crosshair;
  feature drag handles retain their grab cursors. Badges can be disabled.

Preferences > **Theme** offers four complete workspaces with previews:

- **Studio:** cool light panels and a neutral grey canvas (default).
- **Drafting:** warm white panels and a paper-like canvas.
- **Graphite:** balanced charcoal panels.
- **Carbon:** deeper neutral charcoal surfaces.

All four use steel model defaults, restrained blue operation cues and amber modified faces. Grid lines are quieter,
and panels, fields, menus and the timeline follow the chosen workspace. Colour retains its meaning for sketch states,
axes, selection and errors. The former colour-combination presets are replaced by these complete themes;
individual body/accent choices remain under the collapsed **Custom colours** section.
Legacy preferences migrate to Studio or Graphite according to their light/dark mode. Explicit model appearances
and materials remain unchanged. Once selected, a theme and its custom overrides persist across restarts.
The Light/Dark command pairs Studio with Graphite and Drafting with Carbon.

Python: `cc.app.theme(preset="studio")` (or `drafting`, `graphite`, `carbon`). Existing mode, body, accent and usage
arguments and the four-field return dictionary remain compatible. `cc.app.ui_state()["theme_profile"]` identifies
the workspace. Changing themes does not add undo steps or rebuild model geometry.

The toolbar scrolls horizontally if its pinned commands exceed the available width.

The cursor uses the view's existing hover result and cached artwork; it performs no additional geometry picks or rebuilds.
Interface preferences do not edit the design or add undo steps.

Regression coverage: `tests/app/professional_ui.py`, the theme/icon C++ checks, existing theme, shortcut, feature and
navigation UI checks. All UI checks use the isolated headless runner in `scripts/test.py`.


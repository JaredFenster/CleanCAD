# Split editors and detached windows

Drag a document tab out of its tab strip. CleanCAD shows a drop target:

- Drop near a model area's left, right, top or bottom edge to split that window into two editors.
- Drop over another editor's tab strip or centre to move the document into that tab group.
- Drop outside the CleanCAD windows to create a separate window. Move it to another monitor normally.
- Press Escape during the drag to cancel. Drag within the tab strip to reorder tabs.

While dragging, large labelled targets appear in the centre: **Split left/right/above/below** and **Join tabs**.
The outer 28% of each model area's width/height also accepts a split, so the pointer does not need to reach an exact
edge. The preview is excluded from destination-window hit-testing and stays stable as the pointer moves over it.

Each window supports two editors, separated by a resizable divider. In an already split window, drop into the
desired editor to move the tab there. Each editor has its own browser, timeline, tools, camera and selection.
Keyboard commands act in the editor receiving input; custom keybindings are shared across editors and inherited
by new windows. This is for different documents. The existing Multiple Views command still provides several cameras
on the same document.

The tab menu also offers **Split Right**, **Split Below**, **Move to New Window** and **Move to Main Window**.
These actions are available in the keybinding manager and Command Search. Their command IDs are `split_right`,
`split_below`, `move_to_new_window` and `move_to_main_window`.

Closing a detached window returns its documents as background tabs in the main window, preserving unsaved edits and
the main editor's current document, unfinished tool and agent ownership. Closing a document's
tab still uses the ordinary Save/Discard/Cancel prompt. Finish an active tool, dialog or transaction before moving
its document; moving another document does not finish the tools left open elsewhere. A running agent's tab cannot
be moved by the user until that step finishes. An idle reservation moves with its document.

Saved open files retain their tab groups, split direction/divider proportions and detached-window positions on the
next start. A detached window on a monitor that is no longer connected returns to an available screen. Unsaved
documents continue to appear in the Recovery Manager instead of becoming restored tabs. The original main window
closes the whole workspace; closing secondary windows only returns their tabs.

## Implementation and automation

All editors run in one application process. A document is moved as the same shared document object, retaining its
UUID, undo history, crash journal, saved path, agent reservation and completed geometry. Moving does not save, reopen,
clone or regenerate the model. Each document has one editor owner, so result callbacks and live assembly listeners
always address its current viewport. The extra editor needs its own render surface and first GPU frame; creating a
window is not guaranteed to complete within the ordinary 250 ms input budget.

The workspace coordinator owns session persistence, recovery and the updater. Individual editors own tools and
input filters. Native keys, timeline Delete, feature value typing, Tab, busy-input protection and menu dispatch are
scoped to their editor. Global add-in commands and keybinding edits propagate to all editors.

An agent's existing Design handle and REPL editing target follow a moved document. Activating another editor does
not retarget that agent. View calls work when its target is the active tab in its own editor, including a detached
window. `cc.app.designs()` lists documents from all editors. `cc.app.ui_state()['workspace']` reports editor IDs,
top-level window IDs, tab groups, desktop rectangles and drag state. Pane IDs are session identifiers, not saved
document references.

For headless UI tests, `cc.app.post_input` accepts an optional `pane` ID. This can deliver user input to another
editor while the script keeps its own target. `close_window`, `activate_window` and `move_window` exercise ordinary
window operations; a move uses global desktop coordinates. Whole-window screenshots composite every editor's
native viewport. Tests use private application instances and do not change monitor, driver, networking or
remote-access settings.

Public snapshot validation is recorded in [release validation](validation.md).
The wider targets and background return on close are covered by the [release validation](validation.md).

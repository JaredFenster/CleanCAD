# Recovery and startup

If CleanCAD finds unsaved work from an earlier session, it opens the **Recovery Manager**. The list shows each document,
its original file (or “Never saved”), the journal's last change time and any read error. Recovery entries stay separate
from your document tabs.

- **Save As…** writes the recovered work to the file you choose. The suggested name ends in “recovered”; the original
  saved file stays in place. Choose a different destination if the original is already open or reserved by an agent.
  The journal and its geometry cache are removed only after saving succeeds. Saving a recovery does not add a tab;
  use File → Open when you want to work on the saved copy.
- **Delete Recovery** asks for confirmation and deletes that recovery's journal and cache. It never deletes the original
  `.ccd` or `.cca` file.
- **Later**, closing the manager, or closing CleanCAD keeps unresolved recoveries for another time. Reopen the window
  with **Help → Recovery Manager**; this command also appears in the keybinding manager.

Scanning and recovery/saving run on a dedicated worker, independently of the window and the agent script thread. You
can work in another document while they run. Close CleanCAD after an active save finishes. A cancelled or failed save
keeps the recovery. An operation that cannot be replayed stops recovery with an error instead of quietly discarding
that edit; the journal stays available for repair or a newer build. An incomplete last journal line from a crash still
recovers all complete operations before it. Damaged entries remain listed and can be explicitly deleted.

New journals record the owning process so another running CleanCAD instance's work is not offered as a recovery.
The process must also predate the journal; an OS-reused process ID cannot hide an old recovery.
Recovery actions also use a per-journal lock and recheck the journal's timestamp and size before removing it.

## Which tabs reopen

Ordinary saved documents reopen only from the previous session's open-tab list. Closing a tab removes it from that
list, and an old active-file preference cannot add a tab. Unchanged leftover journals are not another source of tabs.
Modified or never-saved documents are offered in the Recovery Manager. Session preferences update when tabs open,
close, move or switch and when the window reflects saved/modified state; closing the app writes the final list.
An explicit file on the command line opens that file and still offers recoveries. `--no-recover` disables both startup
restoration and the automatic recovery window, without changing the user's saved session.

`ui_state()["recovery"]` reports the manager's visibility, scan/busy state and entries for agents and tests.
`tests/app/recovery_manager_ui.py` runs separate private app processes through normal exits and an abrupt exit. It checks
the actual controls, cancelled/failed saves, failed replay, deletion, original-file preservation, deferred entries,
active-instance exclusions and exact tab restoration. The updater's real restart test also saves unsaved work through
the manager after relaunch. `tests/test_document.cpp` verifies that replay failure leaves its source journal intact.

See [release validation](validation.md) for the public snapshot test scope and results.

# Assembly agent overview

**File → Assembly Agents** shows the current design and its linked files, including parts inside subassemblies.
It also appears in the restricted File menu while an agent owns the active tab. The command `assembly_agents`
is available in the keybinding manager. Opening or refreshing the overview reserves nothing and rebuilds no geometry.

Each file appears once, even when several assemblies use it. The columns show:

* **Agent**: available, working, or reserved between entries. Hidden agent documents are included.
* **Edits**: saved, unsaved, not saved yet, or unavailable.
* **Reference**: current, needs update, pinned, linked assembly sketch, missing, unreadable, or mixed.
* **File**: full path. Row tooltips list every parent/reference that uses it and each link's individual state.

Ownership and unsaved flags refresh twice a second while the panel is visible. **Refresh references** scans saved
files in a background worker. A part's unsaved edits do not make its saved reference out of date: save the part first.
The panel reports when the parent has changed since the scan. Disk status describes that scan; refresh after saves,
updates, renames or files changed outside CleanCAD.

**Open selected file** uses normal tab navigation. It respects the existing agent protection when opening a reserved
file. **Reference Manager** opens the existing update tools; it requires returning to the parent tab and releasing any
parent reservation. The overview never saves children, releases another agent, or updates the assembly automatically.

## Python

```python
report = cc.app.assembly_agents("Example assembly")
for file in report["files"]:
    print(file["name"], file["agent"], file["edit_state"], file["reference_state"])

# Also works on a Design or a frozen inspection snapshot, including outside the window:
report = d.assembly_agents()
```

The app helper uses the last completed root definition, like `cc.app.inspect()`. Calling the Design method uses that
handle's definition. Linked definitions below the root come from saved files. Neither call claims the root or children,
switches tabs, changes the REPL target, or builds geometry. File reads run on the calling/script thread, away from the
window thread. Open-tab metadata and reservations supply live dirty flags; a closed file without an agent owner is
described only by its saved state. Rows include `used_by` entries for individual link versions and states.

Use a different REPL and linked part file for each agent. Each agent should finish its batch, inspect, save, and release
through its original REPL. One coordinator can then update the parent once. The existing whole-file reservation rules
remain in force; two agents cannot edit the same part or assembly file simultaneously.

## Cost and limits

The panel keeps one scan worker; repeated refresh requests during a scan do not queue more workers. It retains immutable
definitions and small status records, not regenerated geometry. Traversal loads at most 512 unique linked definitions
and 64 levels, reporting a limited result when reached. Shared dependencies are visited once, cycles are bounded, and
pinned links and assembly-sketch back references keep their existing update semantics. Native file reads already in
progress finish before cancellation is observed. A scan is an observation across files, not an atomic multi-file snapshot.

Change Review and Repair Guide now name their document in the title and switch source when explicitly invoked in a
different tab. Restoring a checkpoint requires returning to that document and finishing its transaction.

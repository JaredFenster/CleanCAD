# Draw instructions for agents

Click **Mark up for Agent** beside the notification bell, or use **Inspect → Mark up for Agent**.
The command `agent_markup` is available in Command Search and the keybinding manager.

The editor captures the current model view. Draw with **Pen**, **Arrow** or **Circle**, choose an ink colour,
and describe the change in the text box. **Undo mark** and **Clear marks** affect only these annotations.
**Ctrl+Z** undoes a mark while the drawing canvas has focus; in the text box it undoes text edits.
**Add to agent inbox** saves the marked image and instructions. Close and reopen the editor to capture another
angle or create another request. The inbox lists pending and resolved requests for that design; hover a row to
read the complete instruction and agent reply. **Copy request for agent** copies a prompt identifying the request.
Deleting a request asks first and removes only that request and its image.

The drawing surface is a captured image, not editable CAD geometry. Its camera and the displayed meshes are
frozen together, so a running agent cannot move the meaning of an arrow while the user draws. Markup works on
an agent-reserved tab, including while its script runs, without changing ownership or finishing another editor's
tool. The snapshot captures the displayed pose, including uncaptured assembly movement. Close and reopen to
capture subsequent changes; marks do not follow later camera or model changes.

## Agent workflow

Read pending requests at the start of a task and between modelling batches:

```python
import cleancad as cc
requests = cc.app.markups()                       # all pending requests in this app's inbox
requests = cc.app.markups(document="Bracket")     # name, UUID or exact saved path
request = cc.app.markup(requests[0]["id"])
print(request["message"], request["image_path"])
# Read the PNG with your image tool, inspect the current design, then make and verify the requested edit.
cc.app.resolve_markup(request["id"], "Updated the thickness and checked the mounting holes.")
```

`cc.app.markups(status=None)` includes resolved entries. `cc.app.reopen_markup(id)` returns one to pending.
`cc.app.agent()["markup_inbox"]` reports pending/count, loaded/busy/error and the storage folder for an attached
REPL. The inbox functions do not reserve, edit or retarget documents, including after `cc.app.release()`.
Finish ordinary saves and inspection, then release modelling reservations in that same REPL before waiting.

Each request contains:

- `message`, `id`, creation/update times, `status` and the agent's `reply`;
- `image_path`, `image_available`, pixel size, and normalized vector `strokes` with their ink colour/tool;
- document name, UUID, saved path, displayed rebuild generation and `pending_rebuild` at capture;
- camera position/orientation/projection and original viewport size;
- sampled body/occurrence/face references and world-space points associated with the marks.

Reference sampling uses the frozen display meshes. Arrows include their endpoint; circles sample their centre
and perimeter; pen strokes sample their path. These identify nearby visible faces, not an exact semantic selection
of every face inside an outline. Hidden geometry is not selected. References are from the captured generation and
may become stale after an edit: inspect the current design and verify identity before using their topology indices.
An agent should read the picture and instruction together. On a WSL REPL attached to Windows, `image_path` is a
Windows path; translate its drive to `/mnt/<drive>/...` when using a WSL image/file tool.

The inbox makes requests available to agents; it does not start an AI job or interrupt a running REPL entry.
Agents following the project instructions poll it between batches. Copy the request into the agent's chat to
explicitly direct an idle agent to it.

## Persistence and responsiveness

Requests live beside CleanCAD's recovery folder in `agent-markups`, respecting `CLEANCAD_STATE_DIR` for isolated
instances. They survive application restarts but are not embedded in `.ccd`/`.cca` files or uploaded to a service.
Keep the image and JSON together when copying a request to another computer. Separate app processes load their
own inbox cache at startup; independent REPLs in one app share its live inbox.

The UI captures the current renderer frame without waiting for a model rebuild or mesh refinement. Mesh data is
shared with the frozen picking scene; no features are regenerated. PNG encoding and normal inbox reads/writes run
on one background worker. Python waits for completion on its script thread. A failed write keeps the prior request,
reports an error, and leaves the editor's drawing available to retry. Damaged JSON is left on disk and reported while
valid entries remain readable. Writes use atomic replacement; application shutdown joins any pending inbox work.

The image is limited to 2048 pixels on its longest side, with at most 80 strokes, 2048 points per stroke, 128 combined
geometry references and 1 MiB of metadata per request. The inbox retains up to 512 requests; delete old ones when full.
These are bounds on communication data, not limits on the source model.

Validation: [release validation](validation.md).

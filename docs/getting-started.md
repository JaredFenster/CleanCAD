# Build and run CleanCAD

CleanCAD supports native Windows, native Linux and WSLg. The main [README](../README.md) introduces
the modelling workflows; [AGENTS.md](../AGENTS.md) documents the Python API and agent connections.

## Dependencies

OCCT 8.0.1, Eigen, spdlog, Catch2, nlohmann-json and miniz come from vcpkg, pinned by the
`builtin-baseline` in [vcpkg.json](../vcpkg.json). Qt 6.11.3 uses aqtinstall prebuilts.
The [OCCT overlay](../packaging/ports/opencascade/README.md) applies CleanCAD's
native shell repairs. Keep vcpkg manifest installation enabled when updating
dependencies; an older installed OCCT library does not contain these repairs.
The presets use CPython 3.12.16 with a virtual environment containing nanobind, numpy and pytest:

```bash
uv venv -p 3.12.16 ~/dev/cleancad-py
uv pip install -p ~/dev/cleancad-py nanobind numpy pytest
```

See [CMakePresets.json](../CMakePresets.json) for the configured paths.

## Windows

Use MSVC from Visual Studio, vcpkg at `%USERPROFILE%\dev\vcpkg`, and Qt at
`%USERPROFILE%\Qt\6.11.3\msvc2022_64`:

```powershell
scripts\build-windows.ps1
scripts\run-windows.ps1
scripts\run-windows.ps1 --python examples/parametric_mount.py
```

The default Windows graphics backend is D3D11. `--api d3d12|vulkan|opengl` selects another backend
when supported by the build and machine.

## Linux / WSL

Use GCC 13+, CMake and Ninja, with vcpkg at `~/dev/vcpkg` and Qt at `~/Qt/6.11.3/gcc_64`:

```bash
scripts/build-linux.sh
scripts/run-linux.sh
scripts/run-linux.sh --python examples/parametric_mount.py
```

The automatic backend is Vulkan on native Linux and OpenGL on WSLg. WSLg may throttle windows
that it considers hidden; measure interactive frame rates on a visible native window.

## Selection and navigation

Edges near the pointer take priority over the face they bound. Ctrl/Shift support multi-selection.
Drag left to right for a selection window, right to left for a crossing window. Selection filters
restrict picks to bodies, faces or edges; Esc clears the selection.

In an assembly with no active dialog, tool or sketch, a single body/face click selects its lowest-level
part file, including all its bodies. Double-click selects the individual body. Edge double-click still
selects a tangent chain; dialogs retain their usual geometry picks.

View → Navigation selects a preset. These are the defaults; use Preferences → Keybindings to customize
supported commands and activities.

| Action | SolidWorks preset (default) | Fusion preset |
| --- | --- | --- |
| Orbit | Middle drag | Shift + middle drag |
| Pan | Ctrl + middle drag | Middle drag |
| Zoom | Wheel; Shift + middle drag | Wheel |
| Fit | Double-click middle; F6 | Double-click middle; F6 |
| Home | Home | Home |

World coordinates are Z-up. Preferences → Interface and Theme control the workspace layout,
tool sizes, labels, cursor badges and colours.

The top-bar camera button opens [Screenshot](screenshots.md): choose a pure white, pure black or
current background, preview the model view, then save a PNG or copy the image to the clipboard.

## Python and MCP

`--python file.py` and `--exec "code"` run inside the app. Install the optional [MCP server](mcp.md)
to connect an AI client. [AGENTS.md](../AGENTS.md) describes the full Python API and agent workflow.

The local bridge listens on `127.0.0.1` and uses the token in `bridge.json` in the app's state directory.
`--no-bridge-server` disables it. Use a separate `CLEANCAD_STATE_DIR` for tests or isolated app instances.

Multiple agents can attach to the same app with separate MCP sessions or bridge connections. Each connection keeps its own Python variables
and target document. Name it with `cc.app.agent("Mechanism")`, then use `d = cc.app.design("Part name")` to reserve an open
file. A small agent icon on its tab names the owner in its tooltip. Reservations persist between commands; another agent
cannot edit that file until its owner calls `cc.app.release(d)` or disconnects. `cc.app.release()` releases all its files.
You can also release an idle reservation from the tab's right-click menu. Other unreserved tabs stay editable throughout.
Entries execute one at a time; a disconnect rolls back unfinished transactions and keeps completed edits.

Agents should send `cc.app.release()` through the same REPL after their final save and inspection, before replying to
you or waiting for another prompt. `cc.app.agent()["documents"]` should then be empty. Keeping a REPL connected does not
need to keep its files reserved; the next edit reserves them again. This handoff is required in [AGENTS.md](../AGENTS.md).

## Tests and diagnostics

Use the build's Python 3.12 environment:

```bash
python scripts/test.py                         # CTest + Python/UI smoke checks
python scripts/test.py --suite full            # full Python and self-contained UI selection
python scripts/test.py --tests keybindings_ui theme_presets_ui
```

Use `--build-dir` for a nonstandard build and `--output` to choose the report directory. UI tests run
headlessly in private state; Linux uses a private Xvfb. Reports include logs, screenshots and JUnit files.
Pure API tests can also run with `PYTHONPATH=<build>/py <venv-python> -m pytest tests/python`.

Useful app arguments:

| Argument | Purpose |
| --- | --- |
| `design.ccd` | Open a part; `.cca` opens an assembly. |
| `--size 1400x900` | Set the initial window size. |
| `--screenshot out.png` | Save after the design builds, then exit. |
| `--no-recover` | Start without restoring recovery journals. |
| `--bench 600` | Orbit for 600 frames and print timing data. |
| `--demo N` | Generate an N × N instance grid for a benchmark. |
| `--assembly 100x5` | Generate 100 different parts with five copies each. |
| `--animate 50` | Animate 50 instances. |

Rendering experiments can use `CLEANCAD_MSAA=1|2|4|8`, `CLEANCAD_NO_EDGES=1`,
`CLEANCAD_NO_SILHOUETTES=1`, `CLEANCAD_SIL_ALL=1` or `CLEANCAD_SIL_CLUSTERS=1`.
These are diagnostic overrides; the normal defaults include edges and silhouettes.

Tessellation caches are stored in `%LOCALAPPDATA%\CleanCAD\cache\meshes` on Windows or
`~/.cache/cleancad/meshes` on Linux, and are trimmed to 2 GB. They can be regenerated.
Recovery journals live under `%LOCALAPPDATA%\CleanCAD\recovery` or
`~/.local/state/cleancad/recovery`; recovery includes the document's undo history.

## Source layout

| Directory | Responsibility |
| --- | --- |
| `core/kernel` | OpenCASCADE geometry, topology and tessellation. |
| `core/sketch` | Sketch geometry, constraints and solving. |
| `core/assembly` | Joints, limits, motion and assembly solving. |
| `core/doc` | Parameters, features, regeneration, operations, undo, journals and files. |
| `py` | Native bindings, the `cleancad` package, embedding and bridge. |
| `render` | Native Qt RHI viewport, GPU instancing, culling and CPU BVH picking. |
| `ui` | Ribbon, browser, tools, dialogs, keybindings and workspace. |
| `app` | Application startup and integration. |
| `addins` | Bundled extensions, including the tendon add-in. |
| `tests`, `scripts` | C++/Python/UI checks, builds, benchmarks and automation helpers. |

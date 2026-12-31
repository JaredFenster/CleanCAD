# CleanCAD 1.1.1

**Parametric CAD for clean, intentional modelling.**

CleanCAD is a native desktop CAD application for Windows and Linux, built for hands-on mechanical design
and AI assistance through MCP. Constrain a sketch, drive a part with parameters, assemble a mechanism, or
let a connected AI agent work on the same document and feature history.

[Download CleanCAD 1.1.1](https://github.com/JaredFenster/CleanCAD/releases/tag/v1.1.1) | [Release notes](docs/releases/1.1.1.md) | [Build & run](docs/getting-started.md) · [Connect through MCP](docs/mcp.md) ·
[Example model](examples/parametric_mount.py)

<p align="center">
  <img src="docs/images/cleancad-ferrari-v12.png" width="49%" alt="">
  <img src="docs/images/cleancad-suspension.png" width="49%" alt="">
</p>

![CleanCAD in Carbon dark mode: a parametric mounting plate with a raised boss, rounded corners, mounting holes, named sketches and an editable feature timeline.](docs/images/workspace-carbon.png)

*An actual CleanCAD window. The [mounting plate example](examples/parametric_mount.py) generates this model and its feature history.*

## What CleanCAD is good at

**Connect an AI client:** the optional [CleanCAD MCP server](docs/mcp.md) provides live
model editing, independent agent sessions, read-only inspection, images and file handoff.

| Workflow | What you get |
| --- | --- |
| **Parts with design intent** | Constrained sketches, dimensions with units, named parameters and expressions, and an editable feature timeline. |
| **A workflow you can bind** | One searchable keybinding manager for commands, tool options, fields, navigation, joint jogs and context-menu actions. |
| **AI assistance through MCP** | A connected AI agent can inspect and edit the design in the window, with normal undo and history. |
| **Mechanical assemblies** | Part references, nested assemblies, joints, limits, locks, motion links, poses and closed-loop solving. |
| **Projects in Git** | [Save a Git project copy](docs/git-projects.md) with portable part and assembly links. Use **File → Git Project** to compare versions in 3D, check references, stage, commit and sync. |
| **Live flexible components** | [Joint-driven springs and spline cables](docs/live-deformation.md), plus [fixed-length hanging cables and spring force readouts](docs/physical-deformation.md), updated natively during motion. |
| **Iterating without rebuilding everything** | Deferred batches, incremental feature reuse, cached tessellation and assembly movement that updates transforms. |
| **Materials and custom skins** | [Textured finishes, polished metal, curved image decals and paintable body UV templates](docs/appearances-and-skins.md), through the native panels or MCP. |
| **Checking the result** | Measurement, interference, mass properties and [saved design checks](docs/design-checks.md) that report failures as the design changes. |
| **Understanding changes and failures** | [Change Review](docs/change-review.md) compares session checkpoints; the [Repair Guide](docs/repair-guide.md) explains failed dependencies and helps replace broken references. |
| **Several agents on one assembly** | [File reservations and read-only assembly inspection](docs/multi-agent-assemblies.md), with an [Assembly Agents overview](docs/assembly-agent-overview.md) of owners, unsaved parts and outdated references. |

## Built on clean CAD fundamentals

Clean cadding means making a model that communicates **why it has its shape**, and how it should behave
when a dimension changes. CleanCAD puts those fundamentals in the modelling workflow:

- **Constrain intent.** Use geometric relationships and dimensions. The sketch solver reports remaining
  degrees of freedom, redundant constraints and conflicts, so you can work toward fully constrained sketches.
- **Name what matters.** Give parameters, sketches, features and parts meaningful names. Expressions
  such as `width / 2 - edge_margin` keep a hole's position tied to the design.
- **Keep history understandable.** Inspect, edit, roll back, reorder or suppress features. Use construction
  geometry and explicit references to express dependencies.
- **Use proper geometry and units.** Parts are built on OpenCASCADE boundary-representation geometry;
  dimensions and expressions carry units. A display-unit change does not rescale the model.
- **Keep changes reversible.** Document operations share undo/redo and transactions. Edits are journaled
  for recovery, and feature errors remain visible in the timeline.

![A fully constrained plate outline in CleanCAD, showing parameter-driven width, depth and bore diameter, geometric constraints and the sketch palette.](docs/images/constrained-sketch.png)

*The example's outline, mounting-hole layout and boss section are fully constrained. Change the width;
the mounting holes keep their specified distance from the edges.*

## Bind the whole workflow

Keyboard customization goes well beyond the main toolbar. **Preferences → Keybindings** brings commands,
tool options, editable values, buttons, toggles, menu actions and activities into one catalogue.

- Assign primary and alternate bindings, including multi-stroke chords.
- Bind a tool option directly, set a field to a chosen value, or increment a joint jog.
- Search by action, context, shortcut or stable command ID.
- Check conflicts before applying changes; import and export profiles as JSON.
- Use the same binding in the right context: **Mirror runs sketch Mirror while sketching and solid Mirror
  outside a sketch.** Patterns and other shared tools follow the same rule.

Bindings respect the current tool, selection and availability. Context-specific actions become available
when their context exists, and text fields retain normal typing.

![CleanCAD's keybinding manager, showing Mirror assigned to Shift+X for Model / Sketch, alongside bindable mirror tool options.](docs/images/keybindings.png)

## Work with AI through MCP

Connect a compatible AI client using the optional [CleanCAD MCP server](docs/mcp.md). An agent can inspect
and edit the **live design**, creating normal parameters, sketches and features that you can inspect and
continue editing by hand. Model changes retain undo, feature history and crash recovery.

With the [example mounting plate](examples/parametric_mount.py) open, ask your connected agent:

> Make the plate 95 mm wide and 60 mm deep, and set the boss height to 22 mm. Keep the existing
> constraints and hole offsets. Check the result, save it, and return the document to me.

Each agent gets its own work session. Document reservations prevent two agents from editing the same file;
you can keep working in another file while an agent models. Agents can inspect an assembly without reserving it,
work on separate linked parts, and release ownership after saving and checking their results.
**File → Assembly Agents** shows who owns each linked file.

See [MCP setup and tools](docs/mcp.md) and the [agent workflow](AGENTS.md). CleanCAD provides the CAD tools;
the connected AI client supplies the agent.

## Rebuild what changed

CleanCAD reuses eligible unchanged feature results and cached meshes. Assembly motion updates instance
transforms without rebuilding part geometry. Build reports make expensive work visible.

See [release validation](docs/validation.md) for the checks performed on this source.

## A workspace that stays out of the way

Compact labelled tools, contextual cursor cues, familiar SolidWorks/Fusion navigation presets, and a
choice of properties below the browser or on the right. Tool icons default to 24 px and can be resized.

**Studio, Drafting, Graphite and Carbon** coordinate the panels, canvas, fields and timeline. Custom
colours remain available; sketch states, axes and selection keep their meanings.

<details>
<summary>See Graphite and the theme picker</summary>

![The same mounting plate in CleanCAD's Graphite dark theme, with neutral charcoal panels and restrained blue and amber tool accents.](docs/images/workspace-graphite.png)

![Preferences showing the Studio, Drafting, Graphite and Carbon workspace previews.](docs/images/themes.png)

</details>

## Build and explore

CleanCAD is built from source with **C++20, Qt 6 and OpenCASCADE**. Windows and
Linux/WSL builds use pinned dependencies; the test runner supports isolated headless UI checks.

- [Build instructions, navigation and testing](docs/getting-started.md)
- [In-app updates and restart recovery](docs/updating.md)
- [Recovery Manager and startup tabs](docs/recovery.md)
- [Plane picking and hiding feature source sketches](docs/reference-picking.md)
- [Runnable parametric mounting plate](examples/parametric_mount.py)
- [MCP setup and tools](docs/mcp.md)
- [Agent workflow guide](AGENTS.md)
- [Add-ins, including tendon modelling and analysis](addins/README.md)
- [Write an add-in](examples/addins/README.md)
- [Interface and theme settings](docs/professional-ui-preview.md)

Screenshots are captured from the application, using a generated example rather than private project
files. [Capture instructions and provenance](docs/images/README.md).

## License

Copyright (c) 2026 Jared Fenster. CleanCAD is licensed under the
[GNU General Public License, version 3 or later](LICENSE) (`GPL-3.0-or-later`).
Third-party material retains its own license and notices; see [NOTICE](NOTICE) and the
`licenses` directory included with packaged releases.

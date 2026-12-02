# Updating CleanCAD

CleanCAD checks GitHub shortly after startup and every six hours. When `main` has a newer build, an **Update available**
notice appears at the top right. Open it, choose **Download update**, and keep working while CleanCAD prepares the update.
Once it is verified, the button becomes **Restart CleanCAD**. You can also use **Help → Check for Updates**; that command
and the update dialog's buttons can be assigned shortcuts in the keybinding manager.

The update dialog shows the installed and GitHub revisions, preparation progress, errors and a **View log** button.
Its automatic-check checkbox persists between launches. A failed background check is quiet; failed preparation or
installation leaves an **Update failed** notice with a retry path.

## What gets downloaded

**Download update** fetches a tested, prebuilt release for the selected `main` commit from `JaredFenster/CleanCAD`.
Windows x64 packages include CPython 3.12, NumPy, Qt, OCCT and their runtime libraries. Linux x64 packages target
Ubuntu 24.04 / glibc 2.39 or newer, and use the host's graphics driver and desktop system libraries. Both can be
extracted into a new folder and run without a compiler or an existing CleanCAD checkout.
Native Linux startup uses Vulkan; WSL uses OpenGL. If Vulkan support was not compiled in or a Vulkan instance cannot
be created, the viewport selects OpenGL before creating its window. The Linux release build includes Vulkan headers,
and portable verification exercises both normal Vulkan startup and startup with no Vulkan driver available.
Screenshots cache pipelines for their own offscreen render pass when it differs from the window's pass; resizing or
resetting the graphics device clears that cache. Hosted checks also capture before and after a Vulkan graphics reset.

The **Tested desktop downloads** GitHub workflow builds both platforms on every push to main, runs native, Python and
headless UI checks, then checks the relocated portable packages before publishing a `build-<full commit SHA>` release.
Stable releases use version tags such as `v1.0.0`. Automatic builds use `build-<full commit SHA>`.
The updater accepts a named latest stable release only when its target is the exact requested commit;
archive hashes and the embedded revision are still verified before installation.
Both platforms must pass before publication. While that runs, the app says **Update being tested** and offers **Check
again**. An active build finishes and saves its dependency cache; frequent pushes replace only the pending build with
the newest revision. This keeps repeated agent pushes from restarting a cold dependency build indefinitely.
Release CI uses release-only vcpkg triplets, avoiding a second OCCT/dependency build for unused debug libraries;
the local developer presets retain their existing configurations.
Download never silently starts a local compilation. A developer/source installation also offers the explicit
**Build from source…** fallback when no tested download is available; it retains the original two-job build path and
requires the original compiler, Qt, Python and vcpkg setup. Portable installations do not show that fallback.

Public release checks and downloads work without a GitHub account or Git installation. Existing Git credentials or
`CLEANCAD_GITHUB_TOKEN` (`GH_TOKEN`/`GITHUB_TOKEN` also work) are optional and can increase the API rate limit.
Credential discovery never opens a sign-in prompt. Missing credentials use anonymous access. Tokens stay out of logs
and are removed before following release-asset redirects. HTTPS uses the native certificate trust store.
The optional source-build fallback still requires Git and the build dependencies.
A local developer build that already contains GitHub's `main` is not offered a downgrade.

The original source checkout, its branch, local edits and running application are left alone during preparation.
Downloads, runtime staging and verification run in a separate process, independent of both the window and
the embedded Python/script thread. Closing the window during preparation leaves that worker
running; the next launch reads its status and shows the prepared update when it is ready.

Updates are cached beside the original build folder under `.cleancad-updates/updates/<installation-id>`, on the same drive
as that build. An isolated `CLEANCAD_STATE_DIR` keeps updates underneath its own folder and disables automatic network
checks, as used by the test runner. Portable installs use the application-data folder. Downloads conservatively reserve
8 GB plus the archive size; source builds require 12 GB and stop their own command tree if free space falls below 2 GB.
Compiler temporary files also stay on that drive. Each update log and the previous runtime backup are retained there.
Installing a prebuilt runtime preserves that installation's existing cache volume in a small local
`.cleancad-update-location.json` file, so upgrading a source installation does not unexpectedly move its cache to the
system drive. This local setting participates in installation rollback and is bound to the executable's location;
copying/moving the installation gets a separate cache. Isolated test state always takes precedence.
Installation also checks the destination and backup drives before replacing anything, keeping 2 GB free on each.

## Restart and recovery

Restart is available only after the published archive SHA-256, every runtime-file hash, platform and revision checks,
and a separate headless modeling check succeed. Archive extraction rejects traversal, links, duplicate names, unlisted
files and excessive sizes. It refuses
to close while an agent entry, document update, transaction, sketch, tool or another dialog is active. Capture or revert
uncaptured assembly positions first. The restart worker verifies its package and acknowledges readiness before the window
closes. CleanCAD then closes normally, keeping saved tabs and journaling unsaved documents. Saved tabs reopen after
relaunch; unsaved work appears in the [Recovery Manager](recovery.md), where you can save a copy or delete the recovery.

The worker waits for that exact app process to exit, verifies that the installed executable has not changed since
preparation, and replaces only the files in the verified runtime manifest. It backs up old files and rolls back replaced
files on an installation error, including when the backup and application are on different drives. It never kills the running app, reboots the PC, or changes SSH, RDP, network or power
settings. Obsolete files listed in the previous installation manifest are backed up and removed; unlisted files are
preserved. Launching again uses the normal executable location;
old script, REPL and `--no-recover` arguments are not replayed.

Staged/installed builds load their own bundled `cleancad` Python package, so a subsequent source update cannot change the
Python code underneath the running application. Prebuilt downloads also load their bundled Python standard library and
third-party packages. Source-built fallback updates retain the original external interpreter dependencies.

## Reproducing a portable package

Use the build's Python environment, including `numpy`, `truststore`, `nanobind` and `pytest`. Linux packaging also needs
`patchelf` and `strip`. With a completed build at `build/release`:

```sh
python scripts/package_release.py --build build/release --output build/downloads --revision FULL_COMMIT_SHA
python scripts/verify_release.py --archive build/downloads/CleanCAD-linux-x86_64.zip --output build/relocated --revision FULL_COMMIT_SHA
python scripts/verify_release.py --archive build/downloads/CleanCAD-linux-x86_64.zip --output build/relocated-no-vulkan --revision FULL_COMMIT_SHA --without-vulkan
```

Use `CleanCAD-windows-x86_64.zip` on Windows. Verification starts only a private headless app, removes build/Python/Qt
loader search paths, checks embedded package locations and the compiled revision, models a solid and renders a screenshot.
Linux also checks loaded Qt, Python and OCCT library paths. Runtime licenses and Qt component SBOMs accompany each package.
Linux verification requires Mesa's Vulkan software driver, exercises the native default even when invoked from WSL,
and records the actual rendering backend. The missing-driver check requires an OpenGL-rendered screenshot.
The workflow follows the official [GitHub release API](https://docs.github.com/en/rest/releases/assets),
[Qt installer action](https://github.com/jurplel/install-qt-action) and
[native trust-store API](https://truststore.readthedocs.io/en/latest/).

## Implementation and checks

`ui/src/AppUpdate.cpp` owns the controls, polling and restart handshake. The executable's `--update-worker` mode runs
`py/cleancad/_updater.py` without a window, bridge or recovery session. Build identity is generated from Git by
`cmake/build-info.cmake`. The current state is available as `cc.app.ui_state()["app_update"]`.

`tests/python/test_app_updater.py` checks version comparisons, failed builds, corrupt manifests, path traversal,
transactional replacement, locking, cancellation, storage limits and stale installations. `tests/app/app_update_ui.py`
uses private workers to exercise the actual notification and dialog, native clicks on a protected tab, retries and restart
refusal during an agent entry. `tests/app/app_update_restart_ui.py` stages a private copy of the real runtime, installs
through the real restart worker, and checks both saved and unsaved document recovery through the relaunched app's bridge.
See [release validation](validation.md) for the public snapshot test scope and results.

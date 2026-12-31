# CleanCAD projects in Git

Use one repository for a product and the parts and assemblies that change together. A commit records a complete working revision. A tag can identify the revision sent to manufacturing. Someone cloning that revision can open the top assembly directly in CleanCAD.

## Start with an existing assembly

1. Save changed parts and subassemblies. Open the top assembly, run **Reference Manager → Update All**, inspect the result and save.
2. Choose **File → Save Git Project Copy**. Pick a **new** folder outside the CleanCAD application source tree. CleanCAD copies the active design, including its pending position, and reads dependencies from their saved files. It leaves the original tab active.
3. Open the **copy** named in `cleancad.project.json`. Continue working there. Run the copy command once when creating a project. After that, use ordinary Save.

For a new product you can start with a single part or an empty assembly. Add other designs under the same folder as you go. An example checkout looks like this.

```text
vise/
  cleancad.project.json
  .gitattributes
  .gitignore
  assemblies/
    Vise.cca
    MovingJaw.cca
  parts/
    Jaw.ccd
    Screw.ccd
    Pin.ccd
```

An assembly can insert the same pin many times. Two assemblies can also share its file. Distinct source files with the same name get separate filenames during the copy. The manifest lists the starting designs, so adding a part does not require changing a shared inventory.

```json
{
  "format": "cleancad-git",
  "version": 1,
  "entries": ["assemblies/Vise.cca"]
}
```

Add another relative path to `entries` for a second product configuration saved as a separate design. Update the list by hand if you rename an entry. Use the project panel to rename a linked design so CleanCAD can update its users. After a move in the file manager, use **Reference Manager → Locate File** to repair links.

## Git panel

A branch icon beside the close button on a design tab means the file lives in a CleanCAD project or a Git checkout. Hover over it to see the folder name. The icon also appears on new files that you haven't staged yet.

With Git on your PATH, click the branch icon in the top bar or choose **File → Git Project** (`git_project`). The panel opens for the active design. From a design outside a project, choose **Open folder** and select the folder containing `cleancad.project.json`. Use one Git checkout per project, with `.git` alongside the manifest. The panel ignores repositories in ancestor folders.

The change list and preview can load while the saved reference check runs. A clean checkout waits for you to pick a design. **Check staged** and **Commit staged** still check all the staged references, even while the background check is running.

CleanCAD remembers displayed, saved geometry in a bounded session cache. This lets you open a part or assembly, edit and save it, then compare the two saved versions without rebuilding either one. The panel checks the actual file contents and Git blob IDs. Unsaved edits and live joint poses stay out of the preview. Reopening the panel keeps the cache. Closing CleanCAD clears it.

An earlier revision you haven't displayed yet may need to build once. CleanCAD reuses matching feature results and meshes where possible. If the **After** view appears first, its caption tells you the earlier revision is still loading. Wait for the body counts before judging the overlay.

For a new copy, choose **Initialize Git** to create a local `main` branch. In **Changes**, review all the files, including the manifest and Git settings. Choose **Stage all**, enter a message and choose **Commit staged**. Configure your Git author name and email in Git if prompted. Nothing is published by a commit.

**Commit staged (4)** means four files are ready for a local commit. **Push (0)** means the branch has no commits to send according to the last known remote state. Enter a message and click **Commit staged**. Once the check and commit finish, choose **Push (1)** to send that commit. If you staged more files after committing, those changes stay local until you commit them too.

The bar at the bottom shows the current task and elapsed time. Percentages apply to the current step. After the upload, wait for **Push complete** to confirm the remote accepted it.

- **Changes** lists saved files. Select one or more rows to stage or unstage them. A file with both columns populated has more changes on disk since it was staged. The comparison starts with the staged version on the left and the working file on the right in that case. **Check staged** validates the entire index, including unchanged assemblies. Commit repeats this check.
- **History** shows the latest 30 commits along the first parent. Pick a commit to compare it to its parent, then choose a changed design above the view. The revision selectors also let you compare the staged file, the working file and individual commits. Reviewing a revision leaves your checkout alone. **Open design** opens the current working file.
- **Dependencies** follows links from the manifest through saved assemblies and shows stale, missing and pinned references. Double-click a design to open it. After saving files or using Git in a terminal, use **Refresh** if the list hasn't updated yet.
- **Overlay** shows previous bodies in red, current bodies in green and unchanged geometry in gray. CleanCAD compares whole bodies using their displayed meshes and placements. Use **Before** and **After** to inspect overlapping geometry. The table includes parameter edits, changes to feature data and occurrence translations in parent coordinates. Saved assembly snapshots show what each revision contained, even if a linked part has since changed.

Use **New branch** to start work from the current commit. To switch to another local branch or **Pull**, finish the current edits, commit or set them aside, and close this project's tabs. The panel stays open. Pull only fast-forwards. Set up a remote and credentials using Git first. **Push** and **Pull** target the configured upstream, or the same branch on `origin` when there is no upstream. Ahead and behind counts use the last known remote state. The panel runs Git without interactive credential prompts.

For a conflicted CAD file, compare **Ours** and **Theirs**. Close that file before choosing **Keep ours** or **Keep theirs**. Either action replaces the working file with one whole version and stages the resolution. If a side deleted the file or you have made further edits, resolve it manually. Reapply any needed changes from the other side and refresh parent assemblies before committing the merge.

### Command-line alternative

From the new folder, using the path to the [checker](../scripts/cleancad_git.py) in your CleanCAD source checkout, run these commands.

```sh
git init
git add .
python /path/to/CleanCad/scripts/cleancad_git.py check --staged
git status --short
git commit -m "Initial vise assembly"
```

The checker uses the Python standard library. It can run in CI without a CAD installation. Run `check` alone for the saved working files or `check --staged` for the entire Git index. The latter catches a linked part you forgot to add, even if the assembly opens perfectly on your machine. Both check the manifest, native file kinds, portable paths and saved reference versions. They do not run the geometry kernel. Open and inspect the assembly and run your [design checks](design-checks.md) before releasing a revision.

### Everyday work

1. Edit a part in its own file and save. For a new supplier part, save or copy it inside the checkout before inserting it.
2. Run **Update All** on each affected top assembly, inspect the changes and save. CleanCAD updates nested assemblies from the bottom up. A part's assembly sketch stays on its explicit **Update from Assembly** workflow.
3. Review and stage the part and affected parents together. Run the staged check and commit. Run `git tag vise-v1` when you want a named revision.
4. Close affected tabs before switching Git branches, pulling changes or restoring files. Reopen the entry design afterward. A separate Git worktree per branch lets you keep both revisions available.

If two contributors change different parts, each can keep their part change. When both refresh the same assembly, Git can report a conflict in that file. Keep one assembly revision, reapply any independent joint or placement edits from the other, then run Update All against the merged parts and inspect the assembly. Never discard genuine assembly edits just because one snapshot is newer. For shared work, agree on one person to refresh the top assembly.

### Review changes

The generated attributes disable line-ending conversion and automatic text merges for CAD files. You can enable readable diffs in each clone with a local Git setting. Use an absolute path to your trusted copy of the script.

```sh
git config --local diff.cleancad.textconv 'python "/path/to/CleanCad/scripts/cleancad_git.py" textconv'
git diff -- parts/Jaw.ccd
git diff --cached
```

The converter prints formatted design JSON and replaces long strings such as embedded shape data with lengths and content hashes. This view is for review only. No Git filter, hook, server or conversion step is needed to open a clone.

## Python

```python
import cleancad as cc

top = cc.open("Vise.cca", show=False)
copy = top.portable_copy("vise", git_project=True)
print(copy["entry"], copy["files"])
working = cc.open(copy["entry"])
print(working.references)
```

## Storage and trade-offs

- The nearest `cleancad.project.json` opts the folder into Git project saves. A plain Git repository by itself does not change CleanCAD saves. Keep the marker in the checkout. Use a build with this feature for edits.
- Each native archive contains `design.json` with a fixed ZIP timestamp. It retains editable features, parameters, drawings, embedded assets and assembly snapshots. Generated build and mesh caches stay out of these files, so large models can take longer to reopen or update. Binary snapshots and images still contribute to history size.
- Each design links to its sources relative to its own location. Saves reject links outside the project. Project copies include rigid and flexible subassemblies, derived designs and sketch back references. Missing files prevent creating the copy. Existing stale references remain stale. Pinned references keep their saved geometry and still require the source file.
- Local `.versions/` and `.thumbnails/` directories are ignored. CleanCAD's numbered local versions stay on that machine. Use Git commits and tags for shared history. Check embedded images, imported data, metadata and design notes before publishing a repository.
- This first version stores the complete native design in one file per part or assembly. A useful next step for large projects is a local rebuild cache keyed by the design version and kernel build. Measure actual history growth before introducing Git LFS or a separate shared parts repository.

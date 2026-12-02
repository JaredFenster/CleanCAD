#pragma once

// Designs in other designs, and folders of designs with versions.
//
// An inserted design is a component holding a feature that keeps a snapshot of the source's bodies, as they stand placed
// there (a sub-assembly comes in whole, rigid). So a design always opens and builds on its own, source file or not, and
// regeneration never touches the disk. What links it is the source's path and a hash of the file: when they differ it's
// out of date, and Update takes a new snapshot. Update goes down through the source's own references first (saving what
// it changes), so part -> sub-assembly -> top assembly comes right from the top.
//
// Derive brings chosen bodies, parameters and sketches from another design into the active component, on the same terms.
//
// external_design / derive {"source": <absolute path>, "relative"?: <from this design's file>, "version": <hash>,
//                           "pinned"?: bool, "pinned_version"?: n, "bodies": [as base_feature], "derive"?: {what was asked for},
//                           "mirror"?: <plane> (an insert's; a derive's is in "derive": the bodies mirrored when built, BaseFeature.cpp)}
//
// A project is a folder of designs: parts (.ccd) and assemblies (.cca), a name one or the other. Saving to one keeps each version in
// .versions/<name>/v<n>.ccd (or .cca), and a picture in
// .thumbnails/<name>.png when the window can give one.

#include "cc/doc/Document.h"

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace cc::doc {

// ---- Reading a source (any thread; no document touched)

// {"source", "version", "source_name", "bodies": [{"name", "shape", "color"?}]}. Throws OpError.
Json prepareExternal(const std::filesystem::path& path, const std::string& configuration = {});
// What a design offers Derive: {"bodies": [names], "params": [{"name", "expression", "value"}], "sketches": [names]}.
Json describeDesign(const std::filesystem::path& path);
// Where an inserted design's file is now: its "relative" path from `docPath` (the file of the design holding it), else its
// "source", else a file of that name beside `docPath`.
std::filesystem::path referenceSourcePath(const Json& data, const std::filesystem::path& docPath);
// A hash of the file's bytes, hex. Empty if it can't be read.
std::string fileVersion(const std::filesystem::path& path);
// A design just written there with this design.json: its version known without reading it back (Document::save).
void noteFileVersion(const std::filesystem::path& path, const std::string& designText);
// The version a design file with this design.json has ("d" and its hash: what fileVersion says of it).
std::string designVersion(const std::string& designText);

// What a design built, to keep in its file beside design.json (Document::save, when the latest rebuild is of the definition
// saved): {"design_hash" (of designText), "bodies": [{"name", "id", "shape", "color"?, "face_names"?, "faces"?}], "bbox"?,
// "sketches": {name: frozen sketch data} (those that can come across)}. prepareExternal (no configuration), deriveData and
// describeDesign read it instead of building the design again; a file without it, or whose design.json changed since, is
// built as ever.
Json builtSnapshot(const RegenResult& r, const std::string& designText);
// The same, reusing what `previous` (the result a file was saved from, or opened as) wrote into `previousBuilt` (that file's
// built.json): a body whose shape and placement are the very same keeps its blob, not written again. (OCCT's binary form of a
// shape read back from a file isn't byte for byte what was written first, and a blob that differs is a body whatever inserts
// the file reads and meshes again: a part saved after a colour change re-wrote every body, and Update read and meshed them all.)
Json builtSnapshot(const RegenResult& r, const std::string& designText, const RegenResult* previous, const Json* previousBodies);

// ---- Designs written in the background (Document::saveInBackground)
// While its file is being written, what reads it is answered from what's being written (its version: fileVersion; the references
// it holds: what staleness looks through) or waits for it (its built bodies, its definition, opening it). The file itself is
// only replaced whole, once written (a temporary file renamed over it): a crash mid-write leaves it as it was.
void beginPendingWrite(const std::filesystem::path& path, const std::string& version, std::shared_ptr<const Definition> definition);
void endPendingWrite(const std::filesystem::path& path);   // (written, or given up: either way readers go to the file again)
void waitForPendingWrite(const std::filesystem::path& path);
void waitForPendingWrites();   // all of them (the app's end, the Python module's)
size_t pendingWrites();
// A design just written there with this definition: what staleness reads of it known without reading it back.
void noteFileLinks(const std::filesystem::path& path, const Definition& definition);
std::optional<Json> readBuilt(const std::filesystem::path& path);

// ---- In a design

// As a component placed once, or if that source is here already, one more occurrence of its component. One undo step.
// options: {"name"?, "parent"?, "transform"?, "grounded"?}. Returns {"occurrence", "path", "component", "feature", "name"}.
// Refuses a design that would contain itself.
Json applyInsert(Document& doc, const Json& prepared, const Json& options = Json::object());
// Fusion's assembly Mirror (MirrorComponent.cpp; Python's d.mirror_component): an inserted design's occurrence (path, id or name)
// mirrored across `plane` (a mirror spec: "XY" | "XZ" | "YZ" | {"plane", "offset"} | {"origin", "normal"}, this design's coordinates)
// as a component of its own placed where the mirror puts it, linked to the same file. The plan is cheap (the live assembly read
// on its thread): {"source", "configuration", "options", "read" (the file must be read: prepareExternal), "name"}; apply it with
// what was read (null when "read" is false). mirrorOccurrence: both, the file read there and then.
Json planMirrorOccurrence(Document& doc, const std::string& occurrence, const Json& plane);
Json applyMirrorOccurrence(Document& doc, const Json& plan, Json prepared);
Json mirrorOccurrence(Document& doc, const std::string& occurrence, const Json& plane);
// That source (and configuration) inserted here already: one more occurrence of its component, nothing read or built (the
// first insert's snapshot is shared), as applyInsert returns it. nullopt when it isn't here (or options ask "flexible").
// Called before prepareExternal: a tenth V2.2 Assem.cca in Upper Plate Assem had been read and built again each time.
std::optional<Json> placeAgain(Document& doc, const std::filesystem::path& source, const std::string& configuration,
                               const Json& options = Json::object());
// Many designs placed at once (Python's insert_many). items: [{"path", "transform"?, "name"?, "grounded"?, "configuration"?,
// "parent"?, "flexible"?}]. Each file is read once (insertFilesToRead: those not inserted here yet, each prepareExternal'd by
// the caller, off the main thread, under insertKey), a second item of a file is one more occurrence of its component, and it's
// all one transaction (one undo step) under one Document::RegenHold: one rebuild at the end, where 259 inserts had asked for
// 777 (each superseded by the next) and a script that waited for each one's rebuilt the growing assembly every time.
// Returns [applyInsert's answer per item], in order. Throws OpError naming the item (nothing placed then).
// The key a file's insert is known by: its path, configuration, simplify spec and mirror (a simplified or mirrored insert is
// another component).
std::string insertKey(const std::filesystem::path& source, const std::string& configuration, const Json& simplify = Json(),
                      const Json& mirror = Json());
// A prepared insert made light (cc/kernel/Simplify.h, Exchange.h's simplifyOptions): its bodies simplified, the spec kept
// ("simplify": an Update simplifies the new snapshot alike), what was done in "simplified". The file keeps the full model.
Json simplifyPrepared(Json prepared, const Json& spec);
struct InsertFile {
    std::filesystem::path path;
    std::string configuration;
    Json simplify;
    Json mirror;   // (the bodies mirrored when built: features/BaseFeature.cpp)
};
std::vector<InsertFile> insertFilesToRead(const Document& doc, const Json& items);
Json applyInsertMany(Document& doc, const Json& items, const std::map<std::string, Json>& prepared);
// Fusion's Replace Component: occurrence `occurrence` (a path or name) shows the design `prepared` (prepareExternal's, or null when
// that file's inserted here already: replaceSource) from now on, its name, place and grounding kept. all: every occurrence of
// its component (the component's inserted design swapped for the new one in place, the component renamed for it); so too when
// it's the only one. Else the occurrence alone moves to the new design's component (made, placed nowhere else, if it isn't
// here yet). One undo step, one rebuild; the joints on it find what they can on the new part. Returns {"occurrence", "path",
// "component", "feature", "joints", "moved"} (assemblyChanges: what the joints and the parts' places made of it).
// replaceNeedsRead: whether the file has to be read for it (not inserted here yet, or `all`).
bool replaceNeedsRead(const Document& doc, const std::filesystem::path& source, const std::string& configuration, bool all);
Json replaceOccurrence(Document& doc, const std::string& occurrence, const std::filesystem::path& source, const Json& prepared,
                       const std::string& configuration, bool all);
// An assembly inserted flexible (options "flexible": true; SolidWorks' Solve as Flexible): its parts, components, joints, rigid
// groups, motion links and joint origins as this design's own, so they move here; anything else it holds refused by name.
Json applyFlexibleInsert(Document& doc, const std::filesystem::path& source, const Json& options);
// [{"id", "name", "type", "component", "path", "version", "current", "pinned", "pinned_version",
//   "state": "current" | "out_of_date" | "missing" | "pinned"}]. Looks at the files, and into their own references.
// A sketch taken from an assembly is listed too ("type": "assembly_sketch", "state": "linked" | "missing"): never out of date,
// it's brought to the assembly's only when asked.
Json listReferences(const Document& doc);
Json listReferences(const Definition& definition, const std::filesystem::path& path, bool recursiveStatus = true);
// A new snapshot of one reference, or of every one not pinned (ref empty). recurse: the sources' own references first,
// saving what changes. One undo step. Returns {"updated": [names], "missing": [names]}. `ref` a sketch from an assembly:
// that sketch brought to the assembly's as it is now (Update from Assembly); with ref empty, those only with includeSketches.
// What changed between two regenerations for the assembly: {"joints": [{"feature", "name", "type", "changes": [{"what": error |
// warning | lost | weak, "field"?, "detail"}]}], "moved": [{"occurrence", "name", "distance" (mm), "angle" (deg), "joints": [ids]}]}.
Json assemblyChanges(const RegenResult& before, const RegenResult& after);
// Update goes from the bottom up (recurse): each source's own references first, however deep, each file brought up to date
// saved with its built state (so it's current wherever it's used, and what's above reads it, not builds it); a flexible
// sub-assembly's own file too (its parts are this design's own, updated here, but its file holds them as well). Returns
// {"updated": [names], "missing": [names], "joints", "moved" (assemblyChanges), "levels": [{"file", "name", "updated": [names],
// "saved", "tab" (it was open in a tab: updated there), "unsaved" (that tab had changes of its own: not saved, so what's above
// took the file as it was)}], "built_sources": [names] (files with no built state kept, built to read them: rare)}.
// stop: watched between files and references (the progress board's Stop): an update stopped part-way changes nothing in `doc`
// (OpError "stopped"); the files below it already brought up to date stay so.
Json updateReferences(Document& doc, const std::string& ref = {}, bool recurse = true, bool includeSketches = false,
                      const std::atomic<bool>* stop = nullptr, const std::function<void(const std::string&)>& step = {});
// The designs open in the window, for Update: a sub-assembly it brings up to date that's open in a tab is updated in that tab
// (one undo step there), and saved from it, not written behind its back. With changes of its own in the tab, askSave decides:
// "save" (the tab saved, its changes with the update) or anything else (left unsaved, said in "levels"). Set by the window.
struct OpenDesigns {
    std::function<std::shared_ptr<Document>(const std::filesystem::path&)> find;
    std::function<std::string(const std::string& design)> askSave;
};
void setOpenDesigns(OpenDesigns hooks);
// Pins it (no update until unpinned). `version`: to that version of its project file, snapshot taken from it.
void pinReference(Document& doc, const std::string& ref, bool pinned, std::optional<int> version = std::nullopt);
// Keeps the geometry, forgets the file.
void breakReference(Document& doc, const std::string& ref);
// ---- An assembly's reference sketch, in a part (Insert Sketch from Assembly)
// The assemblies under `folder` (and its subfolders) that insert the design at `part`:
// [{"path", "name", "occurrences": [{"path", "name"}], "sketches": [{"id", "name", "reference"}]}].
Json assembliesUsing(const std::filesystem::path& part, const std::filesystem::path& folder);
// That sketch of the assembly where it stands, seen from the part (`occurrence`: which of its occurrences; empty: the first):
// {"plane": {"frame"}, "projection": {"id", "curves", "locked"}, "from_assembly": {"source", "sketch", "sketch_id", "occurrence",
// "assembly_name", "hash"}}. Throws OpError.
Json assemblySketchData(const std::filesystem::path& assembly, const std::string& sketch, const std::filesystem::path& part,
                        const std::string& occurrence = {});
// A sketch in `doc` (saved: it's found in the assembly by its file) holding that sketch's curves, fixed and locked, on its
// plane; what's drawn in it besides is the design's own. Listed with the references (linked, never out of date); Update from
// Assembly (updateReferences with its id) brings it to the assembly's.
// Returns {"feature", "name"}. One undo step.
Json insertAssemblySketch(Document& doc, const std::filesystem::path& assembly, const std::string& sketch,
                          const std::string& occurrence = {}, const std::string& name = {});
// options: {"bodies"?: [names] (default all), "params"?: [names], "sketches"?: [names], "name"?}. One undo step.
// Returns {"feature", "bodies", "params", "sketches"}.
Json applyDerive(Document& doc, const std::filesystem::path& path, const Json& options = Json::object());

// ---- Projects

// [{"name", "path", "kind": "part" | "assembly", "modified", "size", "thumbnail"?, "versions": [{"n", "path", "modified", "comment"?}]}], newest first.
Json listProject(const std::filesystem::path& folder);
// Saves the design as <folder>/<name>.ccd (.cca: an assembly) and keeps it as the next version. Returns that version's number.
// Refuses a name the other kind already has there.
int saveToProject(Document& doc, const std::filesystem::path& folder, const std::string& name, const std::string& comment = {});
std::filesystem::path projectVersionPath(const std::filesystem::path& file, int version);
// <folder>/<name>.ccd or .cca, whichever is there (.ccd if neither).
std::filesystem::path projectFile(const std::filesystem::path& folder, const std::string& name);
// With its versions and thumbnail. (What refers to it by its path then finds it missing: Reference Manager says so.)
// What referred to it by its path is pointed at the new one: every design under `projectRoot` but those in `leave` (open ones: relink
// them with relinkReferences). Returns the files changed.
std::vector<std::filesystem::path> renameInProject(const std::filesystem::path& folder, const std::string& name, const std::string& newName,
                                                   const std::filesystem::path& projectRoot = {}, const std::vector<std::filesystem::path>& leave = {});
// A design's references to `from`, pointed at `to` instead: one undo step. Returns how many.
int relinkReferences(Document& doc, const std::filesystem::path& from, const std::filesystem::path& to);
void deleteFromProject(const std::filesystem::path& folder, const std::string& name);
// An old version made current, as a new version on top: nothing's lost. Returns that version's number.
int promoteVersion(const std::filesystem::path& folder, const std::string& name, int version);

} // namespace cc::doc

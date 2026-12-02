#pragma once

// A design and files (the formats: cc/kernel/Exchange.h). An import is two steps so the window can read a big file
// off the main thread: prepareImport reads it and touches no document; applyImport adds the result, as one undo step.

#include "cc/doc/Document.h"
#include "cc/kernel/Exchange.h"
#include "cc/kernel/Simplify.h"

#include <filesystem>
#include <string>
#include <vector>

namespace cc::doc {

// The data of a base feature holding what the file holds. Safe on any thread. Throws cc::kernel::ExchangeError.
// options: {"colors"?: false (a STEP's colours not read), "simplify"?: a spec (simplifyOptions)}. Simplified, the data's
// "bodies" are the light ones and "full" the file's own, "simplified" what was done (simplifyReportJson).
Json prepareImport(const std::filesystem::path& path, double scale = 1.0, const Json& options = Json::object());

// Adds it to the design (a base feature, its bodies named and coloured as the file says), one undo step.
// `name`: the feature's name; empty: the file's. Returns {"feature": name, "bodies": [ids]}.
// Simplified (prepared "full"): the file's own bodies come in too, as "<name> (full)", suppressed, before the light one, and a
// design without configurations gets two: "Default" (the light one, active) and "Full" (the file's own: for drawings, or
// insert_design(..., configuration="Full")). Returns "full_feature" and "simplified" besides.
Json applyImport(Document& doc, const Json& prepared, const std::string& name = {});

// ---- Light bought parts (cc/kernel/Simplify.h)
// A spec: true / "default" (everything at its default), "hidden" (unseen bodies only), or {"hidden", "detail", "fillet_max",
// "hole_max", "threads", "face_area", "max_volume_change", "thread_volume_max", "seconds"} over the defaults. Throws OpError naming a bad key.
cc::kernel::SimplifyOptions simplifyOptions(const Json& spec);
Json simplifyReportJson(const cc::kernel::SimplifyReport& r);
// Stored bodies ([{"shape", "name"?, "color"?, "face_names"?, ...}]) simplified: the bodies left (shapes made light; a body's
// face names and face colours dropped where its faces changed). report: simplifyReportJson.
Json simplifyStoredBodies(const Json& bodies, const Json& spec, Json& report);

// A STEP file's product tree, read (any thread, no document touched; cc::kernel::readStepAssembly): {"source", "source_path",
// "products": [{"name", "assembly", "bodies": [{"shape", "name"?, "color"?}], "children": [{"product", "name"?, "transform"}]}],
// "roots": [{"product", "name"?, "transform"}]}. Throws cc::kernel::ExchangeError.
// options: as prepareImport's ("colors", "simplify": each part product's bodies, its "full_bodies" kept beside them).
Json prepareImportAssembly(const std::filesystem::path& path, const Json& options = Json::object());
// Does a STEP file hold an assembly (an instance of one product in another)? Read only as far as the first one.
bool stepHasAssembly(const std::filesystem::path& path);

// The tree into the design as components, one undo step. Each product is a component made once (named for it), each of its
// instances an occurrence of it with the instance's name and placement, so a part used ten times is one component placed
// ten times. In a part a part product's bodies are a base feature in its component; an assembly holds no bodies, so each
// part product is written as a part file of its own (options "folder", default beside the assembly, which must be saved
// then; a name taken gets " (2)") and inserted, its next instances more occurrences of that insert. A sub-assembly is a
// component holding its instances. One top product is the component that comes in; several go under one named for the file.
// options: {"name"? (the top occurrence's), "transform"?, "grounded"?, "folder"?}. Returns {"component", "occurrence",
// "path", "components": {id: product name}, "products": n, "files": [part files written]}.
Json applyImportAssembly(Document& doc, const Json& prepared, const Json& options = Json::object());
// For an assembly: each part product written as a part file in `folder` (its state kept in it) and read as an insert reads
// it, in the prepared data ("file", "insert"), so applyImportAssembly only places them. Any thread (the window's import
// runs it off its thread); applyImportAssembly runs it itself when it wasn't. Where: importPartsFolder (options "folder", else
// beside the design; OpError when it has no file yet).
Json writeImportParts(Json prepared, const std::filesystem::path& folder);
std::filesystem::path importPartsFolder(const Document& doc, const Json& options = Json::object());

// The design's component tree as a STEP product tree (cc::kernel::writeStepAssembly): the root and each placed component a
// product named for it (the root for the design), each occurrence an instance of its component's product where it's solved,
// relative to its parent. A component with bodies and occurrences both holds its bodies as a part "<name> bodies" of its own.
cc::kernel::StepAssembly stepAssemblyOf(const RegenResult& result);

// Create Base Feature: the bodies as they are now, frozen in a base feature, the originals removed after it. One undo step.
Json freezeBodies(Document& doc, const RegenResult& result, const std::vector<std::string>& bodies, const std::string& name = {});

// The bodies of a result, for exporting: a body per placement, where it's placed, with its name and colour.
// `only`: ids to keep; empty: all of them.
std::vector<cc::kernel::ExportBody> exportBodies(const RegenResult& result, const std::vector<std::string>& only = {});

} // namespace cc::doc

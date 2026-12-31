// _cleancad: the native half of the `cleancad` Python package.
//
// Deliberately small: a Document handle that takes ops as JSON and returns results as JSON.
// The ergonomic API (Design, Sketch, ...) lives in Python on top of it, so every call goes
// through the same op path as the UI and the journal.

#include "cc/doc/Project.h"
#include "cc/doc/PartTree.h"
#include "cc/doc/Dependencies.h"
#include "cc/doc/Sheet.h"
#include "cc/doc/SheetMetal.h"
#include "cc/doc/StandardParts.h"
#include "cc/doc/Tendon.h"
#include "cc/doc/Deformation.h"
#include "cc/kernel/Mesh.h"
#include "cc/kernel/MeshOps.h"
#include "cc/kernel/Query.h"
#include "cc/kernel/SoftRender.h"
#include "cc/doc/Drawing2D.h"
#include "cc/doc/Exchange.h"
#include "cc/kernel/Exchange.h"
#include "cc/doc/Describe.h"
#include "cc/doc/Interference.h"
#include "cc/doc/Measure.h"
#include "cc/doc/Section.h"
#include "cc/doc/Document.h"
#include "cc/doc/ChangeReview.h"
#include "cc/doc/RepairGuide.h"
#include "cc/doc/DesignChecks.h"
#include "cc/doc/AssemblyOverview.h"
#include "cc/doc/Progress.h"
#include "cc/doc/Naming.h"
#include "cc/doc/Materials.h"
#include "cc/doc/Appearance.h"
#include "cc/doc/SketchTools.h"
#include "cc/kernel/Ops.h"
#include "cc/doc/MainThread.h"
#include "cc/py/AppHooks.h"

#include "Gil.h"

#include <nanobind/nanobind.h>
#include <nanobind/stl/vector.h>
#include <nanobind/stl/shared_ptr.h>
#include <nanobind/stl/string.h>

#include <TopExp_Explorer.hxx>
#include <gp_Pnt.hxx>
#include <gp_Trsf.hxx>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstring>
#include <atomic>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <tuple>

namespace nb = nanobind;
using cc::doc::Document;
using cc::doc::Json;

namespace cc::py {

AppHooks& appHooks()
{
    static AppHooks hooks;
    return hooks;
}

namespace {

template <typename R, typename... A>
void carry(std::function<R(A...)>& hook, const char* what, const std::function<void()>& before = {},
           const std::function<void(const std::function<void()>&)>& viewCall = {})
{
    if (!hook)
        return;
    hook = [inner = std::move(hook), what, before, viewCall](A... a) -> R {
        if (!cc::doc::onMainThread() && before)
            before();
        return cc::doc::onMain([&]() -> R {
            if (!viewCall)
                return inner(std::forward<A>(a)...);
            if constexpr (std::is_void_v<R>) {
                viewCall([&] { inner(std::forward<A>(a)...); });
            } else {
                std::optional<R> result;
                viewCall([&] { result.emplace(inner(std::forward<A>(a)...)); });
                return std::move(*result);
            }
        }, what);
    };
}

// A hook that answers nothing, sent on and not waited for (in order with the rest): the activity feed's events, a line of
// output each.
template <typename... A>
void post(std::function<void(A...)>& hook)
{
    if (!hook)
        return;
    hook = [inner = std::move(hook)](A... a) {
        if (cc::doc::onMainThread())
            return inner(a...);
        cc::doc::postOnMain([inner, args = std::make_tuple(std::decay_t<A>(a)...)] { std::apply(inner, args); });
    };
}

} // namespace

void carryHooksToMainThread(AppHooks& h)
{
    // What the window shows, built: waited for here (the design the window shows, as the hook would refresh it).
    const auto shown = h.activeDocument;
    const std::function<void()> built = [shown] {
        if (!shown)
            return;
        const std::shared_ptr<Document> d = cc::doc::onMain([&] { return shown(); }, "cc.app design");
        if (d) {
            NoGil unlocked;
            d->result(true);
        }
    };
    carry(h.activeDocument, "cc.app design");
    carry(h.inspectDocument, "cc.app inspect");
    carry(h.documentContext, "cc.app document context");
    carry(h.showDocument, "cc.app show");
    carry(h.screenshot, "cc.app screenshot", built, h.documentViewCall);
    carry(h.screenshots, "cc.app screenshots", built, h.documentViewCall);
    carry(h.fit, "cc.app fit", built, h.documentViewCall);
    carry(h.resetGraphics, "cc.app reset_graphics", {}, h.documentViewCall);
    carry(h.wait, "cc.app wait");
    carry(h.view, "cc.app view", built, h.documentViewCall);
    carry(h.status, "cc.app status");
    carry(h.theme, "cc.app theme");
    carry(h.pendingCommands, "cc.app pending_commands");
    carry(h.addCommand, "cc.app add_command");
    carry(h.removeCommand, "cc.app remove_command");
    carry(h.addinForm, "cc.app addin_form", {}, h.documentViewCall);
    carry(h.loadPlugin, "cc.app load_plugin");
    carry(h.pluginLoaded, "cc.app plugin_loaded");
    carry(h.dataDir, "cc.app data_dir");
    carry(h.autostartAddins, "cc.app autostart");
    carry(h.imagePixel, "cc.app image_pixel");
    carry(h.notifications, "cc.app notifications");
    carry(h.nextFolder, "cc.app next_folder", {}, h.documentViewCall);
    carry(h.documents, "cc.app designs");
    carry(h.closeDocument, "cc.app close");
    carry(h.nextAnswer, "cc.app next_answer", {}, h.documentViewCall);
    carry(h.preferences, "cc.app preferences", {}, h.documentViewCall);
    carry(h.nextFile, "cc.app next_file", {}, h.documentViewCall);
    // (quit: any thread, as it is)
    carry(h.visibility, "cc.app visibility", {}, h.documentViewCall);
    carry(h.command, "cc.app command", built, h.documentViewCall);
    carry(h.selection, "cc.app selection", built, h.documentViewCall);
    carry(h.select, "cc.app select", built, h.documentViewCall);
    carry(h.pick, "cc.app pick", built, h.documentViewCall);
    carry(h.pickList, "cc.app pick_list", built, h.documentViewCall);
    carry(h.hover, "cc.app hover", built, h.documentViewCall);
    carry(h.editSketch, "cc.app edit_sketch", built, h.documentViewCall);
    carry(h.sketchTool, "cc.app sketch_tool", {}, h.documentViewCall);
    carry(h.mouse, "cc.app mouse", built, h.documentViewCall);
    carry(h.key, "cc.app key", built, h.documentViewCall);
    carry(h.postInput, "cc.app post_input");
    const auto globalWidget = h.widgetInput;
    carry(h.widgetInput, "cc.app widget", built, h.documentViewCall);
    h.widgetInput = [normal = h.widgetInput, globalWidget](const std::string& name, const std::string& action,
                                                        double x, double y, const std::string& button, const std::string& modifiers) {
        // These panels describe the app, not the target's geometry. Looking at progress must neither reserve a file nor
        // wait for its rebuild (especially while startup recovery is replacing the initial empty tab).
        if (action == "text" && (name.starts_with("progress:") || name.starts_with("activity:") || name == "docTabs"))
            return cc::doc::onMain([&] { globalWidget(name, action, x, y, button, modifiers); }, "cc.app widget read");
        normal(name, action, x, y, button, modifiers);
    };
    carry(h.project, "cc.app project", built, h.documentViewCall);
    carry(h.saveView, "cc.app save_view", {}, h.documentViewCall);
    carry(h.viewSize, "cc.app view_size", {}, h.documentViewCall);
    carry(h.projection, "cc.app projection", {}, h.documentViewCall);
    carry(h.annotations, "cc.app annotations");
    carry(h.nextMenu, "cc.app next_menu", {}, h.documentViewCall);
    carry(h.menus, "cc.app menus");
    carry(h.triggered, "cc.app triggered");
    carry(h.uiState, "cc.app ui_state");
    carry(h.agentMarkup, "cc.app markups");
    carry(h.modals, "cc.app modals");
    carry(h.commandSpecs, "cc.app command_specs");
    carry(h.dimensionLabel, "cc.app dimension_label", built, h.documentViewCall);
    carry(h.play, "cc.app play", built, h.documentViewCall);
    carry(h.playStats, "cc.app play_stats");
    carry(h.playStop, "cc.app play_stop", {}, h.documentViewCall);
    post(h.activity);
    carry(h.activityAnswer, "cc.app activity");
    carry(h.activityPicks, "cc.app activity");
}

} // namespace cc::py

namespace {

using cc::py::NoGil;

// The live assembly is the main thread's (the window drags, jogs and plays it): a script's call on a design the window shows
// goes there whole, once the rebuild it needs is done here. Any other design's, here.
template <typename F>
auto onAssembly(Document& d, F&& f) -> decltype(f())
{
    if (!d.mainOwned() || cc::doc::onMainThread())
        return f();
    {
        NoGil unlocked;
        d.result(true);
    }
    return cc::doc::onMain(std::forward<F>(f), "assembly");
}

// The live assembly, or the error a design without one gets. (Its errors name the field.) Only where it's used (onAssembly).
cc::doc::LiveAssembly& liveAssembly(Document& d, bool writing = true)
{
    if (writing)
        d.requireWritable();
    cc::doc::LiveAssembly* live = nullptr;
    {
        NoGil unlocked;
        live = d.assembly();
    }
    if (!live)
        throw cc::doc::OpError("this design has no occurrences or joints");
    return *live;
}

// fn(live): what reads the live assembly's poses (where things are now), on the main thread when the window shows the design.
template <typename F>
auto withLive(Document& d, const cc::doc::RegenResult& r, F&& fn) -> decltype(fn(static_cast<const cc::doc::LiveAssembly*>(nullptr)))
{
    if (!r.assembly)
        return fn(static_cast<const cc::doc::LiveAssembly*>(nullptr));
    if (!d.mainOwned() || cc::doc::onMainThread())
        return fn(d.liveFor(r.assembly.get()));
    return cc::doc::onMain([&] { return fn(d.liveFor(r.assembly.get())); }, "assembly poses");
}

template <typename F>
std::string assemblyCall(F&& f)
{
    try {
        return f().dump();
    } catch (const cc::doc::FeatureError& e) {
        throw cc::doc::OpError(e.what());
    } catch (const nlohmann::json::exception& e) {
        throw cc::doc::OpError(std::string("bad arguments: ") + e.what());
    }
}

// Long work: the GIL let go and, in the app, off its main thread while the window is kept alive and its view navigates
// (Regenerator::runPumping); headless, just here.
template <typename F>
auto offMain(const char* what, F&& f) -> decltype(f())
{
    cc::py::NoGil unlocked;
    return cc::doc::Regenerator::pumped(std::forward<F>(f), what);
}

// describe()'s text for a result: kept on it once worked out (cc::doc::describeText), so only the first time is long work.
std::string describedText(const cc::doc::RegenResult& r, const char* what)
{
    {
        std::lock_guard lock(r.describedMutex);
        if (r.described)
            return *r.described;
    }
    return offMain(what, [&] { return *cc::doc::describeText(r); });
}

void requireApp(const char* what)
{
    if (!cc::py::appHooks().activeDocument)
        throw std::runtime_error(std::string("cleancad.app.") + what + ": no CleanCAD window (running headless)");
}

} // namespace

namespace {

bool containsRawPick(const Json& value)
{
    if (cc::doc::isRawReference(value))
        return true;
    if (value.is_structured())
        for (const auto& child : value)
            if (containsRawPick(child))
                return true;
    return false;
}

void bindScriptFeaturePicks(Document& document, const std::string& op, Json& args)
{
    if ((op != "feature.add" && op != "feature.edit") || !args.is_object() || !args.contains("data"))
        return;
    std::string type;
    if (op == "feature.add") {
        if (!args.contains("type") || !args["type"].is_string())
            return;   // the op's own validation reports malformed arguments
        type = args["type"].get<std::string>();
    } else {
        if (!args.contains("feature") || !args["feature"].is_string())
            return;
        const auto feature = document.definition()->feature(args["feature"].get<std::string>());
        if (!feature)
            return;
        type = feature->type;
    }
    // Stored-body payloads can contain nested source definitions. Their references belong to those sources.
    if (type == "base_feature" || type == "external_design" || type == "derive" || !containsRawPick(args["data"]))
        return;
    // A script queries the current result, even when inserting or editing earlier in the timeline. Bind its numeric picks
    // here before the op sees the earlier state: the same face number there may identify an entirely different face.
    try {
        cc::py::NoGil unlocked;
        const auto result = document.result(true);
        if (!result || !result->finalState)
            throw cc::doc::OpError("there is no built model for the script's selection");
        cc::doc::bindReferences(args["data"], *result->finalState);
    } catch (const std::runtime_error& error) {
        throw cc::doc::OpError(error.what());
    }
}

cc::doc::SheetGeometry sheetOf(Document& d, const std::string& id)
{
    const cc::doc::RegenResultPtr r = d.result(true);
    for (const cc::doc::DrawingSheet& s : r->definition->drawings)
        if (s.id == id || s.name == id)
            return cc::doc::computeSheet(*r, s.data);
    throw std::runtime_error("no drawing '" + id + "'");
}

// d.interference / d.clearance: only the objects asked for (bodies by id, placed ones "<body>@<path>"); none: all.
void keepWanted(std::vector<cc::doc::InterferenceItem>& items, const Json& wanted)
{
    if (wanted.empty())
        return;
    items.erase(std::remove_if(items.begin(), items.end(), [&](const cc::doc::InterferenceItem& i) {
                    return std::none_of(wanted.begin(), wanted.end(), [&](const Json& w) { return w == i.object || w == i.body; });
                }), items.end());
}

// Whose "last check" d.interference(changed_only=True) means: this document's (the dialog's too).
std::string scopeOf(const Document& d) { return "doc:" + std::to_string(reinterpret_cast<uintptr_t>(&d)); }

Json statsJson(const cc::doc::InterferenceStats& s)
{
    return {{"bodies", s.bodies}, {"pairs", s.pairs}, {"same_part", s.samePart}, {"allowed", s.allowed}, {"surfaces", s.surfaces},
            {"unchanged", s.unchanged}, {"cached", s.cached}, {"apart", s.apart}, {"contained", s.contained}, {"exact", s.exact},
            {"mesh", s.mesh}, {"failed", s.failed}, {"threads", s.threads}, {"seconds", s.seconds}};
}

// Point queries on a body (cc/kernel/Query.h): the last few bodies' queries kept, as fitting asks the same body again and again.
// Keyed by the shape itself (its TShape and placement), which the entry holds: a changed body is another shape.
std::shared_ptr<const cc::kernel::ShapeQuery> shapeQueryOf(const cc::doc::Body& b)
{
    static std::mutex mutex;
    static std::vector<std::pair<TopoDS_Shape, std::shared_ptr<const cc::kernel::ShapeQuery>>> kept;
    {
        std::lock_guard lock(mutex);
        for (size_t i = 0; i < kept.size(); ++i)
            if (kept[i].first.IsSame(b.shape)) {
                auto q = kept[i].second;
                std::rotate(kept.begin(), kept.begin() + long(i), kept.begin() + long(i) + 1);   // (latest first)
                return q;
            }
    }
    const auto t = b.topology();
    std::vector<TopoDS_Shape> faces;
    for (int i = 1; i <= t->faces.Extent(); ++i)
        faces.push_back(t->faces(i));
    auto q = std::make_shared<const cc::kernel::ShapeQuery>(b.shape, faces);
    std::lock_guard lock(mutex);
    kept.insert(kept.begin(), {b.shape, q});
    if (kept.size() > 8)
        kept.pop_back();
    return q;
}

} // namespace

NB_MODULE(_cleancad, m)
{
    m.doc() = "CleanCAD native core";
    m.def("design_version", [](nb::bytes text) {
        return cc::doc::designVersion(std::string(static_cast<const char*>(text.data()), text.size()));
    });

    nb::exception<cc::doc::OpError>(m, "OpError", PyExc_ValueError);

    nb::class_<Document>(m, "Document")
        .def(nb::new_([](const std::string& name, const std::string& kind) { return std::make_shared<Document>(name, kind); }),
             nb::arg("name") = "Untitled", nb::arg("kind") = "part")
        .def_prop_ro("kind", [](const Document& d) { return d.definition()->kind; })
        .def_prop_ro("read_only", &Document::readOnly)
        .def("snapshot", [](const Document& d) { NoGil unlocked; return d.snapshot(); })
        .def("snapshot_info_json", [](const Document& d) { return d.snapshotInfo().dump(); })
        .def("checkpoint", &Document::checkpoint, nb::arg("label") = "Checkpoint")
        .def("checkpoints_json", [](const Document& d) { return d.checkpoints().dump(); })
        .def("assembly_agents_json", [](Document& d, const std::string& metadata) {
            auto open = Json::parse(metadata);
            if (!open.is_array()) throw std::runtime_error("open design metadata must be an array");
            // Root metadata is useful for unshown documents as well; none of these reads reserves a file.
            if (!d.readOnly()) for (const auto& row : cc::doc::openDesignMetadata({d.shared_from_this()})) open.push_back(row);
            const auto def = d.definition(); const auto path = d.path();
            return offMain("assembly agent overview", [&] { return cc::doc::assemblyAgentOverview(def, path, open).dump(); });
        })
        .def("design_checks_json", [](const Document& d) {
            auto settings = d.definition()->extras.value("design_checks", Json::object());
            cc::doc::validateDesignChecks(settings);
            if (!settings.contains("automatic")) settings["automatic"] = false;
            if (!settings.contains("rules")) settings["rules"] = Json::array();
            return settings.dump();
        })
        .def("check_results_json", [](const Document& d) {
            auto report = cc::doc::designCheckStatus(d.checkScope());
            report["stale"] = report.value("generation", uint64_t(-1)) != d.generation();
            return report.dump();
        })
        .def("run_checks_json", [](Document& d) {
            NoGil unlocked;
            Json report;
            cc::doc::Regenerator::runPumping([&] { report = cc::doc::evaluateDesignChecks(*d.result()); }, "design checks");
            return report.dump();
        })
        .def("request_checks", [](Document& d) { NoGil unlocked; cc::doc::scheduleDesignChecks(d.checkScope(), d.result(), true); })
        .def("geometry_fingerprint", [](Document& d, const std::string& body) {
            NoGil unlocked; return cc::doc::checkedGeometryFingerprint(*d.result(), body);
        })
        .def("repair_report_json", [](Document& d) { NoGil unlocked; return cc::doc::repairReport(*d.result()).dump(); })
        .def("repair_reference_json", [](Document& d, const std::string& feature, const std::string& pointer,
                                          const std::string& replacement, bool preview) {
            d.requireWritable();
            const auto f = d.definition()->feature(feature);
            if (!f) throw cc::doc::OpError("no feature " + feature);
            const auto data = cc::doc::replacementReference(*f, pointer, Json::parse(replacement));
            NoGil unlocked;
            const Json args = {{"feature", f->id}, {"data", data}};
            if (preview) return cc::doc::repairReport(*d.preview("feature.edit", args)).dump();
            d.apply("feature.edit", args);
            return cc::doc::repairReport(*d.result()).dump();
        })
        .def("restore_checkpoint", &Document::restoreCheckpoint)
        .def("changes_since_json", [](Document& d, uint64_t id) {
            NoGil unlocked;
            auto after = d.result(true);
            auto before = d.checkpointResult(id);
            return cc::doc::compareModels(*before, *after).dump();
        })
        .def("apply",
             [](Document& d, const std::string& op, const std::string& args) {
                 d.requireWritable();
                 Json parsed = args.empty() ? Json::object() : Json::parse(args);
                 bindScriptFeaturePicks(d, op, parsed);
                 return d.apply(op, parsed).dump();
             },
             nb::arg("op"), nb::arg("args") = "{}")
        .def("undo", &Document::undo)
        .def("redo", &Document::redo)
        .def_prop_ro("can_undo", &Document::canUndo)
        .def_prop_ro("can_redo", &Document::canRedo)
        .def_prop_ro("undo_label", &Document::undoLabel)
        .def_prop_ro("undo_depth", &Document::undoDepth)
        .def_prop_ro("redo_label", &Document::redoLabel)
        .def("begin", &Document::beginTransaction, nb::arg("label"))
        .def("commit", &Document::commitTransaction)
        .def("abort", &Document::abortTransaction)
        .def("hold_regen", &Document::holdRegen)
        .def("release_regen", &Document::releaseRegen)
        .def("build_stats_json", [](const Document& d) { return d.buildStats().dump(); })
        .def_prop_ro("in_transaction", &Document::inTransaction)
        .def_prop_ro("generation", &Document::generation)
        .def_prop_ro("modified", &Document::modified)
        .def("definition_json", [](const Document& d, bool data) { return d.definition()->toJson(data).dump(); }, nb::arg("data") = true)
        .def("feature_json", [](const Document& d, const std::string& name, bool sketch, bool data) {
            const auto def = d.definition();
            const auto feature = sketch ? def->sketchFeature(name) : def->feature(name);
            return feature ? cc::doc::featureJson(*feature, data).dump() : std::string("null");
        }, nb::arg("name"), nb::arg("sketch") = false, nb::arg("data") = true)
        .def("features_json", [](const Document& d, const std::vector<std::string>& types) {
            const auto def = d.definition();
            Json rows = Json::array();
            for (const auto& f : def->features)
                if (std::find(types.begin(), types.end(), f->type) != types.end())
                    rows.push_back(cc::doc::featureJson(*f));
            return rows.dump();
        }, nb::arg("types"))
        .def("parameters_json", [](const Document& d) {
            const auto def = d.definition();
            return cc::doc::describeParameters(*def, def->params.evaluate()).dump();
        })
        .def_prop_ro("name", [](const Document& d) { return d.definition()->name; })
        .def_prop_ro("active_component", [](const Document& d) { return d.definition()->activeComponent; })
        .def_prop_ro("active_configuration", [](const Document& d) { return d.definition()->activeConfiguration; })
        .def_prop_ro("contact_enabled", [](const Document& d) { return d.definition()->contactEnabled; })
        .def("summary_json", [](const Document& d) {
            const auto def = d.definition();
            return Json{{"name", def->name}, {"parameters", def->params.all().size()}, {"features", def->features.size()}}.dump();
        })
        .def("body_index_json", [](Document& d) {
            cc::doc::RegenResultPtr r;
            { NoGil unlocked; r = d.result(true); }
            Json out = Json::array();
            if (r && r->finalState)
                for (const auto& b : r->finalState->bodies)
                    if (b) out.push_back({{"id", b->id}, {"name", r->bodyName(b->id)}, {"owner", b->owner},
                                         {"aliases", r->bodyName(b->id) != b->name &&
                                                         (!r->definition || !r->definition->bodyNames.count(b->id))
                                                     ? Json::array({b->name}) : Json::array()}});
            return out.dump();
        })
        .def("body_labels_json", [](Document& d) {
            NoGil unlocked;
            const auto r = d.result(true);
            Json out = Json::object();
            if (!r || !r->finalState) return out.dump();
            std::map<std::string, cc::doc::PartTreePtr> trees;
            for (const auto& f : r->definition->features)
                if (cc::doc::mayHavePartTree(*f)) trees[f->id] = cc::doc::partTreeOf(*f, d.path());
            for (const auto& b : r->finalState->bodies) {
                if (!b) continue;
                std::vector<int> instances{0};
                if (r->assembly) {
                    const auto at = r->assembly->ofComponent.find(b->owner);
                    if (at == r->assembly->ofComponent.end()) continue;
                    instances = at->second;
                }
                for (int i : instances) {
                    std::vector<std::string> names;
                    std::string path;
                    if (r->assembly) {
                        path = r->assembly->instances[size_t(i)].path;
                        for (int p = i; p > 0; p = r->assembly->instances[size_t(p)].parent) {
                            const auto* o = r->definition->occurrence(r->assembly->instances[size_t(p)].occurrence);
                            if (o) names.insert(names.begin(), o->name);
                        }
                    }
                    std::string feature; int index = -1;
                    if (cc::doc::storedBodyIndex(b->id, feature, index)) {
                        const auto t = trees.find(feature);
                        if (t != trees.end() && t->second)
                            for (int n : t->second->chain(index)) names.push_back(t->second->nodes[size_t(n)].name);
                    }
                    names.push_back(r->bodyName(b->id));
                    std::string label;
                    for (const auto& name : names) label += (label.empty() ? "" : " > ") + name;
                    out[b->id + (path.empty() ? "" : "@" + path)] = label;
                }
            }
            return out.dump();
        })
        .def("rebind_reference_edits_json", [](Document& d) {
            NoGil unlocked;
            const auto r = d.result(true);
            Json edits = Json::array();
            if (r && r->finalState)
                for (const auto& f : r->definition->features) {
                    if (f->type != "joint" && f->type != "joint_origin" && f->type != "rigid_group") continue;
                    Json data = f->data;
                    if (cc::doc::rebindExactReferences(data, *r->finalState))
                        edits.push_back({{"id", f->id}, {"name", f->name}, {"data", std::move(data)}});
                }
            return edits.dump();
        })
        .def("deformation_sample_json", [](Document& d, const std::string& id, const std::string& detail) {
            cc::doc::RegenResultPtr r;
            Json recipe;
            std::string name;
            {
                NoGil unlocked;
                r = d.result(true);
                const auto f = r->definition->feature(id);
                if (!f || f->type != "deformation" || !r->finalState || !r->finalState->body(id + ".b0"))
                    throw std::runtime_error("deformation is not built: " + id);
                name = f->name;
                recipe = withLive(d, *r, [&](const cc::doc::LiveAssembly* live) {
                    return cc::doc::placedDeformation(f->data.at("recipe"), r->assembly.get(), live);
                });
            }
            return offMain("deformation sample", [&] {
                const auto sample = cc::doc::sampleDeformation(recipe);
                Json out = sample.info;
                out["id"] = id; out["name"] = name;
                out["centerline"] = sample.centerline;
                if (detail == "mesh") {
                    out["mesh"] = {{"points",Json::array()},{"triangles",Json::array()}};
                    for (const auto& v : sample.mesh->vertices) out["mesh"]["points"].push_back({v.px,v.py,v.pz});
                    const auto& ix = sample.mesh->indices;
                    for (size_t i=0; i<ix.size(); i+=3) out["mesh"]["triangles"].push_back({ix[i],ix[i+1],ix[i+2]});
                } else if (detail == "shape") {
                    out["bodies"] = Json::array({{{"shape",cc::kernel::shapeToBlob(cc::doc::deformationShape(*sample.mesh))},
                                                 {"name",name},{"color",recipe.value("color",std::string("#8393a2"))}}});
                } else if (detail != "summary") throw std::runtime_error("deformation detail: summary, mesh or shape");
                return out.dump();
            });
        }, nb::arg("id"), nb::arg("detail") = "summary")
        .def("tendon_state_json", [](const Document& d) {
            const auto def = d.definition();
            Json out = Json::object();
            if (def->extras.contains("cleancad.tendon")) out = def->extras.at("cleancad.tendon");
            else out = {{"version", 1}, {"groups", Json::object()}, {"pairs", Json::array()}};
            out["tendons"] = Json::array();
            out["features"] = Json::array();
            for (const auto& f : def->features) if (f->type == "tendon") {
                out["tendons"].push_back(f->data.at("route"));
                out["features"].push_back({{"id", f->id}, {"data", {{"route", f->data.at("route")}}}});
            }
            return out.dump();
        })
        .def("tendon_readout_json", [](Document& d) {
            cc::doc::RegenResultPtr r;
            Json routes;
            {
                cc::py::NoGil unlocked;
                r = d.result(true);
                routes = withLive(d, *r, [&](const cc::doc::LiveAssembly* live) {
                    Json rows = Json::array();
                    for (const auto& f : r->definition->features)
                        if (f->type == "tendon" && !f->suppressed)
                            rows.push_back(cc::doc::placedTendon(f->data.at("route"), r->assembly.get(), live));
                    return rows;
                });
            }
            return offMain("tendon readout", [&] {
                Json rows = Json::array();
                const auto settings = cc::doc::tendonDisplay(*r->definition);
                for (const auto& route : routes) rows.push_back(cc::doc::tendonReadout(route, settings));
                return rows.dump();
            });
        })
        .def("result_json",
             [](Document& d, bool wait) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;   // the worker may take a while; let other threads run
                     r = d.result(wait);
                 }
                 return r ? describedText(*r, "describe") : std::string("null");
             },
             nb::arg("wait") = true)
        .def("timeline_json", [](Document& d) {
            cc::doc::RegenResultPtr r;
            { NoGil unlocked; r = d.result(true); }
            return r ? cc::doc::describeTimeline(*r).dump() : std::string("[]");
        })
        .def("evaluate",
             [](const Document& d, const std::string& expr, const std::string& unit) {
                 const auto kind = cc::doc::unitKindFromName(unit);
                 if (!kind)
                     throw cc::doc::OpError("unit must be length, angle or unitless");
                 const auto def = d.definition();
                 try {
                     return cc::doc::evaluateExpression(expr, *kind, def->params, def->params.evaluate());
                 } catch (const cc::doc::ExprError& e) {
                     throw cc::doc::OpError(std::string("'") + expr + "': " + e.what());
                 }
             },
             nb::arg("expression"), nb::arg("unit") = "length")
        .def("preview_json",
             [](Document& d, const std::string& op, const std::string& args) {
                 cc::doc::RegenResultPtr r;
                 Json a = args.empty() ? Json::object() : Json::parse(args);
                 bindScriptFeaturePicks(d, op, a);
                 {
                     cc::py::NoGil unlocked;
                     r = d.preview(op, a);
                 }
                 return r ? describedText(*r, "describe (preview)") : std::string("null");
             },
             nb::arg("op"), nb::arg("args") = "{}")
        .def("topology_json",
             [](Document& d, const std::string& body) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 const cc::doc::Body* b = r && r->finalState ? r->finalState->body(body) : nullptr;
                 if (!b)
                     throw cc::doc::OpError("no body '" + body + "'");
                 return cc::doc::describeTopology(*b).dump();
             },
             nb::arg("body"))
        .def("reference_json",
             [](Document& d, const std::string& body, const std::string& kind, int topo) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 const cc::doc::Body* b = r && r->finalState ? r->finalState->body(body) : nullptr;
                 if (!b)
                     throw cc::doc::OpError("no body '" + body + "'");
                 const auto k = kind == "edge" ? cc::doc::RefKind::Edge
                              : kind == "vertex" ? cc::doc::RefKind::Vertex : cc::doc::RefKind::Face;
                 try {
                     return cc::doc::makeReference(*b, k, topo).dump();
                 } catch (const std::runtime_error& e) {
                     throw cc::doc::OpError(e.what());
                 }
             },
             nb::arg("body"), nb::arg("kind"), nb::arg("topo"))
        .def("interference_json",
             [](Document& d, const std::string& objects, const std::string& options) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 const Json opt = options.empty() ? Json::object() : Json::parse(options);
                 std::vector<cc::doc::InterferenceItem> items =
                     withLive(d, *r, [&](const cc::doc::LiveAssembly* live) { return cc::doc::interferenceItems(*r, live); });
                 keepWanted(items, Json::parse(objects));
                 cc::doc::InterferenceOptions o;
                 o.withinParts = opt.value("within_parts", false);
                 o.reportAllowed = opt.value("allowed", false);
                 o.changedOnly = opt.value("changed_only", false);
                 o.exact = opt.value("exact", true);
                 o.threads = opt.value("threads", 0);
                 o.minVolume = opt.value("min_volume", 1e-6);
                 o.allowed = r->definition ? cc::doc::allowedOverlaps(*r->definition) : std::vector<cc::doc::AllowedOverlap>{};
                 o.scope = scopeOf(d);
                 const cc::doc::InterferenceReport rep = offMain("interference", [&] { return cc::doc::checkInterference(items, o); });
                 const auto hitJson = [](const cc::doc::InterferenceHit& h) {
                     Json j = {{"a", h.a}, {"b", h.b}, {"volume", std::isfinite(h.volume) ? Json(h.volume) : Json()}, {"method", h.method},
                               {"cached", h.cached}};
                     if (h.isAllowed)
                         j["allowed"] = h.allowed;
                     return j;
                 };
                 Json out = {{"hits", Json::array()}, {"allowed", Json::array()}, {"failed", Json::array()},
                             {"stats", statsJson(rep.stats)}, {"cancelled", rep.cancelled}};
                 for (const auto& h : rep.hits)
                     out["hits"].push_back(hitJson(h));
                 for (const auto& h : rep.allowed)
                     out["allowed"].push_back(hitJson(h));
                 for (const auto& f : rep.failed)
                     out["failed"].push_back({{"a", f.a}, {"b", f.b}, {"error", f.error}});
                 return out.dump();
             },
             nb::arg("objects") = "[]", nb::arg("options") = "{}")
        .def("clearance_json",
             [](Document& d, const std::string& objects, const std::string& extra, const std::string& options) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 const Json opt = options.empty() ? Json::object() : Json::parse(options);
                 std::vector<cc::doc::InterferenceItem> items =
                     withLive(d, *r, [&](const cc::doc::LiveAssembly* live) { return cc::doc::interferenceItems(*r, live); });
                 keepWanted(items, Json::parse(objects));
                 // Curves (anything d.measure takes: sketch curves, edges, faces, a body's own) and polylines.
                 for (const Json& e : Json::parse(extra)) {
                     cc::doc::InterferenceItem it;
                     it.object = e.at("name").get<std::string>();
                     if (e.contains("points")) {
                         it.kind = cc::doc::InterferenceItem::Kind::Polyline;
                         for (const Json& p : e["points"])
                             it.points.push_back({p.at(0).get<double>(), p.at(1).get<double>(), p.at(2).get<double>()});
                         it.radius = e.value("radius", 0.0);
                         if (it.points.empty())
                             throw cc::doc::OpError("polyline '" + it.object + "' has no points");
                     } else {
                         it.local = it.shape = cc::doc::measuredShape(*r->finalState, e.at("item"));
                         TopExp_Explorer faces(it.local, TopAbs_FACE), solids(it.local, TopAbs_SOLID);
                         it.kind = solids.More() ? cc::doc::InterferenceItem::Kind::Solid
                                 : faces.More()  ? cc::doc::InterferenceItem::Kind::Surface
                                                 : cc::doc::InterferenceItem::Kind::Curve;
                         it.radius = e.value("radius", 0.0);
                     }
                     items.push_back(std::move(it));
                 }
                 cc::doc::ClearanceOptions o;
                 o.penetrationStep = opt.value("penetration_step", 0.0);
                 if (!std::isfinite(o.penetrationStep) || o.penetrationStep < 0 || (o.penetrationStep > 0 && o.penetrationStep < 1e-4))
                     throw cc::doc::OpError("penetration_step must be 0 or at least 0.0001 mm");
                 o.minGap = opt.contains("min_gap") && !opt["min_gap"].is_null() ? opt["min_gap"].get<double>() : -1.0;
                 o.closest = opt.value("closest", 10);
                 o.withinParts = opt.value("within_parts", false);
                 o.reportAllowed = opt.value("allowed", false);
                 o.exact = opt.value("exact", true);
                 o.threads = opt.value("threads", 0);
                 if (opt.contains("of"))
                     o.of = opt["of"].get<std::vector<std::string>>();
                 o.allowed = r->definition ? cc::doc::allowedOverlaps(*r->definition) : std::vector<cc::doc::AllowedOverlap>{};
                 const cc::doc::ClearanceReport rep = offMain("clearance", [&] { return cc::doc::checkClearance(items, o); });
                 const auto rowJson = [](const cc::doc::ClearanceRow& c) {
                     Json j = {{"a", c.a}, {"b", c.b}, {"distance", c.distance}, {"a_point", c.pa}, {"b_point", c.pb}, {"method", c.method},
                               {"contact", c.contact.empty() ? Json() : Json(c.contact)}, {"cached", c.cached}};
                     if (!c.contact.empty())
                         j["depth"] = c.depth;
                     if (c.isAllowed)
                         j["allowed"] = c.allowed;
                     return j;
                 };
                 Json out = {{"rows", Json::array()}, {"allowed", Json::array()}, {"failed", Json::array()},
                             {"stats", statsJson(rep.stats)}, {"cancelled", rep.cancelled}};
                 for (const auto& c : rep.rows)
                     out["rows"].push_back(rowJson(c));
                 for (const auto& c : rep.allowed)
                     out["allowed"].push_back(rowJson(c));
                 for (const auto& f : rep.failed)
                     out["failed"].push_back({{"a", f.a}, {"b", f.b}, {"error", f.error}});
                 return out.dump();
             },
             nb::arg("objects") = "[]", nb::arg("extra") = "[]", nb::arg("options") = "{}")
        .def("section_zones_json",
             [](Document& d, const std::string& section) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 const cc::doc::SectionAnalysis* s = nullptr;
                 for (const cc::doc::SectionAnalysis& x : r->definition->sections)
                     if (x.id == section || x.name == section)
                         s = &x;
                 if (!s)
                     throw cc::doc::OpError("no section '" + section + "'");
                 if (!s->zonal())
                     throw cc::doc::OpError("'" + s->name + "' is planar: zones are a zonal section's");
                 // (Placed parts: where the live assembly has them, read on the main thread while it works them out.)
                 const std::vector<cc::doc::SectionZone> zones = withLive(d, *r, [&](const cc::doc::LiveAssembly* live) {
                     return offMain("section zones", [&] { return cc::doc::sectionZones(*r, *s, live); });
                 });
                 Json out = Json::array();
                 for (const cc::doc::SectionZone& z : zones)
                     out.push_back({{"signs", z.signs}, {"at", z.at}, {"volume", z.volume}, {"removed", z.removed}});
                 return out.dump();
             },
             nb::arg("section"))
        // Point queries on a body ("<body>" or "<body>@<path>": where that occurrence is now), cc/kernel/Query.h. what:
        //   "classify": points (float64 x, y, z) -> int8 per point (1 in, 0 on within tol, -1 out)
        //   "nearest":  points -> (nearest float64 x, y, z; signed distance float64, negative inside; face int32, -1 none)
        //   "samples":  n points spread over its surface by area (seed) -> (float64 x, y, z; their normals, x, y, z)
        //   "info":     JSON {"solid", "deflection", "size", "triangles"}
        .def("query",
             [](Document& d, const std::string& object, const std::string& what, nb::bytes points, double tol, bool exact, int n,
                unsigned seed) -> nb::object {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 std::string id, path;
                 cc::doc::splitObjectId(object, id, path);
                 const cc::doc::Body* b = r && r->finalState ? r->finalState->body(id) : nullptr;
                 if (!b)
                     throw cc::doc::OpError("no body '" + id + "'");
                 // Placed: the query is in the body's own coordinates, the points taken there and the answers brought back.
                 bool placed = false;
                 cc::assembly::Xform pose;
                 if (!path.empty()) {
                     for (const cc::doc::PlacedBody& p : cc::doc::placedBodies(*r))
                         if (p.body == id && p.path == path && r->assembly) {
                             pose = withLive(d, *r, [&](const cc::doc::LiveAssembly* live) {
                                 return live ? live->pose(p.part) : r->assembly->poses[size_t(p.part)];
                             });
                             placed = true;
                         }
                     if (!placed)
                         throw cc::doc::OpError("no occurrence '" + path + "' of body '" + id + "'");
                 }
                 const cc::assembly::Xform back = pose.inverse();
                 std::vector<std::array<double, 3>> q(points.size() / sizeof(double) / 3);
                 std::memcpy(q.data(), points.c_str(), q.size() * sizeof(q[0]));
                 if (placed)
                     for (auto& p : q) {
                         const cc::assembly::Vec3 v = back.apply(cc::assembly::Vec3(p[0], p[1], p[2]));
                         p = {v[0], v[1], v[2]};
                     }
                 const auto toWorld = [&](std::vector<double>& xyz) {
                     if (placed)
                         for (size_t i = 0; i + 2 < xyz.size(); i += 3) {
                             const cc::assembly::Vec3 v = pose.apply(cc::assembly::Vec3(xyz[i], xyz[i + 1], xyz[i + 2]));
                             xyz[i] = v[0];
                             xyz[i + 1] = v[1];
                             xyz[i + 2] = v[2];
                         }
                 };
                 const auto bytes = [](const auto& v) {
                     return nb::bytes(reinterpret_cast<const char*>(v.data()), v.size() * sizeof(v[0]));
                 };
                 const cc::doc::Body& body = *b;
                 if (what == "classify") {
                     const std::vector<signed char> c = offMain("point classification", [&] { return shapeQueryOf(body)->classify(q, tol); });
                     return bytes(c);
                 }
                 if (what == "nearest") {
                     cc::kernel::ShapeQuery::Nearest near = offMain("nearest points", [&] { return shapeQueryOf(body)->nearest(q, exact); });
                     toWorld(near.points);
                     return nb::make_tuple(bytes(near.points), bytes(near.distances), bytes(near.faces));
                 }
                 if (what == "samples") {
                     std::vector<double> normals;
                     std::vector<double> s = offMain("surface samples", [&] { return shapeQueryOf(body)->samples(n, seed, &normals); });
                     toWorld(s);
                     if (placed)
                         for (size_t i = 0; i + 2 < normals.size(); i += 3) {
                             const cc::assembly::Vec3 v = pose.r * cc::assembly::Vec3(normals[i], normals[i + 1], normals[i + 2]);
                             normals[i] = v[0];
                             normals[i + 1] = v[1];
                             normals[i + 2] = v[2];
                         }
                     return nb::make_tuple(bytes(s), bytes(normals));
                 }
                 if (what == "info") {
                     const auto sq = offMain("point queries", [&] { return shapeQueryOf(body); });
                     return nb::str(Json{{"solid", sq->solid()}, {"deflection", sq->deflection()}, {"size", sq->size()},
                                         {"triangles", sq->triangles()}}.dump().c_str());
                 }
                 throw cc::doc::OpError("query: classify | nearest | samples | info, not '" + what + "'");
             },
             nb::arg("object"), nb::arg("what"), nb::arg("points") = nb::bytes("", 0), nb::arg("tol") = 1e-6, nb::arg("exact") = true,
             nb::arg("n") = 0, nb::arg("seed") = 1u)
        .def("measure_json",
             [](Document& d, const std::string& a, const std::string& b) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 // An occurrence's body: where it is now.
                 const auto placed = [&](const std::string& text) {
                     Json j = Json::parse(text);
                     if (!j.contains("occurrence"))
                         return j;
                     const std::string path = j["occurrence"].get<std::string>();
                     for (const cc::doc::PlacedBody& p : cc::doc::placedBodies(*r))
                         if (p.body == j.value("body", "") && p.path == path && r->assembly) {
                             const cc::assembly::Xform x = withLive(d, *r, [&](const cc::doc::LiveAssembly* live) {
                                 return live ? live->pose(p.part) : r->assembly->poses[size_t(p.part)];
                             });
                             j["transform"] = {x.r(0, 0), x.r(0, 1), x.r(0, 2), x.p[0], x.r(1, 0), x.r(1, 1), x.r(1, 2), x.p[1],
                                               x.r(2, 0), x.r(2, 1), x.r(2, 2), x.p[2]};
                             return j;
                         }
                     throw cc::doc::OpError("no occurrence '" + path + "' of that body");
                 };
                 const Json ja = placed(a), jb = b.empty() ? Json() : placed(b);
                 return offMain("measure", [&] {
                     return (b.empty() ? cc::doc::measureItem(*r->finalState, ja) : cc::doc::measureBetween(*r->finalState, ja, jb)).dump();
                 });
             },
             nb::arg("a"), nb::arg("b") = "")
        .def("resolve_json",
             [](Document& d, const std::string& ref) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 const auto res = cc::doc::resolveReference(*r->finalState, Json::parse(ref));
                 return Json{{"body", res.body}, {"kind", cc::doc::refKindName(res.kind)}, {"topo", res.topo},
                             {"how", res.how}, {"message", res.message}}.dump();
             },
             nb::arg("ref"))
        .def("assembly_json",
             [](Document& d) {
                 if (d.readOnly()) {
                     NoGil unlocked;
                     const auto r = d.result(true);
                     return r->assembly ? cc::doc::describeAssembly(*r->definition, *r->assembly).dump() : std::string("null");
                 }
                 return onAssembly(d, [&] {
                     cc::doc::LiveAssembly* live;
                     {
                         NoGil unlocked;
                         live = d.assembly();
                     }
                     return live ? live->describe(*d.definition()).dump() : std::string("null");
                 });
             })
        .def("assembly_drive",
             [](Document& d, const std::string& joint, const std::string& values, const std::string& prefix) {
                 return onAssembly(d, [&] {
                     auto& live = liveAssembly(d);
                     live.markStep();   // (a pending move of its own, as long as it isn't committed)
                     return assemblyCall([&] { return live.drive(*d.definition(), joint, Json::parse(values), prefix); });
                 });
             },
             nb::arg("joint"), nb::arg("values"), nb::arg("prefix") = "")
        .def("assembly_drag",
             [](Document& d, const std::string& path, const std::string& to, const std::string& grab) {
                 return onAssembly(d, [&] {
                     auto& live = liveAssembly(d);
                     return assemblyCall([&] { return live.drag(path, Json::parse(to), grab.empty() ? Json() : Json::parse(grab)); });
                 });
             },
             nb::arg("path"), nb::arg("to"), nb::arg("grab") = "")
        .def("assembly_end_drag", [](Document& d) { onAssembly(d, [&] { liveAssembly(d).endDrag(); }); })
        .def("assembly_place",
             [](Document& d, const std::string& path, const std::string& transform) {
                 return onAssembly(d, [&] {
                     auto& live = liveAssembly(d);
                     return assemblyCall([&] { return live.place(path, Json::parse(transform)); });
                 });
             },
             nb::arg("path"), nb::arg("transform"))
        .def("assembly_rest", [](Document& d) { return onAssembly(d, [&] { return liveAssembly(d).toRest().dump(); }); })
        .def("assembly_pose_path",
             [](Document& d, const std::string& name, int frames, const std::string& sample) {
                 return onAssembly(d, [&] {
                     auto& live = liveAssembly(d);
                     return assemblyCall([&] {
                         const auto def = d.definition();
                         const auto it = std::find_if(def->namedPoses.begin(), def->namedPoses.end(),
                                                      [&](const cc::doc::NamedPose& p) { return p.name == name; });
                         if (it == def->namedPoses.end())
                             throw cc::doc::FeatureError("'name': no pose '" + name + "'");
                         return live.posePath(*it, frames, sample.empty() ? std::vector<std::string>{} : Json::parse(sample).get<std::vector<std::string>>());
                     });
                 });
             },
             nb::arg("name"), nb::arg("frames") = 20, nb::arg("sample") = "")
        .def("assembly_pending", [](Document& d) { return onAssembly(d, [&] { return liveAssembly(d, false).pending().dump(); }); })
        .def("assembly_commit", [](Document& d, const std::string& label) { return d.commitAssembly(label); },
             nb::arg("label") = "Move")
        .def("position_pending", [](Document& d) { return d.positionPending(); })
        .def("position_moved", [](Document& d) { return d.positionMoved(); })
        .def("capture_position",
             [](Document& d) {
                 cc::py::NoGil unlocked;
                 return d.capturePosition();
             })
        .def("revert_position", [](Document& d) { return d.revertPosition(); })
        .def("assembly_motion",
             [](Document& d, const std::string& spec, bool notify) {
                 return onAssembly(d, [&] {
                     auto& live = liveAssembly(d);
                     return assemblyCall([&] { return live.motion(*d.definition(), Json::parse(spec), notify); });
                 });
             },
             nb::arg("spec"), nb::arg("notify") = false)
        .def("save", [](Document& d, const std::string& path) { cc::py::NoGil unlocked; d.save(path); }, nb::arg("path"))
        // (These read files and wait on rebuilds where they're called, their ops carried to the main thread one by one.)
        .def("import_file",
             [](Document& d, const std::string& path, double scale, const std::string& name, bool asMesh, const std::string& options) {
                 d.requireWritable();
                 NoGil unlocked;
                 const Json opts = options.empty() ? Json::object() : Json::parse(options);
                 const Json data = offMain("import", [&] { return cc::doc::prepareImport(path, scale, opts); });   // (a big STEP takes a while)
                 return cc::doc::applyImport(d, data, name).dump();
             },
             nb::arg("path"), nb::arg("scale") = 1.0, nb::arg("name") = "", nb::arg("as_mesh") = false, nb::arg("options") = "")
        .def("import_assembly",
             [](Document& d, const std::string& path, const std::string& options) {
                 d.requireWritable();
                 NoGil unlocked;
                 const Json opts = Json::parse(options);
                 const bool assembly = d.definition()->isAssembly();
                 const std::filesystem::path folder = assembly ? cc::doc::importPartsFolder(d, opts) : std::filesystem::path();
                 const Json data = offMain("import", [&] {
                     Json read = cc::doc::prepareImportAssembly(path, opts);
                     return assembly ? cc::doc::writeImportParts(std::move(read), folder) : read;   // (an assembly's part files)
                 });
                 return cc::doc::applyImportAssembly(d, data, opts).dump();
             },
             nb::arg("path"), nb::arg("options"))
        .def("insert_design",
             [](Document& d, const std::string& path, const std::string& options) {
                 NoGil unlocked;
                 if (Json::parse(options).value("flexible", false))
                     return cc::doc::applyFlexibleInsert(d, path, Json::parse(options)).dump();   // (its parts as they're kept)
                 const std::string configuration = Json::parse(options).value("configuration", std::string());
                 const Json simplify = Json::parse(options).value("simplify", Json());
                 // Inserted already: one more occurrence, its snapshot shared (not read, let alone built, again).
                 if (const auto again = cc::doc::placeAgain(d, path, configuration, Json::parse(options)))
                     return again->dump();
                 Json prepared = offMain("insert design", [&] {
                     return cc::doc::simplifyPrepared(cc::doc::prepareExternal(path, configuration), simplify);
                 });
                 if (const Json o = Json::parse(options); o.contains("mirror") && !o["mirror"].is_null())
                     prepared["mirror"] = o["mirror"];   // (mirrored when built: Update keeps it, cc/doc/Project.h)
                 return cc::doc::applyInsert(d, prepared, Json::parse(options)).dump();
             },
             nb::arg("path"), nb::arg("options"))
        .def("mirror_occurrence",
             [](Document& d, const std::string& occurrence, const std::string& plane) {
                 // (the plan reads the live assembly on its thread; the file read off the main thread; the insert one op)
                 const Json spec = Json::parse(plane);
                 const Json plan = onAssembly(d, [&] { return cc::doc::planMirrorOccurrence(d, occurrence, spec); });
                 NoGil unlocked;
                 Json prepared;
                 if (plan.value("read", true))
                     prepared = offMain("mirror component", [&] {
                         return cc::doc::prepareExternal(plan.at("source").get<std::string>(), plan.value("configuration", std::string()));
                     });
                 return cc::doc::applyMirrorOccurrence(d, plan, std::move(prepared)).dump();
             },
             nb::arg("occurrence"), nb::arg("plane"))
        .def("insert_many",
             [](Document& d, const std::string& items) {
                 NoGil unlocked;
                 const Json list = Json::parse(items);
                 // Each file once, read side by side (a few at a time: a big one's snapshot is hundreds of MB in memory).
                 const auto files = cc::doc::insertFilesToRead(d, list);
                 std::map<std::string, Json> prepared;
                 offMain("insert designs", [&] {
                     std::mutex m;
                     std::atomic<size_t> next{0};
                     std::exception_ptr failed;
                     const auto work = [&] {
                         for (size_t i; (i = next++) < files.size();) {
                             try {
                                 const auto& f = files[i];
                                 Json p = cc::doc::simplifyPrepared(cc::doc::prepareExternal(f.path, f.configuration), f.simplify);
                                 if (!f.mirror.is_null())
                                     p["mirror"] = f.mirror;   // (mirrored when built)
                                 std::lock_guard lock(m);
                                 prepared[cc::doc::insertKey(f.path, f.configuration, f.simplify, f.mirror)] = std::move(p);
                             } catch (...) {
                                 std::lock_guard lock(m);
                                 if (!failed)
                                     failed = std::current_exception();
                             }
                         }
                     };
                     std::vector<std::thread> threads;
                     const size_t n = std::min<size_t>(files.size(), 3);
                     for (size_t t = 1; t < n; ++t)
                         threads.emplace_back(work);
                     work();
                     for (auto& t : threads)
                         t.join();
                     if (failed)
                         std::rethrow_exception(failed);
                     return 0;
                 });
                 return cc::doc::applyInsertMany(d, list, prepared).dump();
             },
             nb::arg("items"))
        .def("replace_occurrence",
             [](Document& d, const std::string& occurrence, const std::string& path, const std::string& configuration, bool all) {
                 NoGil unlocked;
                 Json prepared;
                 if (cc::doc::replaceNeedsRead(d, path, configuration, all))
                     prepared = offMain("replace component", [&] { return cc::doc::prepareExternal(path, configuration); });
                 return cc::doc::replaceOccurrence(d, occurrence, path, prepared, configuration, all).dump();
             },
             nb::arg("occurrence"), nb::arg("path"), nb::arg("configuration") = "", nb::arg("all") = false)
        .def("references", [](Document& d) {
            NoGil unlocked;
            return cc::doc::listReferences(d).dump();
        })
        .def("dependency_tree", [](Document& d) {
            NoGil unlocked;
            const auto definition = d.definition(); const auto path = d.path();
            return offMain("read dependency tree", [&] { return cc::doc::dependencyTree(*definition, path).dump(); });
        })
        .def("find_missing_references", [](Document& d, const std::string& folder) {
            NoGil unlocked;
            const auto definition = d.definition(); const auto path = d.path();
            return offMain("find missing references", [&] { return cc::doc::findMissingReferences(*definition, path, folder).dump(); });
        })
        .def("repair_references", [](Document& d, const std::string& replacements) {
            NoGil unlocked;
            return offMain("validate replacements", [&] { return cc::doc::repairReferences(d, Json::parse(replacements)); });
        })
        .def("portable_copy", [](Document& d, const std::string& folder, bool gitProject) {
            NoGil unlocked;
            const auto definition = cc::doc::portableSnapshot(d); const auto path = d.path();
            return offMain("portable copy", [&] { return cc::doc::portableCopy(*definition, path, folder, gitProject).dump(); });
        }, nb::arg("folder"), nb::arg("git_project") = false)
        .def("update_references",
             [](Document& d, const std::string& ref, bool recurse, bool includeSketches) {
                 NoGil unlocked;
                 return cc::doc::updateReferences(d, ref, recurse, includeSketches).dump();
             },
             nb::arg("ref"), nb::arg("recurse"), nb::arg("include_sketches") = false)
        .def("pin_reference",
             [](Document& d, const std::string& ref, bool pinned, int version) {
                 NoGil unlocked;
                 cc::doc::pinReference(d, ref, pinned, version > 0 ? std::optional<int>(version) : std::nullopt);
             },
             nb::arg("ref"), nb::arg("pinned"), nb::arg("version"))
        .def("break_reference", [](Document& d, const std::string& ref) { cc::doc::breakReference(d, ref); }, nb::arg("ref"))
        .def("derive",
             [](Document& d, const std::string& path, const std::string& options) { return cc::doc::applyDerive(d, path, Json::parse(options)).dump(); },
             nb::arg("path"), nb::arg("options"))
        .def("insert_assembly_sketch",
             [](Document& d, const std::string& assembly, const std::string& sketch, const std::string& occurrence, const std::string& name) {
                 return cc::doc::insertAssemblySketch(d, assembly, sketch, occurrence, name).dump();
             },
             nb::arg("assembly"), nb::arg("sketch"), nb::arg("occurrence"), nb::arg("name"))
        .def("relink_references", [](Document& d, const std::string& from, const std::string& to) { return cc::doc::relinkReferences(d, from, to); },
             nb::arg("from"), nb::arg("to"))
        .def("save_to_project",
             [](Document& d, const std::string& folder, const std::string& name, const std::string& comment) {
                 return cc::doc::saveToProject(d, folder, name, comment);
             },
             nb::arg("folder"), nb::arg("name"), nb::arg("comment"))
        .def("pictures",
             [](Document& d) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 Json out = Json::array();
                 if (r->finalState)
                     for (const auto& [id, p] : r->finalState->pictures) {
                         const gp_Pnt o = p.frame.Location();
                         const gp_Dir n = p.frame.Direction();
                         const gp_Dir x = p.frame.XDirection();
                         Json j{{"id", id}, {"kind", p.isDecal ? "decal" : "canvas"}, {"width", p.width}, {"height", p.height}, {"opacity", p.opacity},
                                {"origin", Json::array({o.X(), o.Y(), o.Z()})}, {"normal", Json::array({n.X(), n.Y(), n.Z()})}, {"x", Json::array({x.X(), x.Y(), x.Z()})}};
                         if (p.isDecal)
                             j["body"] = p.body;
                         out.push_back(std::move(j));
                     }
                 return out.dump();
             })
        .def("drawing_json",
             [](Document& d, const std::string& id) {
                 const cc::doc::SheetGeometry g = offMain("drawing", [&] { return sheetOf(d, id); });
                 Json strokes = Json::array(), texts = Json::array();
                 for (const auto& s : g.strokes)
                     strokes.push_back({{"layer", int(s.layer)}, {"closed", s.closed}, {"filled", s.filled}, {"points", s.points}});
                 for (const auto& t : g.texts)
                     texts.push_back({{"layer", int(t.layer)}, {"at", t.at}, {"height", t.height}, {"angle", t.angle}, {"anchor", t.anchor}, {"text", t.text}});
                 return Json{{"width", g.width}, {"height", g.height}, {"scale", g.scale}, {"views", g.views}, {"dimensions", g.dimensions}, {"warnings", g.warnings},
                             {"strokes", strokes}, {"texts", texts}}.dump();
             },
             nb::arg("id"))
        .def("drawing_export",
             [](Document& d, const std::string& id, const std::string& path) {
                 offMain("drawing export", [&] {
                     const cc::doc::SheetGeometry g = sheetOf(d, id);
                     const std::string ext = path.size() > 4 ? path.substr(path.size() - 4) : std::string();
                     if (ext == ".pdf")
                         cc::doc::writeSheetPdf(path, g);
                     else if (ext == ".dxf")
                         cc::doc::writeSheetDxf(path, g);
                     else
                         cc::doc::writeSheetSvg(path, g);
                 });
             },
             nb::arg("id"), nb::arg("path"))
        .def("drawing_png",
             [](Document& d, const std::string& id, double scale) {
                 const std::vector<uint8_t> png = offMain("drawing png", [&] { return cc::doc::sheetPng(sheetOf(d, id), scale); });
                 return nb::bytes(reinterpret_cast<const char*>(png.data()), png.size());
             },
             nb::arg("id"), nb::arg("scale"))
        .def("cut_list_json",
             [](Document& d) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 Json out = Json::array();
                 if (r->finalState)
                     for (const auto& [id, m] : r->finalState->weldMembers)
                         if (r->finalState->body(id))
                             out.push_back({{"body", r->bodyName(id)}, {"profile", m.profile}, {"length", m.length}});
                 return out.dump();
             })
        .def("mold_analysis",
             [](Document& d, const std::string& body, double x, double y, double z) {
                 return offMain("mold analysis", [&] {
                     const cc::doc::RegenResultPtr r = d.result(true);
                     const cc::doc::Body* b = r->finalState ? r->finalState->body(body) : nullptr;
                     if (!b)
                         throw std::runtime_error("no body '" + body + "'");
                     return cc::doc::moldAnalysis(*b, {x, y, z}).dump();
                 });
             },
             nb::arg("body"), nb::arg("x"), nb::arg("y"), nb::arg("z"))
        .def("bom_json",
             [](Document& d) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 return offMain("bom", [&] { return cc::doc::billOfMaterials(*r).dump(); });
             })
        .def("fork",
             [](const Document& d, const std::string& name) { return std::shared_ptr<Document>(d.fork(name).release()); },
             nb::arg("name") = "")
        .def("render_png",
             [](Document& d, const std::string& spec) {
                 const Json j = Json::parse(spec);
                 std::vector<uint8_t> png;
                 std::vector<std::vector<uint8_t>> pngs;   // "views": [{yaw, pitch, zoom?, width?, height?}]: each, from one gathering of the bodies
                 {
                     cc::py::NoGil unlocked;
                     const cc::doc::RegenResultPtr r = d.result(true);
                     // Capture before going to a worker: this can also be called
                     // inside a form callback on the window's thread.
                     const auto snapshot = withLive(d, *r, [&](const cc::doc::LiveAssembly* live) {
                         std::map<std::string, Json> routes;
                         for (const auto& f : r->definition->features)
                             if (f->type == "deformation" && !f->suppressed && r->finalState && r->finalState->body(f->id + ".b0"))
                                 routes[f->id + ".b0"] = cc::doc::placedDeformation(f->data.at("recipe"), r->assembly.get(), live);
                             else if (f->type == "tendon" && !f->suppressed)
                                 routes[f->id + ".b0"] = cc::doc::placedTendon(f->data.at("route"), r->assembly.get(), live);
                         return std::make_pair(cc::doc::interferenceItems(*r, live), routes);
                     });
                     cc::doc::Regenerator::runPumping([&] {   // (off the main thread, the window alive)
                     cc::kernel::RenderOptions o;
                     o.width = j.value("width", 1000);
                     o.height = j.value("height", 750);
                     o.yaw = j.value("yaw", -45.0);
                     o.pitch = j.value("pitch", 30.0);
                     o.zoom = j.value("zoom", 1.0);
                     o.edges = j.value("edges", true);
                     if (j.contains("background")) {
                         o.gradient = false;
                         for (size_t k = 0; k < 3; ++k)
                             o.background[k] = j["background"].at(k).get<float>();
                     }
                     std::vector<cc::kernel::RenderBody> bodies;
                     if (r && r->finalState) {
                         const cc::doc::Definition& def = *r->definition;
                         std::set<std::string> only;
                         if (j.contains("bodies"))
                             for (const Json& b : j["bodies"])
                                 only.insert(b.get<std::string>());
                         const auto threads = cc::doc::threadFaces(*r->finalState);
                         const auto display = cc::doc::tendonDisplay(def);
                         for (const cc::doc::InterferenceItem& item : snapshot.first) {
                             const std::string& body = item.body;
                             if (!only.empty() && !only.count(body))
                                 continue;
                             cc::kernel::RenderBody out;
                             const auto tendon = snapshot.second.find(body);
                             if (tendon != snapshot.second.end()) {
                                 if (!tendon->second.value("visible", true)) continue;
                                 const auto mesh = tendon->second.contains("anchors") ? cc::doc::sampleDeformation(tendon->second).mesh
                                                                                     : cc::doc::tendonMesh(tendon->second);
                                 for (const auto& v : mesh->vertices) out.mesh.points.push_back({v.px, v.py, v.pz});
                                 for (size_t k = 0; k < mesh->indices.size(); k += 3)
                                     out.mesh.tris.push_back({int(mesh->indices[k]), int(mesh->indices[k+1]), int(mesh->indices[k+2])});
                                 out.faceted = true;
                             } else {
                                 out.mesh = cc::kernel::meshOf(item.shape);
                                 out.faceted = item.kind == cc::doc::InterferenceItem::Kind::Mesh;
                             }
                             if (const cc::doc::Body* b = r->finalState->body(body))
                                 for (const cc::doc::ThreadFace& raw : threads) {
                                     if (raw.body != body)
                                         continue;
                                     const cc::doc::ThreadFace t = cc::doc::transformed(raw, item.shape.Location().Transformation() * b->shape.Location().Transformation().Inverted());
                                     out.threads.push_back({t.origin, t.direction, t.radius, t.pitch, t.start, t.end, t.rightHanded, t.internal});
                                 }
                             // Its colour as the window draws it (MainWindow's): its Appearance, else its material's, else
                             // how it looked in its own file (an inserted design's); its faces' own colours over that.
                             const auto rgb = [](const std::string& c, std::array<float, 3>& to) {
                                 if (c.size() != 7 || c[0] != '#')
                                     return false;
                                 for (size_t k = 0; k < 3; ++k)
                                     to[k] = float(std::stoi(c.substr(1 + 2 * k, 2), nullptr, 16)) / 255.f;
                                 return true;
                             };
                             const cc::doc::Body* own = r->finalState->body(body);
                             if (own && !own->look.empty())
                                 rgb(own->look, out.color);
                             if (const auto mat = def.bodyMaterial.find(body); mat != def.bodyMaterial.end())
                                 if (const cc::doc::Material* m = cc::doc::findMaterial(def, mat->second))
                                     rgb(m->color, out.color);
                             if (const auto look = def.bodyAppearance.find(body); look != def.bodyAppearance.end())
                                 rgb(look->second.color, out.color);
                             if (tendon != snapshot.second.end() && !tendon->second.contains("anchors"))
                                 rgb(cc::doc::tendonReadout(tendon->second, display).at("color").get<std::string>(), out.color);
                             if (own && !out.faceted) {
                                 std::map<int, std::array<float, 3>> faceColors;
                                 for (const auto& [topo, color] : own->faceLooks)
                                     rgb(color, faceColors[topo]);
                                 for (const cc::doc::FaceAppearance& f : def.faceAppearance) {
                                     const cc::doc::Resolved at = cc::doc::resolveReference(*r->finalState, f.face);
                                     if (at.body == body)
                                         for (int topo : at.topo)
                                             rgb(f.look.color, faceColors[topo]);
                                 }
                                 if (!faceColors.empty()) {   // meshed again with each triangle's face, placed as the item is
                                     const auto t = own->topology();
                                     std::vector<TopoDS_Shape> faces;
                                     for (int i = 1; i <= t->faces.Extent(); ++i)
                                         faces.push_back(t->faces(i));
                                     std::vector<int> faceOf;
                                     out.mesh = cc::kernel::meshOfFaces(own->shape, faces, faceOf);
                                     const gp_Trsf place = item.shape.Location().Transformation() * own->shape.Location().Transformation().Inverted();
                                     for (auto& p : out.mesh.points) {
                                         const gp_Pnt q = gp_Pnt(p[0], p[1], p[2]).Transformed(place);
                                         p = {q.X(), q.Y(), q.Z()};
                                     }
                                     out.triColors.assign(out.mesh.tris.size(), out.color);
                                     for (size_t k = 0; k < faceOf.size() && k < out.triColors.size(); ++k)
                                         if (const auto c = faceColors.find(faceOf[k]); c != faceColors.end())
                                             out.triColors[k] = c->second;
                                 }
                             }
                             // A colour per mesh point (cc.scan's deviation maps): "rrggbb" for each, run together.
                             if (j.contains("point_colors") && j["point_colors"].contains(body)) {
                                 const std::string hex = j["point_colors"][body].get<std::string>();
                                 if (hex.size() == out.mesh.points.size() * 6) {
                                     out.pointColors.resize(out.mesh.points.size());
                                     for (size_t i = 0; i < out.pointColors.size(); ++i)
                                         for (size_t k = 0; k < 3; ++k)
                                             out.pointColors[i][k] = float(std::stoi(hex.substr(i * 6 + k * 2, 2), nullptr, 16)) / 255.f;
                                 }
                             }
                             const auto see = def.bodyOpacity.find(body);
                             if (see != def.bodyOpacity.end())
                                 out.opacity = float(see->second);
                             bodies.push_back(std::move(out));
                         }
                     }
                     std::vector<cc::kernel::RenderMark> marks;
                     if (j.contains("marks"))
                         for (const Json& m : j["marks"]) {
                             cc::kernel::RenderMark mark;
                             for (size_t k = 0; k < 3; ++k) {
                                 mark.point[k] = m["point"].at(k).get<double>();
                                 mark.color[k] = m["color"].at(k).get<float>();
                             }
                             mark.text = m.value("text", std::string());
                             marks.push_back(std::move(mark));
                         }
                     if (j.contains("views")) {
                         for (const Json& v : j["views"]) {
                             cc::kernel::RenderOptions ov = o;
                             ov.yaw = v.value("yaw", o.yaw);
                             ov.pitch = v.value("pitch", o.pitch);
                             ov.zoom = v.value("zoom", o.zoom);
                             ov.width = v.value("width", o.width);
                             ov.height = v.value("height", o.height);
                             pngs.push_back(cc::kernel::encodePng(cc::kernel::softRender(bodies, marks, ov)));
                         }
                         return;
                     }
                     png = cc::kernel::encodePng(cc::kernel::softRender(bodies, marks, o));
                     }, "render");
                 }
                 if (j.contains("views")) {
                     nb::list out;
                     for (const auto& p : pngs)
                         out.append(nb::bytes(reinterpret_cast<const char*>(p.data()), p.size()));
                     return nb::object(out);
                 }
                 return nb::object(nb::bytes(reinterpret_cast<const char*>(png.data()), png.size()));
             },
             nb::arg("spec"))
        .def("mesh_arrays",
             [](Document& d, const std::string& body) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 const cc::doc::Body* b = r->finalState ? r->finalState->body(body) : nullptr;
                 if (!b)
                     throw std::runtime_error("no body '" + body + "'");
                 const cc::kernel::TriMesh m = cc::kernel::meshOf(b->shape);
                 return nb::make_tuple(nb::bytes(reinterpret_cast<const char*>(m.points.data()), m.points.size() * sizeof(m.points[0])),
                                       nb::bytes(reinterpret_cast<const char*>(m.tris.data()), m.tris.size() * sizeof(m.tris[0])));
             },
             nb::arg("body"))
        .def("mesh_face_arrays",
             [](Document& d, const std::string& body, double deflection, double angle) {
                 cc::kernel::TriMesh m;
                 std::vector<int> faceOf;
                 {
                     cc::py::NoGil unlocked;
                     const cc::doc::RegenResultPtr r = d.result(true);
                     const cc::doc::Body* b = r->finalState ? r->finalState->body(body) : nullptr;
                     if (!b)
                         throw std::runtime_error("no body '" + body + "'");
                     const auto t = b->topology();
                     std::vector<TopoDS_Shape> faces;
                     for (int i = 1; i <= t->faces.Extent(); ++i)
                         faces.push_back(t->faces(i));
                     m = cc::kernel::meshOfFaces(b->shape, faces, faceOf, deflection, angle);
                 }
                 return nb::make_tuple(nb::bytes(reinterpret_cast<const char*>(m.points.data()), m.points.size() * sizeof(m.points[0])),
                                       nb::bytes(reinterpret_cast<const char*>(m.tris.data()), m.tris.size() * sizeof(m.tris[0])),
                                       nb::bytes(reinterpret_cast<const char*>(faceOf.data()), faceOf.size() * sizeof(int)));
             },
             nb::arg("body"), nb::arg("deflection") = 0.0, nb::arg("angle") = 0.35)
        .def("mesh_noise",
             [](Document& d, const std::string& body) {
                 const cc::doc::RegenResultPtr r = d.result(true);
                 const cc::doc::Body* b = r->finalState ? r->finalState->body(body) : nullptr;
                 if (!b)
                     throw std::runtime_error("no body '" + body + "'");
                 std::vector<float> e = cc::kernel::meshNoise(cc::kernel::meshOf(b->shape));
                 std::sort(e.begin(), e.end());
                 const auto at = [&](double q) { return e.empty() ? 0.0 : double(e[std::min(e.size() - 1, size_t(q * double(e.size())))]); };
                 return Json{{"median", at(0.5)}, {"p90", at(0.9)}, {"max", e.empty() ? 0.0 : double(e.back())}}.dump();
             },
             nb::arg("body"))
        .def("mesh_planes",
             [](Document& d, const std::string& body, double angle) {
                 const cc::doc::RegenResultPtr r = d.result(true);
                 const cc::doc::Body* b = r->finalState ? r->finalState->body(body) : nullptr;
                 if (!b)
                     throw std::runtime_error("no body '" + body + "'");
                 Json out = Json::array();
                 for (const auto& p : cc::kernel::meshPlanes(cc::kernel::meshOf(b->shape), angle))
                     out.push_back({{"origin", p.origin}, {"normal", p.normal}, {"area", p.area}, {"rms", p.rms}});
                 return out.dump();
             },
             nb::arg("body"), nb::arg("angle"))
        .def("mesh_mirror_error",
             [](Document& d, const std::string& body, int axis, double at) {
                 const cc::doc::RegenResultPtr r = d.result(true);
                 const cc::doc::Body* b = r->finalState ? r->finalState->body(body) : nullptr;
                 if (!b)
                     throw std::runtime_error("no body '" + body + "'");
                 return Json(cc::kernel::mirrorError(cc::kernel::meshOf(b->shape), axis, at)).dump();
             },
             nb::arg("body"), nb::arg("axis"), nb::arg("at"))
        .def("mesh_section",
             [](Document& d, const std::string& body, const std::string& spec) {
                 const Json j = Json::parse(spec);
                 const cc::doc::RegenResultPtr r = d.result(true);
                 const cc::doc::Body* b = r->finalState ? r->finalState->body(body) : nullptr;
                 if (!b)
                     throw std::runtime_error("no body '" + body + "'");
                 gp_Ax3 frame;
                 const Json& plane = j.at("plane");
                 if (!plane.is_string() || !cc::doc::standardPlane(plane.get<std::string>(), frame)) {
                     const cc::doc::FeaturePtr f = plane.is_string() ? r->definition->feature(plane.get<std::string>()) : nullptr;
                     const auto it = f ? r->finalState->planes.find(f->id) : r->finalState->planes.end();
                     if (it == r->finalState->planes.end())
                         throw std::runtime_error("'plane': XY, XZ, YZ or a construction plane");
                     frame = it->second.frame;
                 }
                 const double offset = j.value("offset", 0.0);
                 const gp_Pnt o = frame.Location().Translated(gp_Vec(frame.Direction()) * offset);
                 const auto xyz = [](const gp_XYZ& v) { return std::array<double, 3>{v.X(), v.Y(), v.Z()}; };
                 const auto loops = cc::kernel::meshSection(cc::kernel::meshOf(b->shape), xyz(o.XYZ()), xyz(frame.XDirection().XYZ()), xyz(frame.YDirection().XYZ()));
                 Json closed = Json::array();
                 for (char c : loops.closed)
                     closed.push_back(c != 0);
                 return Json{{"loops", loops.loops}, {"closed", closed}, {"frame", {{"origin", xyz(o.XYZ())}, {"x", xyz(frame.XDirection().XYZ())}, {"y", xyz(frame.YDirection().XYZ())}}}}.dump();
             },
             nb::arg("body"), nb::arg("spec"))
        .def("mesh_distances",
             [](Document& d, const std::string& mesh, const std::string& bodies, int samples, bool fromMesh) {
                 cc::kernel::SampledDistances out;
                 {
                     cc::py::NoGil unlocked;
                     const cc::doc::RegenResultPtr r = d.result(true);
                     const cc::doc::Body* m = r->finalState ? r->finalState->body(mesh) : nullptr;
                     if (!m)
                         throw std::runtime_error("no body '" + mesh + "'");
                     cc::kernel::TriMesh scan = cc::kernel::meshOf(m->shape), others;
                     for (const Json& id : Json::parse(bodies)) {
                         const cc::doc::Body* b = r->finalState->body(id.get<std::string>());
                         if (!b)
                             throw std::runtime_error("no body " + id.dump());
                         // Finely: a body's own chords mustn't read as deviation.
                         const cc::kernel::TriMesh one = cc::kernel::meshOf(b->shape, 0.01, 0.1);
                         const int base = int(others.points.size());
                         others.points.insert(others.points.end(), one.points.begin(), one.points.end());
                         for (const auto& t : one.tris)
                             others.tris.push_back({t[0] + base, t[1] + base, t[2] + base});
                     }
                     out = fromMesh ? cc::kernel::sampleDistances(scan, others, samples) : cc::kernel::sampleDistances(others, scan, samples);
                 }
                 return nb::make_tuple(nb::bytes(reinterpret_cast<const char*>(out.points.data()), out.points.size() * sizeof(float)),
                                       nb::bytes(reinterpret_cast<const char*>(out.distances.data()), out.distances.size() * sizeof(float)));
             },
             nb::arg("mesh"), nb::arg("bodies"), nb::arg("samples"), nb::arg("from_mesh"))
        .def("sheet_info",
             [](Document& d, const std::string& body) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 const auto it = r->finalState ? r->finalState->sheets.find(body) : decltype(r->finalState->sheets.end()){};
                 if (!r->finalState || it == r->finalState->sheets.end())
                     return std::string("null");
                 const cc::doc::SheetInfo& s = it->second;
                 Json bends = Json::array();
                 for (const auto& b : s.bends)
                     bends.push_back({{"a", Json::array({b.a.X(), b.a.Y(), b.a.Z()})}, {"b", Json::array({b.b.X(), b.b.Y(), b.b.Z()})},
                                      {"angle", b.angle * 180.0 / 3.14159265358979323846}, {"radius", b.radius}});
                 return Json{{"thickness", s.thickness}, {"radius", s.radius}, {"k", s.k}, {"flat", s.flat}, {"pattern", s.isPattern}, {"bends", std::move(bends)}}.dump();
             },
             nb::arg("body"))
        .def("export_flat",
             [](Document& d, const std::string& path, const std::string& body) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 const cc::doc::Body* b = r->finalState ? r->finalState->body(body) : nullptr;
                 const auto it = r->finalState ? r->finalState->sheets.find(body) : decltype(r->finalState->sheets.end()){};
                 if (!b || !r->finalState || it == r->finalState->sheets.end() || !(it->second.flat || it->second.isPattern))
                     throw std::runtime_error("that body isn't flat: Create Flat Pattern or Unfold it first");
                 cc::doc::writeFlatDxf(path, b->shape, it->second.bends, it->second.k);
             },
             nb::arg("path"), nb::arg("body"))
        .def("sheet_check",
             [](Document& d, const std::string& body, const std::string& limits) {
                 cc::py::NoGil unlocked;
                 const cc::doc::RegenResultPtr r = d.result(true);
                 const cc::doc::Body* b = r->finalState ? r->finalState->body(body) : nullptr;
                 if (!b)
                     throw std::runtime_error("no body '" + body + "'");
                 const auto it = r->finalState->sheets.find(body);
                 cc::doc::SheetInfo info;
                 if (it != r->finalState->sheets.end()) {
                     info = it->second;
                 } else {
                     info.thickness = 0;   // measured
                     info.radius = r->finalState->sheetRule.radius;
                     info.k = r->finalState->sheetRule.k;
                 }
                 try {
                     return cc::doc::checkSheet(b->shape, info, Json::parse(limits)).dump();
                 } catch (const cc::doc::FeatureError& e) {
                     throw std::runtime_error(e.what());
                 }
             },
             nb::arg("body"), nb::arg("limits"))
        .def("mesh_info",
             [](Document& d, const std::string& body) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 const cc::doc::Body* b = r->finalState ? r->finalState->body(body) : nullptr;
                 if (!b)
                     throw std::runtime_error("no body '" + body + "'");
                 const cc::kernel::MeshReport m = cc::kernel::inspectMesh(cc::kernel::meshOf(b->shape));
                 return Json{{"points", m.points}, {"triangles", m.triangles}, {"boundary_edges", m.boundaryEdges}, {"non_manifold_edges", m.nonManifoldEdges},
                             {"components", m.components}, {"holes", m.holes}, {"closed", m.closed}, {"consistent", m.consistent},
                             {"area", m.area}, {"volume", m.volume}, {"is_mesh", cc::kernel::isMeshShape(b->shape)}}.dump();
             },
             nb::arg("body"))
        .def("joint_origins",
             [](Document& d) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 Json out = Json::array();
                 for (const auto& f : r->definition->features) {
                     if (f->type != "joint_origin" || !r->finalState)
                         continue;
                     Json j = {{"id", f->id}, {"name", f->name}};
                     const auto it = r->finalState->jointOrigins.find(f->id);
                     if (it != r->finalState->jointOrigins.end()) {
                         const gp_Pnt p = it->second.Location();
                         const gp_Dir z = it->second.Direction();
                         j["position"] = Json::array({p.X(), p.Y(), p.Z()});
                         j["z"] = Json::array({z.X(), z.Y(), z.Z()});
                         const gp_Dir x = it->second.XDirection();
                         j["x"] = Json::array({x.X(), x.Y(), x.Z()});
                         if (const auto w = cc::doc::jointOriginWorld(*r, f->id))
                             j["world"] = Json::array({w->p.x(), w->p.y(), w->p.z()});
                     }
                     out.push_back(std::move(j));
                 }
                 return out.dump();
             })
        .def("selection_set_items",
             [](Document& d, const std::string& name) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 for (const auto& s : r->definition->selectionSets)
                     if (s.name == name) {
                         Json out = Json::array();
                         for (const Json& item : s.items) {
                             if (item.is_string()) {
                                 std::string body, path;
                                 cc::doc::splitObjectId(item.get<std::string>(), body, path);
                                 Json one{{"kind", "body"}, {"body", body}};
                                 if (!path.empty())
                                     one["occurrence"] = path;
                                 out.push_back(std::move(one));
                                 continue;
                             }
                             const cc::doc::Resolved at = cc::doc::resolveReference(*r->finalState, item);
                             const auto mesh = r->meshFor(at.body);
                             for (int topo : at.topo) {
                                 Json one{{"body", at.body}, {"topo", topo}};
                                 if (item.contains("occurrence"))
                                     one["occurrence"] = item["occurrence"];
                                 int index = at.kind == cc::doc::RefKind::Vertex ? topo : -1;
                                 if (mesh) {
                                     if (at.kind == cc::doc::RefKind::Face) {
                                         for (size_t i = 0; i < mesh->faces.size(); ++i)
                                             if (int(mesh->faces[i].topoIndex) == topo)
                                                 index = int(i);
                                     } else if (at.kind == cc::doc::RefKind::Edge) {
                                         for (size_t i = 0; i < mesh->edges.size(); ++i)
                                             if (int(mesh->edges[i].topoIndex) == topo)
                                                 index = int(i);
                                     }
                                 }
                                 one["kind"] = at.kind == cc::doc::RefKind::Face ? "face" : at.kind == cc::doc::RefKind::Edge ? "edge" : "vertex";
                                 one["index"] = index;
                                 out.push_back(std::move(one));
                             }
                         }
                         return out.dump();
                     }
                 throw std::runtime_error("no selection set '" + name + "'");
             },
             nb::arg("name"))
        .def("materials",
             [](Document& d) {
                 Json out = Json::array();
                 const auto def = d.definition();
                 for (const cc::doc::Material& m : def->customMaterials)
                     out.push_back({{"name", m.name}, {"density", m.density}, {"color", m.color}, {"surface", m.surface}, {"own", true}});
                 for (const cc::doc::Material& m : cc::doc::materialLibrary())
                     out.push_back({{"name", m.name}, {"density", m.density}, {"color", m.color}, {"surface", m.surface}, {"own", false}});
                 return out.dump();
             })
        .def("export_skin", [](Document& d, const std::string& body, const std::string& path, int resolution) {
            cc::doc::RegenResultPtr r;
            { cc::py::NoGil unlocked; r = d.result(true); }
            return offMain("Export skin", [&] { return cc::doc::exportSkin(*r, body, path, resolution).dump(); });
        }, nb::arg("body"), nb::arg("path"), nb::arg("resolution") = 2048)
        .def("mass_properties",
             [](Document& d, const std::string& bodies, double fallback) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 const std::vector<std::string> which = Json::parse(bodies).get<std::vector<std::string>>();
                 return offMain("mass properties", [&] { return cc::doc::massProperties(*r, which, fallback).dump(); });
             },
             nb::arg("bodies") = "[]", nb::arg("fallback") = 1.0)
        .def("freeze_bodies",
             [](Document& d, const std::string& ids, const std::string& name) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 return cc::doc::freezeBodies(d, *r, Json::parse(ids).get<std::vector<std::string>>(), name).dump();
             },
             nb::arg("ids"), nb::arg("name") = "")
        .def("sketch_import",
             [](Document& d, const std::string& feature, const std::string& path, double scale, double x, double y, const std::string& layers) {
                 // layers: {"only": [...], "skip": [...], "construction": [...]} (DXF layer names, any case)
                 const Json l = Json::parse(layers.empty() ? "{}" : layers);
                 const auto names = [&](const char* k) { return l.value(k, std::vector<std::string>{}); };
                 const auto curves = cc::doc::filterLayers(cc::doc::readDrawing(path), names("only"), names("skip"), names("construction"));
                 const Json add = cc::doc::drawingAdd(curves, scale, {x, y});
                 return d.apply("sketch.edit", {{"feature", feature}, {"add", add}}).dump();
             },
             nb::arg("feature"), nb::arg("path"), nb::arg("scale") = 1.0, nb::arg("x") = 0.0, nb::arg("y") = 0.0, nb::arg("layers") = "{}")
        .def("sketch_export",
             [](Document& d, const std::string& feature, const std::string& path) {
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 const auto it = r->finalState->sketches.find(feature);
                 if (it == r->finalState->sketches.end() || !it->second)
                     throw std::runtime_error("that sketch isn't built");
                 cc::doc::writeDrawing(path, *it->second);
             },
             nb::arg("feature"), nb::arg("path"))
        .def("export_file",
             [](Document& d, const std::string& path, const std::string& spec) {
                 const Json j = spec.empty() ? Json::object() : Json::parse(spec);
                 cc::doc::RegenResultPtr r;
                 {
                     cc::py::NoGil unlocked;
                     r = d.result(true);
                 }
                 cc::kernel::ExportOptions o;
                 o.linearDeflection = j.value("deflection", 0.0);
                 o.angularDeflection = j.value("angle", 0.35);
                 o.scale = j.value("scale", 1.0);
                 o.binary = j.value("binary", true);
                 std::vector<std::string> only;
                 if (j.contains("bodies"))
                     only = j["bodies"].get<std::vector<std::string>>();
                 if (j.value("assembly", false)) {   // (a STEP of the component tree: a product per component)
                     offMain("export", [&] { cc::kernel::writeStepAssembly(path, cc::doc::stepAssemblyOf(*r)); });
                     return;
                 }
                 offMain("export", [&] { cc::kernel::exportFile(path, cc::doc::exportBodies(*r, only), o); });
             },
             nb::arg("path"), nb::arg("spec") = "")
        // Results meshed as they're built (a window's design always is; a headless one meshes what's asked for, when asked).
        .def("set_tessellate", [](Document& d, bool on) { d.setTessellate(on); }, nb::arg("on"))
        // tessellate: meshed as it's built from the start (a design about to be shown: one rebuild, not one then another to mesh)
        .def_static("open", [](const std::string& path, bool tessellate) {
            auto doc = std::shared_ptr<Document>(Document::open(path, tessellate));
            cc::doc::reserveAgentDocument(*doc);
            return doc;
        },
                    nb::arg("path"), nb::arg("tessellate") = false)
        .def_prop_ro("path", [](const Document& d) { return d.path().string(); });

    // Nearest points on a triangle mesh (points: float64 x, y, z; tris: int32 triples): (nearest float64, triangle int32, signed
    // distance float64), positive outside. For py/cleancad/scan_review.py.
    m.def("closest_points", [](nb::bytes points, nb::bytes tris, nb::bytes query) {
        cc::kernel::TriMesh to;
        to.points.resize(points.size() / sizeof(double) / 3);
        std::memcpy(to.points.data(), points.c_str(), to.points.size() * sizeof(to.points[0]));
        to.tris.resize(tris.size() / sizeof(int) / 3);
        std::memcpy(to.tris.data(), tris.c_str(), to.tris.size() * sizeof(to.tris[0]));
        for (const auto& t : to.tris)
            for (int v : t)
                if (v < 0 || size_t(v) >= to.points.size())
                    throw std::runtime_error("closest_points: a triangle's corner isn't one of the points");
        std::vector<std::array<double, 3>> q(query.size() / sizeof(double) / 3);
        std::memcpy(q.data(), query.c_str(), q.size() * sizeof(q[0]));
        cc::kernel::ClosestPoints out;
        {
            cc::py::NoGil unlocked;
            out = cc::kernel::closestPoints(to, q);
        }
        return nb::make_tuple(nb::bytes(reinterpret_cast<const char*>(out.points.data()), out.points.size() * sizeof(double)),
                              nb::bytes(reinterpret_cast<const char*>(out.tris.data()), out.tris.size() * sizeof(int)),
                              nb::bytes(reinterpret_cast<const char*>(out.distances.data()), out.distances.size() * sizeof(double)));
    }, nb::arg("points"), nb::arg("tris"), nb::arg("query"));
    m.def("drawing_layers", [](const std::string& path) {
        // {layer: curves on it}, in the order first met
        Json out = Json::array();
        const auto curves = cc::doc::readDrawing(path);
        for (const std::string& l : cc::doc::drawingLayers(curves))
            out.push_back({l, std::count_if(curves.begin(), curves.end(), [&](const auto& c) { return c.layer == l; })});
        return out.dump();
    });
    m.def("import_extensions", [] { return cc::kernel::importExtensions(); });
    m.def("export_extensions", [] { return cc::kernel::exportExtensions(); });
    m.def("guard_enabled", [](int on) {
        if (on >= 0)
            cc::kernel::setGuardEnabled(on != 0);
        return cc::kernel::guardEnabled();
    }, nb::arg("on") = -1);
    m.def("guard_stats", [] {
        const auto s = cc::kernel::guardStats();
        return Json{{"served", s.served}, {"started", s.started}, {"crashed", s.crashed},
                    {"executable", cc::kernel::guardExecutable()}}.dump();
    });
    // Sketch projections worked out and found ready in the cache (for tests): {"misses", "hits"}.
    m.def("projection_stats", [] { return cc::doc::projectionStats().dump(); });
    // The standard parts library (d.standard_part_sizes, the Insert Standard Part dialog's lists).
    m.def("standard_part_catalog", [] { return cc::doc::standardPartCatalog().dump(); });
    m.def("sheet_check_rules", [] {   // (d.sheet_check's rules as the window's Sheet Metal Check has them)
        Json out = Json::object();
        for (const auto& r : cc::doc::sheetCheckRules())
            out[r.name] = Json::array({r.fallback, r.what});
        return out.dump();
    });
    m.def("clear_interference_cache", [] { cc::doc::clearInterferenceCache(); });   // (tests, timing: every pair worked out again)
    m.def("progress_tasks", [] {
        Json out = Json::array();
        for (const cc::doc::ProgressState& t : cc::doc::ProgressTask::snapshot())
            out.push_back({{"id", t.id}, {"label", t.label}, {"step", t.detail}, {"kind", t.kind}, {"done", t.done}, {"total", t.total},
                           {"seconds", t.seconds}, {"step_seconds", t.stepSeconds}, {"slowest", t.slowest},
                           {"slowest_seconds", t.slowestSeconds}, {"stoppable", t.stoppable}, {"stopping", t.stopping}});
        return out.dump();
    });
    m.def("progress_stop", [](uint64_t id) { return cc::doc::ProgressTask::requestStop(id); });
    // Every feature built by any regeneration in this process (tests: what an op, an insert or a move builds).
    m.def("features_built_ever", [] { return cc::doc::featuresBuiltEver(); });
    m.def("meshes_made_ever", [] { return cc::doc::meshesMadeEver(); });
    // Files an Update is writing in the background (Document::saveInBackground): how many, and waiting for them all.
    m.def("pending_writes", [] { return cc::doc::pendingWrites(); });
    m.def("wait_for_writes", [] { NoGil unlocked; cc::doc::waitForPendingWrites(); });

    // ---- The running app (embedded only)
    m.def("agent_begin", &cc::doc::beginAgentEntry);
    m.def("agent_end", &cc::doc::endAgentEntry);
    m.def("agent_disconnect", [](const std::string& id) { NoGil unlocked; cc::doc::disconnectAgent(id); });
    m.def("agent_session", [] { return cc::doc::agentSession().dump(); });
    m.def("agent_name", &cc::doc::nameAgent);
    m.def("agent_reserve", [](std::shared_ptr<Document> doc) {
        if (cc::doc::currentAgent().empty()) throw cc::doc::OpError("this code is not running in an agent REPL session");
        if (doc) doc->requireWritable();
        if (doc) cc::doc::accessDocument(*doc);
    });
    m.def("agent_release", [](std::shared_ptr<Document> doc) {
        cc::doc::releaseAgentDocuments({}, doc.get());
    }, nb::arg("document").none());
    m.def("app_available", [] { return bool(cc::py::appHooks().activeDocument); });
    m.def("app_document", [] {
        requireApp("document");
        return cc::py::appHooks().activeDocument();
    });
    m.def("app_inspect", [](const std::string& name) {
        requireApp("inspect");
        auto doc = cc::py::appHooks().inspectDocument(name);
        if (!doc) throw cc::doc::OpError("No open design to inspect");
        NoGil unlocked;
        return doc->snapshot();
    }, nb::arg("name") = "");
    m.def("app_document_context", [](std::shared_ptr<Document> doc, bool bind, bool reserve) {
        requireApp("document_context");
        if (bind && doc) doc->requireWritable();
        if (reserve && doc)
            cc::doc::accessDocument(*doc);
        return cc::py::appHooks().documentContext(std::move(doc), bind);
    }, nb::arg("document").none(), nb::arg("bind"), nb::arg("reserve") = false);
    m.def("app_show", [](std::shared_ptr<Document> doc) {
        requireApp("show");
        if (doc) doc->requireWritable();
        cc::py::appHooks().showDocument(std::move(doc));
    });
    m.def("app_screenshot",
          [](const std::string& path, int width, int height) {
              requireApp("screenshot");
              return cc::py::appHooks().screenshot(path, width, height);
          },
          nb::arg("path"), nb::arg("width") = 0, nb::arg("height") = 0);
    m.def("app_screenshots", [](const std::string& spec) {
        requireApp("screenshots");
        if (!cc::py::appHooks().screenshots)
            throw std::runtime_error("screenshots: not in this app");
        return cc::py::appHooks().screenshots(spec);
    });
    m.def("app_view",[](const std::string& name, double zoom) {
        requireApp("view");
        if (!cc::py::appHooks().view(name, zoom))
            throw std::runtime_error("unknown view '" + name + "' (home, iso, top, bottom, front, back, left, right)");
    }, nb::arg("name") = "home", nb::arg("zoom") = 1.0);
    m.def("app_wait", [](int ms) {
        requireApp("wait");
        if (!cc::doc::onMainThread()) {
            // A script's: the window runs on by itself meanwhile, then everything it was given till now is done.
            {
                NoGil unlocked;
                std::this_thread::sleep_for(std::chrono::milliseconds(std::max(0, ms)));
            }
            cc::doc::runOnMain([] {}, "cc.app wait");
            return;
        }
        cc::py::appHooks().wait(ms);   // (on the main thread: its event loop, that long)
    });
    m.def("app_fit", [] {
        requireApp("fit");
        cc::py::appHooks().fit();
    });
    m.def("app_reset_graphics", [] {
        requireApp("reset_graphics");
        return cc::py::appHooks().resetGraphics();
    });
    m.def("app_selection", [] {
        requireApp("selection");
        return cc::py::appHooks().selection();
    });
    m.def("app_select", [](const std::string& items) {
        requireApp("select");
        cc::py::appHooks().select(items);
    });
    m.def("app_pick", [](double x, double y) {
        requireApp("pick");
        return cc::py::appHooks().pick(x, y);
    });
    m.def("app_pick_list", [](double x, double y, const std::string& mode) {
        requireApp("pick_list");
        if (!cc::py::appHooks().pickList)
            throw std::runtime_error("cleancad.app: no pick list in this build");
        return cc::py::appHooks().pickList(x, y, mode);
    }, nb::arg("x"), nb::arg("y"), nb::arg("mode") = "all");
    m.def("app_hover", [] {
        requireApp("hover");
        if (!cc::py::appHooks().hover)
            throw std::runtime_error("cleancad.app: no hover in this build");
        return cc::py::appHooks().hover();
    });
    m.def("app_edit_sketch", [](const std::string& sketch) {
        requireApp("edit_sketch");
        cc::py::appHooks().editSketch(sketch);
    });
    m.def("app_sketch_tool", [](const std::string& tool) {
        requireApp("sketch_tool");
        cc::py::appHooks().sketchTool(tool);
    });
    m.def("app_mouse", [](const std::string& action, double x, double y, const std::string& button,
                          const std::string& modifiers) {
        requireApp("mouse");
        cc::py::appHooks().mouse(action, x, y, button, modifiers);
    });
    m.def("app_widget_input", [](const std::string& widget, const std::string& action, double x, double y,
                                 const std::string& button, const std::string& modifiers) {
        requireApp("widget input");
        if (!cc::py::appHooks().widgetInput)
            throw std::runtime_error("cleancad.app: no widget input in this build");
        cc::py::appHooks().widgetInput(widget, action, x, y, button, modifiers);
    });
    m.def("app_post_input", [](const std::string& events) {
        requireApp("post_input");
        return cc::py::appHooks().postInput(events);
    });
    m.def("app_key", [](const std::string& key) {
        requireApp("key");
        cc::py::appHooks().key(key);
    });
    m.def("app_project", [](double x, double y, double z) {
        requireApp("project");
        return cc::py::appHooks().project(x, y, z);
    });
    m.def("feature_types", [] { return cc::doc::featureTypeNames(); });
    m.def("app_annotations", [](const std::string& uuid, const std::string& items) {
        requireApp("annotations");
        cc::py::appHooks().annotations(uuid, items);
    });
    m.def("app_next_menu", [](const std::string& answer) {
        requireApp("next_menu");
        cc::py::appHooks().nextMenu(answer);
    });
    m.def("app_menus", [] {
        requireApp("menus");
        return cc::py::appHooks().menus();
    });
    m.def("app_triggered", [] {
        requireApp("triggered");
        return cc::py::appHooks().triggered();
    });
    m.def("app_ui_state", [] {
        requireApp("ui_state");
        return cc::py::appHooks().uiState();
    });
    m.def("app_agent_markup", [](const std::string& request) {
        requireApp("markups");
        return cc::py::appHooks().agentMarkup(request);
    });
    m.def("app_modals", [] {
        requireApp("modals");
        return cc::py::appHooks().modals();
    });
    m.def("app_command_specs", [] {
        requireApp("command_specs");
        return cc::py::appHooks().commandSpecs();
    });
    m.def("app_save_view", [](const std::string& name) {
        requireApp("save_view");
        cc::py::appHooks().saveView(name);
    });
    m.def("app_projection", [](const std::string& to) {
        requireApp("projection");
        return cc::py::appHooks().projection(to);
    });
    m.def("app_view_size", [] {
        requireApp("view_size");
        return cc::py::appHooks().viewSize();
    });
    m.def("app_dimension_label", [](const std::string& id) {
        requireApp("dimension_label");
        return cc::py::appHooks().dimensionLabel(id);
    });
    m.def("app_quit", [] {   // callable from any thread
        if (!cc::py::appHooks().quit)
            throw std::runtime_error("cleancad.app.quit: no CleanCAD window (running headless)");
        cc::py::appHooks().quit();
    });
    m.def("project_list", [](const std::string& folder) { return cc::doc::listProject(folder).dump(); });
    m.def("project_rename", [](const std::string& folder, const std::string& name, const std::string& to) {
        nlohmann::json changed = nlohmann::json::array();
        for (const auto& p : cc::doc::renameInProject(folder, name, to))
            changed.push_back(p.generic_string());
        return changed.dump();
    });
    m.def("project_delete", [](const std::string& folder, const std::string& name) { cc::doc::deleteFromProject(folder, name); });
    m.def("project_promote", [](const std::string& folder, const std::string& name, int version) { return cc::doc::promoteVersion(folder, name, version); });
    m.def("app_documents", [] {
        requireApp("documents");
        return cc::py::appHooks().documents();
    });
    m.def("app_open_design_metadata", [] {
        requireApp("open design metadata");
        return cc::doc::openDesignMetadata(cc::py::appHooks().documents()).dump();
    });
    m.def("app_close_document", [](std::shared_ptr<Document> doc, const std::string& answer) {
        requireApp("close");
        if (doc && doc->inTransaction()) throw cc::doc::OpError("finish the transaction/batch before closing this document");
        const bool closed = cc::py::appHooks().closeDocument(doc, answer);
        if (closed && !cc::doc::currentAgent().empty()) cc::doc::releaseAgentDocuments({}, doc.get());
        return closed;
    });
    m.def("app_next_answer", [](const std::string& answer) {
        requireApp("next_answer");
        cc::py::appHooks().nextAnswer(answer);
    });
    m.def("project_file", [](const std::string& folder, const std::string& name) { return cc::doc::projectFile(folder, name).generic_string(); });
    m.def("project_version_path", [](const std::string& file, int version) { return cc::doc::projectVersionPath(file, version).generic_string(); });
    m.def("describe_design", [](const std::string& path) { return cc::doc::describeDesign(path).dump(); });
    m.def("assemblies_using", [](const std::string& part, const std::string& folder) { return cc::doc::assembliesUsing(part, folder).dump(); },
          nb::arg("part"), nb::arg("folder"));
    m.def("app_notifications", [] {
        requireApp("notifications");
        return cc::py::appHooks().notifications();
    });
    m.def("app_next_folder", [](const std::string& folder) {
        requireApp("next_folder");
        cc::py::appHooks().nextFolder(folder);
    });
    m.def("app_image_pixel", [](const std::string& path, double x, double y) {
        requireApp("image_pixel");
        return cc::py::appHooks().imagePixel(path, x, y);
    });
    m.def("app_add_command", [](const std::string& id, const std::string& label, const std::string& icon, const std::string& key, const std::string& group) {
        requireApp("add_command");
        cc::py::appHooks().addCommand(id, label, icon, key, group);
    });
    m.def("app_remove_command", [](const std::string& id) {
        requireApp("remove_command");
        cc::py::appHooks().removeCommand(id);
    });
    m.def("app_addin_form", [](const std::string& spec) {
        requireApp("addin_form");
        cc::py::appHooks().addinForm(spec);
    });
    m.def("app_load_plugin", [](const std::string& path) {
        requireApp("load_plugin");
        cc::py::appHooks().loadPlugin(path);
    });
    m.def("app_plugin_loaded", [](const std::string& path) {
        requireApp("plugin_loaded");
        return cc::py::appHooks().pluginLoaded(path);
    });
    m.def("app_data_dir", [] {
        requireApp("data_dir");
        return cc::py::appHooks().dataDir();
    });
    m.def("app_autostart_addins", [] {
        requireApp("autostart_addins");
        return cc::py::appHooks().autostartAddins();
    });
    m.def("app_pending_commands", [] {
        requireApp("pending_commands");
        return cc::py::appHooks().pendingCommands();
    });
    m.def("app_theme", [](const std::string& name) {
        requireApp("theme");
        return cc::py::appHooks().theme(name);
    });
    m.def("app_next_file", [](const std::string& path) {
        requireApp("next_file");
        cc::py::appHooks().nextFile(path);
    });
    m.def("app_preferences", [](const std::string& tab) {
        requireApp("preferences");
        cc::py::appHooks().preferences(tab);
    });
    m.def("app_command", [](const std::string& id) {
        requireApp("command");
        return cc::py::appHooks().command(id);
    });
    m.def("app_visibility", [](const std::string& key, int show) {
        requireApp("visibility");
        return cc::py::appHooks().visibility(key, show);
    });
    m.def("app_play", [](const std::string& spec) {
        requireApp("play");
        try {
            cc::py::appHooks().play(spec);
        } catch (const cc::doc::FeatureError& e) {
            throw cc::doc::OpError(e.what());
        }
    });
    m.def("app_play_stats", [] {
        requireApp("play");
        return cc::py::appHooks().playStats();
    });
    m.def("app_play_stop", [] {
        requireApp("play");
        cc::py::appHooks().playStop();
    });
    m.def("app_activity", [](const std::string& event) {
        requireApp("activity");
        cc::py::appHooks().activity(event);
    });
    m.def("app_activity_answer", [](int id) {
        requireApp("activity");
        return cc::py::appHooks().activityAnswer(id);
    });
    m.def("app_activity_picks", [](bool clear) {
        requireApp("activity");
        return cc::py::appHooks().activityPicks(clear);
    });
    m.def("app_status", [](const std::string& msg) {
        requireApp("status");
        cc::py::appHooks().status(msg);
    });
}

namespace cc::py {

void registerBuiltinModule()
{
    PyImport_AppendInittab("_cleancad", &PyInit__cleancad);
}

} // namespace cc::py

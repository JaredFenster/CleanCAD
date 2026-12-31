#include "cc/doc/Document.h"
#include "cc/doc/Appearance.h"
#include "cc/doc/Dependencies.h"
#include "cc/doc/StateFile.h"
#include "cc/doc/Project.h"
#include "cc/doc/Sheet.h"
#include "cc/kernel/Exchange.h"

#include "features/Common.h"
#include "features/SketchData.h"

#include "cc/doc/Naming.h"
#include "cc/doc/Section.h"
#include "cc/doc/Progress.h"
#include "cc/doc/DesignChecks.h"
#include "cc/doc/SketchTools.h"

#include "cc/sketch/Solver.h"

#include <miniz.h>
#include <thread>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace cc::doc {

namespace fs = std::filesystem;

namespace {

constexpr size_t kMaxUndo = 500;

// A name already used, saying which feature holds it: "a feature named 'Web' already exists: the plane 'Web' (...)".
std::string nameTaken(const FeatureDef& other)
{
    if (other.type == "sketch")
        return "a sketch named '" + other.name + "' already exists (names are unique among sketches; a feature may share one)";
    std::string kind = other.type;
    std::replace(kind.begin(), kind.end(), '_', ' ');
    return "a feature named '" + other.name + "' already exists: the " + kind + " '" + other.name +
           "' (names are unique among features; a sketch may share one)";
}

std::string exprText(const Json& v, const char* what)
{
    if (v.is_string())
        return v.get<std::string>();
    if (v.is_number()) {
        std::ostringstream s;
        s.precision(15);
        s << v.get<double>();
        return s.str();
    }
    throw OpError(std::string(what) + " must be an expression (text or number)");
}

std::string argString(const Json& args, const char* key)
{
    auto it = args.find(key);
    if (it == args.end() || !it->is_string())
        throw OpError(std::string("missing '") + key + "' (text)");
    return it->get<std::string>();
}

size_t featureIndex(const Definition& d, const Json& args, const char* key = "feature")
{
    const std::string ref = argString(args, key);
    auto i = d.indexOf(ref);
    if (!i)
        throw OpError("no feature '" + ref + "'");
    return *i;
}

// Rewrites every expression in the definition (parameters and feature fields) that refers to
// `from` so it refers to `to` (a new name, or a literal value).
void rewriteReferences(Definition& d, const std::string& from, const std::string& to)
{
    std::vector<std::pair<std::string, std::string>> paramEdits;
    for (const Parameter& p : d.params.all()) {
        try {
            const Expression e = Expression::parse(p.expression);
            if (e.names().count(from))
                paramEdits.emplace_back(p.name, e.renamed(from, to));
        } catch (const ExprError&) {
        }
    }
    for (auto& [name, expr] : paramEdits)
        d.params.setExpression(name, expr);

    for (FeaturePtr& f : d.features) {
        const FeatureType* t = findFeatureType(f->type);
        if (!t || !t->expressions)
            continue;
        Json data = f->data;
        bool changed = false;
        t->expressions(data, [&](Json& field, UnitKind) {
            if (!field.is_string())
                return;
            try {
                const Expression e = Expression::parse(field.get<std::string>());
                if (from == "t" && f->type == "curve" && f->data.value("kind", "") == "equation") return;
                if (e.names().count(from)) {
                    field = e.renamed(from, to);
                    changed = true;
                }
            } catch (const ExprError&) {
            }
        });
        if (changed) {
            auto nf = std::make_shared<FeatureDef>(*f);
            nf->data = std::move(data);
            f = nf;
        }
    }
}

// Checks a feature's expressions parse and only name existing parameters.
void checkExpressions(const Definition& d, const FeatureDef& f)
{
    forEachExpression(f, [&](const std::string& text, UnitKind) {
        Expression e;
        try {
            e = Expression::parse(text);
        } catch (const ExprError& err) {
            throw OpError(f.name + ": '" + text + "': " + err.what());
        }
        for (const auto& n : e.names())
            if (!d.params.contains(n))
                throw OpError(f.name + ": unknown parameter '" + n + "' in '" + text + "'");
    });
}

void nameStoredBodies(Definition& d, const FeatureDef& f)
{
    if (!f.data.is_object() || !f.data.contains("bodies") || !f.data["bodies"].is_array())
        return;
    int k = 0;
    for (const Json& b : f.data["bodies"]) {
        const std::string body = f.id + ".b" + std::to_string(k++);   // (as the stored-body builder numbers them)
        if (!b.is_object())
            continue;
        if (b.contains("name") && b["name"].is_string() && !b["name"].get<std::string>().empty())
            d.bodyNames[body] = b["name"].get<std::string>();
        if (b.contains("color") && b["color"].is_string()) {
            const std::string color = b["color"].get<std::string>();
            const bool hex = color.size() == 7 && color[0] == '#' &&
                             std::all_of(color.begin() + 1, color.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
            if (hex)
                d.bodyAppearance[body] = Appearance{color, {}, b.value("surface", Json::object())};
        }
    }
}

// References must exist and come earlier in the timeline.
void checkReferences(const Definition& d, size_t index)
{
    const FeatureDef& f = *d.features[index];
    const FeatureType* t = findFeatureType(f.type);
    if (!t || !t->references)
        return;
    for (const std::string& ref : t->references(f.data)) {
        auto j = d.indexOf(ref);
        if (!j)
            throw OpError(f.name + " refers to '" + ref + "', which doesn't exist");
        if (*j >= index)
            throw OpError(f.name + " uses " + d.features[*j]->name + ", which would come after it");
    }
}

// Turns dimension fields given as expressions into model parameters (d1, d2, ...). For an
// edit, a field that already has its own parameter keeps it and gets the new expression.
void bindDimensions(Definition& d, FeatureDef& f, const Json* previous)
{
    const FeatureType* t = findFeatureType(f.type);
    for (const DimensionField& dim : t->dimensions) {
        auto it = f.data.find(dim.key);
        const std::string oldParam = (previous && previous->contains(dim.key) && (*previous)[dim.key].is_string())
            ? (*previous)[dim.key].get<std::string>() : std::string();
        const Parameter* owned = oldParam.empty() ? nullptr : d.params.find(oldParam);
        if (owned && owned->owner != f.id)
            owned = nullptr;
        if (it == f.data.end() || it->is_null()) {
            if (it != f.data.end())
                f.data.erase(it);
            if (owned && d.params.usersOf(oldParam).empty())
                d.params.remove(oldParam);
            continue;
        }
        const std::string expr = exprText(*it, dim.key.c_str());
        if (owned) {
            if (expr != oldParam)
                d.params.setExpression(oldParam, expr);
            *it = oldParam;
        } else {
            Parameter p;
            p.name = d.params.allocateModelName();
            p.expression = expr;
            p.unit = dim.unit;
            p.user = false;
            p.owner = f.id;
            p.comment = f.name;
            d.params.add(p);
            *it = p.name;
        }
    }

    // Slots (a sketch's dimensions): the same, keyed by slot. A slot that went away frees its
    // parameter unless something else uses it.
    if (!t->dimensionSlots)
        return;
    std::map<std::string, std::string> before;   // slot -> the parameter it had
    if (previous) {
        Json prev = *previous;
        t->dimensionSlots(prev, [&](const std::string& slot, Json& field, UnitKind) {
            if (field.is_string())
                before[slot] = field.get<std::string>();
        });
    }
    std::set<std::string> kept;
    t->dimensionSlots(f.data, [&](const std::string& slot, Json& field, UnitKind unit) {
        auto old = before.find(slot);
        const Parameter* owned = old == before.end() ? nullptr : d.params.find(old->second);
        if (owned && owned->owner != f.id)
            owned = nullptr;
        const std::string expr = exprText(field, slot.c_str());
        if (owned) {
            if (expr != owned->name)
                d.params.setExpression(owned->name, expr);
            field = owned->name;
            kept.insert(owned->name);
            return;
        }
        Parameter p;
        p.name = d.params.allocateModelName();
        p.expression = expr;
        p.unit = unit;
        p.user = false;
        p.owner = f.id;
        p.comment = f.name;
        d.params.add(p);
        field = p.name;
        kept.insert(p.name);
    });
    for (const auto& [slot, name] : before) {
        (void)slot;
        const Parameter* p = d.params.find(name);
        if (p && !p->user && p->owner == f.id && !kept.count(name) && d.params.usersOf(name).empty())
            d.params.remove(name);
    }
}

} // namespace

// ---- The live assembly -----------------------------------------------------------------

LiveAssembly* Document::assembly()
{
    if (elsewhere()) {
        result(true);   // (the rebuild waited for here, not there)
        return onMain([&] { return assembly(); }, "assembly");   // (what it points to is the main thread's to use)
    }
    RegenResultPtr r = result(true);
    // A result of the same definition, marker aside, would do; a new one is cheap anyway.
    if (!r || !r->assembly) {
        m_live.reset();
        return nullptr;
    }
    // (Kept across a view-only op: the newer result's assembly taken on, the moves not captured over it.)
    if (m_live && m_liveGeneration == r->generation && &m_live->assembly() != r->assembly.get() && !m_live->rebase(r->assembly))
        m_live.reset();
    if (!m_live || m_liveGeneration != r->generation) {
        m_live = std::make_unique<LiveAssembly>(r->assembly);
        m_live->setListener(m_liveListener);
        if (r->definition->contactEnabled)
            m_live->enableContact(*r, r->definition->contactOccurrences);
        m_liveGeneration = r->generation;
        m_liveCarried = false;
    }
    return m_live.get();
}

const LiveAssembly* Document::liveFor(const Assembly* a) const
{
    if (!m_live || !a)
        return nullptr;
    if (&m_live->assembly() == a)
        return m_live.get();
    // Carried across a view-only op: the result it was carried to (this generation's) takes it on.
    if (m_liveCarried && m_liveGeneration == m_generation)
        if (const RegenResultPtr r = m_regen->latest(); r && r->generation == m_liveGeneration && r->assembly.get() == a)
            if (m_live->rebase(r->assembly))
                return m_live.get();
    return nullptr;
}

bool Document::viewOnlyOp(std::string_view op)
{
    // What says how the design looks or is named, or keeps a view of it: nothing placed or built changes, so moves not
    // captured stay pending across it (saving a view after a drive had put the parts back).
    static const std::set<std::string_view> ops = {
        "view.save",       "view.delete",      "appearance.set", "body.opacity",   "body.rename",     "selection_set.add",
        "selection_set.delete", "section.add", "section.edit",   "section.delete", "datum.extent",    "folder.create",
        "folder.rename",   "folder.delete",    "folder.move",    "doc.rename",     "param.comment",   "param.favorite",
        "feature.rename",  "timeline.group",   "timeline.group_set", "timeline.ungroup", "design.extra", "feature.disregard_warning",
        "drawing.add",     "drawing.set",      "drawing.rename", "drawing.delete", "pose.rename",     "pose.delete"};
    return ops.count(op) > 0;
}

void Document::setAssemblyListener(LiveAssembly::Listener l)
{
    m_liveListener = std::move(l);
    if (m_live)
        m_live->setListener(m_liveListener);
}

bool Document::commitAssembly(const std::string& label)
{
    requireWritable();
    if (elsewhere()) {
        result(true);
        return onMain([&] { return commitAssembly(label); }, "commit assembly");
    }
    LiveAssembly* live = assembly();
    if (!live)
        return false;
    Json args = live->pending();
    if (args.empty())
        return false;
    args["label"] = label;
    apply("assembly.pose", args);
    return true;
}

bool Document::positionPending() const
{
    if (elsewhere())
        return onMain([&] { return positionPending(); }, "position");
    // (The live assembly of this very generation: one of before has been settled, or is gone.)
    return m_live && m_liveGeneration == m_generation && !m_live->pending().empty();
}

std::vector<std::string> Document::positionMoved() const
{
    if (elsewhere())
        return onMain([&] { return positionMoved(); }, "position");
    std::vector<std::string> out;
    if (!positionPending())
        return out;
    const Json p = m_live->pending();
    if (auto it = p.find("poses"); it != p.end())
        for (auto e = it->begin(); e != it->end(); ++e)
            out.push_back(e.key());
    return out;
}

std::string Document::capturePosition()
{
    requireWritable();
    if (elsewhere())
        return onMain([&] { return capturePosition(); }, "capture position");
    if (!positionPending())
        return {};
    // Fusion's: a Position on the timeline (at the marker), holding where what moved stands and its joints' values.
    Json data = m_live->pending();
    Json args{{"type", "position"}, {"data", std::move(data)}, {"component", ""}, {"label", "Capture Position"}};
    // (Not settled first: it's what settles them.)
    const bool was = m_settling;
    m_settling = true;
    Json r;
    try {
        r = apply("feature.add", args);
    } catch (...) {
        m_settling = was;
        throw;
    }
    m_settling = was;
    return r.value("name", std::string("Position"));
}

bool Document::revertPosition()
{
    requireWritable();
    if (elsewhere())
        return onMain([&] { return revertPosition(); }, "revert position");
    if (!positionPending())
        return false;
    m_live->revert();
    return true;
}

void Document::settlePosition(const std::string& why)
{
    if (m_settling || m_replaying || !positionPending())
        return;
    m_settling = true;
    try {
        const std::string answer = m_positionPrompt ? m_positionPrompt(why) : std::string("revert");
        if (answer == "capture")
            capturePosition();
        else
            revertPosition();
    } catch (...) {
        m_settling = false;
        throw;
    }
    m_settling = false;
}

// ---- Construction ----------------------------------------------------------------------

Document::Document(std::string name, std::string kind)
    : m_regen(std::make_unique<Regenerator>())
{
    if (kind != "part" && kind != "assembly")
        throw OpError("'kind' must be part or assembly (got '" + kind + "')");
    auto d = std::make_shared<Definition>();
    d->uuid = newUuid();
    d->name = std::move(name);
    d->kind = std::move(kind);
    m_def = d;
    setResultCallback({});
    requestRegen();
}

std::unique_ptr<Document> Document::fork(std::string name) const
{
    requireWritable();
    const DefinitionPtr mine = definition();   // (any thread: a snapshot)
    auto out = std::make_unique<Document>(name.empty() ? mine->name : name);
    out->m_regen->shareCache(*m_regen);
    auto d = std::make_shared<Definition>(*mine);
    d->uuid = newUuid();
    if (!name.empty())
        d->name = std::move(name);
    out->setDefinition(std::move(d));
    ++out->m_generation;
    out->requestRegen();
    return out;
}

Document::Document(RegenResultPtr snapshot, std::filesystem::path sourcePath, uint64_t sourceGeneration)
    : m_def(snapshot->definition), m_snapshot(std::move(snapshot)), m_generation(m_snapshot->generation),
      m_path(std::move(sourcePath))
{
    // No regenerator, journal, cloned body shapes or mutable source state. Holding the completed result is sufficient
    // for queries even after the source is edited or closed. A fresh inspection explicitly gets a newer result.
    m_snapshotInfo = {{"source_uuid", m_def->uuid}, {"path", m_path.string()}, {"generation", m_snapshot->generation},
                      {"source_generation", sourceGeneration}, {"pending_rebuild", sourceGeneration != m_snapshot->generation},
                      {"positions", "captured"}};
}

std::shared_ptr<Document> Document::snapshot() const
{
    if (readOnly())
        return std::const_pointer_cast<Document>(shared_from_this());
    auto result = m_regen->latest();
    if (!result) {
        if (mainOwned() && onMainThread())
            throw OpError("This design has no completed model yet; inspect it after its first rebuild finishes");
        result = m_regen->waitFor(0); // First load only, on the script thread; never flush another agent's batch.
    }
    if (!result || !result->definition)
        throw OpError("This design has no completed model to inspect");
    return std::shared_ptr<Document>(new Document(std::move(result), path(), generation()));
}

void Document::requireWritable() const
{
    if (readOnly())
        throw OpError("This is a read-only inspection snapshot; open/reserve the original design to edit or save it");
}

Document::~Document()
{
    if (m_journal)
        std::fclose(m_journal);
    // No detached writer may outlive the last document and race process teardown. Normal UI close drains it with pumping.
    m_recoveryWriting->wait(true);
    // Drain the publication callback before removing this document's background-check snapshots.
    m_regen.reset();
    forgetDesignChecks(m_checkScope);
}

void Document::setMainOwned()
{
    requireWritable();
    m_mainOwned = true;
    if (m_regen->tessellates())
        return;
    m_regen->setTessellate(true);
    // (A result without meshes here, or one still being built without: a new one, of the same definition, every feature from
    // the cache, only the meshing done.)
    const RegenResultPtr r = m_regen->latest();
    if (!r || r->generation < m_generation || (r->finalState && !r->finalState->bodies.empty() && r->meshes.empty())) {
        ++m_generation;
        requestRegen();
    }
}

void Document::requestRegen(RegenResultPtr geometry)
{
    m_geometryDeferred = bool(geometry);
    if (m_replaying || m_regenHold.load() > 0) {
        {
            std::lock_guard lock(m_deferredGeometryMutex);
            m_deferredGeometry = std::move(geometry);
        }
        m_regenDeferred = true;
        return;
    }
    m_regenDeferred = false;
    {
        std::lock_guard lock(m_deferredGeometryMutex);
        m_deferredGeometry.reset();
    }
    m_regen->request(viewDefinition(), m_generation, std::move(geometry));
}

void Document::requestDeferredRegen()
{
    RegenResultPtr geometry;
    {
        std::lock_guard lock(m_deferredGeometryMutex);
        geometry = std::move(m_deferredGeometry);
    }
    m_regen->request(viewDefinition(), m_generation, std::move(geometry));
}

void Document::holdRegen()
{
    requireWritable();
    if (m_mainOwned)
        accessDocument(*this);
    else
        reserveAgentDocument(*this);
    ++m_regenHold;
}

void Document::releaseRegen()
{
    requireWritable();
    if (--m_regenHold > 0 || !m_regenDeferred.load())
        return;
    if (elsewhere())
        return onMain([&] { if (m_regenHold.load() == 0 && m_regenDeferred.exchange(false)) requestDeferredRegen(); },
                      "rebuild");
    if (m_regenDeferred.exchange(false))
        requestDeferredRegen();
}

DefinitionPtr Document::viewDefinition() const
{
    if (m_viewAfter.empty())
        return m_def;
    const auto& fs = m_def->features;
    size_t i = 0;
    while (i < fs.size() && fs[i]->id != m_viewAfter)
        ++i;
    const int marker = int(i) + (m_viewThrough ? 1 : 0);
    if (i >= fs.size() || marker >= int(fs.size()) || m_def->activeCount() <= marker)
        return m_def;   // gone, last, or the timeline's own marker is already there or before
    auto d = std::make_shared<Definition>(*m_def);
    d->rollback = marker;
    return d;
}

void Document::previewThroughMarker(Definition& d) const
{
    if (m_viewAfter.empty())
        return;
    for (size_t i = 0; i < d.features.size(); ++i)
        if (d.features[i]->id == m_viewAfter) {
            if (int(i) + 1 < d.activeCount())
                d.rollback = int(i) + 1;
            return;
        }
}

void Document::setViewMarker(std::string afterFeature, bool through)
{
    requireWritable();
    if (elsewhere())
        return onMain([&] { setViewMarker(std::move(afterFeature), through); }, "view marker");
    if (afterFeature == m_viewAfter && through == m_viewThrough)
        return;
    settlePosition("view.marker");
    m_viewAfter = std::move(afterFeature);
    m_viewThrough = through;
    ++m_generation;   // a new result, of the same definition
    requestRegen();
}

RegenResultPtr Document::result(bool wait)
{
    if (m_snapshot)
        return m_snapshot;
    if (wait && m_mainOwned)
        accessDocument(*this);
    else if (wait)
        reserveAgentDocument(*this);
    if (wait && m_regenDeferred.exchange(false))
        requestDeferredRegen();   // (a replay's op that needs the model as it is: built now)
    return wait ? m_regen->waitFor(m_generation) : m_regen->latest();
}

void Document::setResultCallback(Regenerator::Callback cb)
{
    requireWritable();
    m_regen->setCallback([this, cb = std::move(cb)](RegenResultPtr r) {
        // A temporary view rollback while editing a feature is not a new design to validate.
        if (r && r->generation == generation() && r->definition->rollback == definition()->rollback)
            scheduleDesignChecks(m_checkScope, r);
        if (cb) cb(std::move(r));
    });
}

// ---- Ops -------------------------------------------------------------------------------

namespace {

// Ops that may wait for the current result (references bound against the model, the solved assembly): from another thread,
// that wait is done there first, so the main thread doesn't wait for the rebuild in the op.
bool jointNeedsPlacement(const Json& data)
{
    if (data.value("as_built", false) || (data.value("type", std::string()) == "tangent" && !data.contains("radius")))
        return true;
    for (const char* side : {"a", "b"})
        if (!data.contains(side) || !data[side].is_object() || !data[side].contains("occurrence"))
            return true;
    if (data.contains("more"))
        for (const auto& mate : data["more"])
            if (jointNeedsPlacement(mate)) return true;
    return false;
}

bool bindsAgainstModel(std::string_view op, const Json& args, const Definition& def, bool held)
{
    static const std::set<std::string_view> ops = {
        "feature.add",      "feature.edit",        "feature.disregard_warning", "sketch.edit",   "design.flatten",
        "appearance.set",   "selection_set.add",   "material.set",              "section.add",   "section.edit",
        "component.from_bodies", "occurrence.ground", "joint.drive", "joint.lock", "pose.save"};
    if (!ops.count(op))
        return false;
    // A script batch can change dimensions or add geometry-independent features without first rebuilding everything
    // already queued. Keep geometry-dependent waits on the script thread; the op itself still binds/fixes references.
    if (held && args.is_object()) {
        if (op == "feature.add" || op == "feature.edit") {
            FeaturePtr old;
            if (op == "feature.edit") {
                if (const auto i = def.indexOf(args.value("feature", std::string())))
                    old = def.features[*i];
                if (!old)
                    return true;
            }
            const std::string type = old ? old->type : args.value("type", std::string());
            if (type == "external_design" || type == "base_feature" || type == "derive")
                return false;
            if (type == "motion_link")
                return false;
            if (type == "joint") {
                Json data = old ? old->data : Json::object();
                data.merge_patch(args.value("data", Json::object()));
                if (jointNeedsPlacement(data)) return true;
                const auto raw = [&](const auto& self, const Json& j) -> bool {
                    if (isRawReference(j)) return true;
                    if (j.is_structured())
                        for (const auto& v : j) if (self(self, v)) return true;
                    return false;
                };
                return raw(raw, data);
            }
            if (type == "rigid_group")
                return true;
            bool needs = false;
            const auto scan = [&](const auto& self, const Json& j, bool raw) -> void {
                if ((raw && isRawReference(j)) || (j.is_object() && j.contains("occurrence"))) {
                    needs = true;
                } else if (j.is_structured()) {
                    for (const Json& v : j)
                        self(self, v, raw);
                }
            };
            static const Json empty = Json::object();
            const Json& data = args.contains("data") ? args["data"] : empty;
            scan(scan, data, true);
            if (old)
                scan(scan, old->data, false);
            if (data.is_object() && data.contains("profiles")) {
                const Json& p = data["profiles"];
                if (p.is_object() && p.contains("sketch") && !p.contains("regions"))
                    needs = true;   // freeze the profile choice against the sketch as it is now
            }
            if (!def.occurrences.empty() && (data.contains("profiles") || (old && old->data.contains("profiles"))))
                needs = true;   // a profile in another component may need its solved placement
            return needs;
        }
        if (op == "sketch.edit") {
            const auto i = def.indexOf(args.value("feature", std::string()));
            return !i || features::hasSketchReferences(def.features[*i]->data) ||
                   (args.contains("add") && features::hasSketchReferences(args["add"]));
        }
    }
    // Stored bodies (an import, an inserted or derived design) bind nothing: putting an assembly together inserts one after
    // another without waiting for the whole design to rebuild and solve between them (each insert supersedes the last's).
    if (op == "feature.add" && args.is_object() && !args.contains("after")) {
        const std::string type = args.value("type", std::string());
        if (type == "external_design" || type == "base_feature" || type == "derive")
            return false;
    }
    return true;
}

} // namespace

namespace {
// A feature's profile choice that features::freezeProfiles would still fix (a sketch's "auto", "all" or points; not regions).
bool profilesToFreeze(const Json& data)
{
    if (!data.is_object() || !data.contains("profiles"))
        return false;
    const Json& p = data["profiles"];
    return p.is_object() && p.contains("sketch") && p["sketch"].is_string() && !p.contains("regions");
}
} // namespace

// CLEANCAD_TIMING: an op's steps, logged when it took 50 ms or more ("TIMING op feature.edit 140 ms: copy 1, apply 120 (...)").
namespace {
struct OpClock {
    const bool on = std::getenv("CLEANCAD_TIMING") != nullptr;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now(), last = start;
    std::string steps;
    void mark(const char* what)
    {
        if (!on)
            return;
        const auto now = std::chrono::steady_clock::now();
        steps += fmt::format("{}{} {:.0f}", steps.empty() ? "" : ", ", what, std::chrono::duration<double, std::milli>(now - last).count());
        last = now;
    }
};
thread_local OpClock* t_opClock = nullptr;
void opMark(const char* what)
{
    if (t_opClock)
        t_opClock->mark(what);
}
} // namespace

Json Document::apply(std::string_view op, const Json& args)
{
    requireWritable();
    if (elsewhere()) {
        if (bindsAgainstModel(op, args, *definition(), m_regenHold.load() > 0))
            result(true);
        return onMain([&] { return apply(op, args); }, "op");
    }
    return apply(op, Json(args));
}

Json Document::apply(std::string_view op, Json&& args)
{
    requireWritable();
    if (elsewhere()) {
        if (bindsAgainstModel(op, args, *definition(), m_regenHold.load() > 0))
            result(true);
        return onMain([&] { return apply(op, std::move(args)); }, "op");
    }
    StallScope stall("op", op);
    // (A pose saved keeps moves not captured; one switched to replaces them. An op that changes nothing placed or built,
    // a view saved, a colour: they stay pending across it.)
    const bool viewOnly = viewOnlyOp(op);
    const bool carry = (viewOnly || op == "pose.save") && !m_settling && m_txDepth == 0 && positionPending();   // (a pose saved: nothing placed changed)
    if (op != "assembly.pose" && op != "pose.save" && op != "pose.activate" && op != "joint.lock" && !viewOnly)
        settlePosition(std::string(op));   // (moves not captured: kept or put back before the design changes)
    OpClock clock;
    OpClock* outer = t_opClock;
    t_opClock = &clock;
    Json bound = std::move(args);
    clock.mark("copy");
    Json r;
    try {
        r = applyUnjournaled(op, bound);
    } catch (...) {
        t_opClock = outer;
        throw;
    }
    t_opClock = outer;
    clock.mark("commit");
    Json entry = Json::object();   // (moved in, not copied: an insert's args are tens of MB)
    entry["op"] = op;
    entry["args"] = std::move(bound);
    writeJournal(entry);
    clock.mark("journal");
    if (clock.on && clock.last - clock.start >= std::chrono::milliseconds(50))
        spdlog::info("TIMING op {} {:.0f} ms: {}", op, std::chrono::duration<double, std::milli>(clock.last - clock.start).count(), clock.steps);
    if (carry && m_live) {
        m_liveGeneration = m_generation;   // (the new result's assembly is taken on when it comes: assembly(), liveFor())
        m_liveCarried = true;
    }
    return r;
}

DefinitionPtr Document::previewDefinition(std::string_view op, const Json& args)
{
    requireWritable();
    if (elsewhere()) {
        if (bindsAgainstModel(op, args, *definition(), m_regenHold.load() > 0))
            result(true);
        return onMain([&] { return previewDefinition(op, args); }, "preview");
    }
    Json a = args;
    std::optional<Definition> captured;
    m_capture = &captured;
    try {
        applyUnjournaled(op, a);
    } catch (...) {
        m_capture = nullptr;
        throw;
    }
    m_capture = nullptr;
    if (!captured)
        throw OpError("nothing to preview");
    previewThroughMarker(*captured);
    return std::make_shared<const Definition>(std::move(*captured));
}

RegenResultPtr Document::regeneratePreview(const DefinitionPtr& def, uint64_t generation)
{
    requireWritable();
    return regenerate(def, generation, m_regen->cache(), nullptr, m_regen->tessellates());
}

RegenResultPtr Document::preview(std::string_view op, const Json& args)
{
    requireWritable();
    if (elsewhere()) {
        // The definition it would make there (quick), its regeneration here (the long part, the main thread free).
        if (bindsAgainstModel(op, args, *definition(), m_regenHold.load() > 0))
            result(true);
        uint64_t gen = 0;
        const DefinitionPtr def = onMain([&] {
            gen = m_generation;
            return previewDefinition(op, args);
        }, "preview");
        return regeneratePreview(def, gen);
    }
    Json a = args;
    std::optional<Definition> captured;
    m_capture = &captured;
    try {
        applyUnjournaled(op, a);
    } catch (...) {
        m_capture = nullptr;
        throw;
    }
    m_capture = nullptr;
    if (!captured)
        throw OpError("nothing to preview");
    previewThroughMarker(*captured);
    auto def = std::make_shared<const Definition>(std::move(*captured));
    // (Off this thread while the window waits, kept alive: a preview that misses the cache builds features.)
    RegenCache& cache = m_regen->cache();
    const uint64_t gen = m_generation;
    const bool mesh = m_regen->tessellates();   // (a design no window shows: its preview isn't meshed either)
    return Regenerator::pumped([&] { return regenerate(def, gen, cache, nullptr, mesh); }, "preview");
}

std::shared_ptr<const ModelState> Document::stateBefore(size_t index)
{
    if (index == 0)
        return std::make_shared<const ModelState>();
    if (m_snapshot) {
        if (index <= m_snapshot->states.size() && m_snapshot->states[index - 1])
            return m_snapshot->states[index - 1];
        throw OpError("This inspection snapshot has no built state at that point in its history");
    }
    RegenResultPtr r = result(true);
    // Reconstruct only the required prefix of a pure part. Assembly projections can follow joints later in the timeline:
    // those keep the full-history path so their references still bind in the current solved assembly placement.
    const auto historyDefinition = [index](const DefinitionPtr& def) -> DefinitionPtr {
        if (std::getenv("CLEANCAD_TEST_FULL_HISTORY") || def->isAssembly() || !def->occurrences.empty())
            return def;
        for (const auto& feature : def->features)
            if (const auto* type = findFeatureType(feature->type); type && type->assemblyOnly)
                return def;
        auto prefix = std::make_shared<Definition>(*def);
        prefix->rollback = int(std::min(index, size_t(def->activeCount())));
        return prefix;
    };
    // With a view marker the result's later states are the marker's: reconstruct the required history for references.
    if (r && r->definition != m_def) {
        const DefinitionPtr def = historyDefinition(m_def);
        RegenCache& cache = m_regen->cache();
        const uint64_t gen = m_generation;
        r = Regenerator::pumped([&] { return regenerate(def, gen, cache, nullptr, false); }, "the history for references");
    }
    if (!r || r->states.empty())
        return std::make_shared<const ModelState>();
    // Started from the file's built state: the states before it weren't built. Built now (what asks, an edit of an earlier
    // feature, references bound before it, is an edit: Fusion builds the history up to there then too).
    if (!r->states[std::min(index, r->states.size()) - 1]) {
        const DefinitionPtr def = historyDefinition(r->definition);
        RegenCache& cache = m_regen->cache();
        const uint64_t gen = m_generation;
        r = Regenerator::pumped([&] { return regenerate(def, gen, cache, nullptr, false, false); }, "the history before the edit");
        if (!r || r->states.empty())
            return std::make_shared<const ModelState>();
    }
    return r->states[std::min(index, r->states.size()) - 1];
}

std::shared_ptr<const ModelState> Document::shownState()
{
    if (m_snapshot)
        return m_snapshot->finalState;
    if (const RegenResultPtr r = m_regen->latest(); r && r->finalState && r->generation < m_generation && !r->states.empty())
        return r->finalState;
    return stateBefore(m_def->features.size());
}

void Document::commitDefinition(Definition next, std::string label, RegenResultPtr geometry)
{
    std::shared_ptr<LiveAssembly> live;
    if (geometry)
        if (auto* current = assembly())
            live = std::make_shared<LiveAssembly>(*current);
    if (m_txDepth == 0) {
        if (!m_replaying) rememberCheckpoint(m_def, label);
        m_undo.push_back({m_def, std::move(label), geometry, live});
        if (m_undo.size() > kMaxUndo)
            m_undo.erase(m_undo.begin());
    } else if (!geometry) {
        m_txOnlyLocks = false;
        m_txGeometry.reset();
        m_txLive.reset();
    } else if (m_txOnlyLocks && !m_txGeometry) {
        m_txGeometry = geometry;
        m_txLive = live;
    }
    m_redo.clear();
    setDefinition(std::make_shared<const Definition>(std::move(next)));
    ++m_generation;
    m_modified = true;
    if (live) {
        m_live = std::make_unique<LiveAssembly>(*live);
        m_liveGeneration = m_generation;
        m_liveCarried = true;
    }
    requestRegen(std::move(geometry));
}

// The parts of a feature that depend on where things are placed: captured when it's added or
// edited, so the journal needs no solve to replay them.
void Document::bindAssemblyContext(FeatureDef& f, Json& args, const Definition& d, size_t at)
{
    // Only what needs the solved assembly waits for it: a design without components never does.
    RegenResultPtr last;
    auto solved = [&]() -> const Assembly* {
        if (!last)
            last = this->result(true);
        return last ? last->assembly.get() : nullptr;
    };
    if (f.type == "joint" || f.type == "rigid_group" || f.type == "motion_link") {
        if (f.type == "motion_link" || (f.type == "joint" && !jointNeedsPlacement(f.data))) {
            // Explicit mating frames are local to their stated occurrences;
            // placing another one needs no preceding assembly solve. Raw picks
            // were already bound above, against a current geometry checkpoint.
            const ModelState empty;
            prepareAssemblyFeature(f, d, empty, nullptr);
        } else {
            const auto before = stateBefore(at);
            prepareAssemblyFeature(f, d, *before, solved());
        }
        if (args.contains("data") && args["data"].is_object())
            for (auto it = f.data.begin(); it != f.data.end(); ++it)
                if (it.key() == "a" || it.key() == "b" || it.key() == "relative" || it.key() == "origin_on" || it.key() == "occurrences" ||
                    it.key() == "more")
                    args["data"][it.key()] = it.value();
        return;
    }
    if ((f.type == "projected_curve" || f.type == "curve") && !d.occurrences.empty()) {
        const auto before = stateBefore(at);
        const auto prepare = [&](Json& ref) {
            if (ref.is_object() && (ref.contains("sketch") || ref.contains("body")))
                ref = prepareProjection(*before, ref, d, f.component, solved());
        };
        for (const char* key : {"source", "target", "direction", "faces", "face", "tools", "curves", "points"})
            if (f.data.contains(key)) {
                Json& refs = f.data[key];
                if (refs.is_array())
                    for (Json& ref : refs)
                        prepare(ref);
                else
                    prepare(refs);
                if (args.contains("data"))
                    args["data"][key] = refs;
            }
    }
    // A sketch in another component can be used for a profile while the two sit the same way;
    // once they don't, its coordinates aren't this feature's.
    if (f.data.is_object() && f.data.contains("profiles") && f.data["profiles"].is_object() &&
        f.data["profiles"].contains("sketch") && f.data["profiles"]["sketch"].is_string()) {
        const FeaturePtr sk = d.sketchFeature(f.data["profiles"]["sketch"].get<std::string>());
        if (sk && sk->component != f.component && solved()) {
            const Assembly* current = solved();
            auto pose = [&](const std::string& comp) {
                auto it = current->ofComponent.find(comp);
                return it == current->ofComponent.end() || it->second.empty() ? cc::assembly::Xform()
                                                                              : current->poses[size_t(it->second.front())];
            };
            if (!pose(sk->component).near(pose(f.component), 1e-6, 1e-7))
                throw OpError(f.name + ": 'profiles': " + sk->name +
                              " is in a component placed differently from this one: sketch in the active component");
        }
    }
    bool placed = false;
    std::function<void(const Json&)> scan = [&](const Json& j) {
        if (j.is_object() && j.contains("occurrence"))
            placed = true;
        else if (j.is_structured())
            for (const Json& v : j)
                scan(v);
    };
    scan(f.data);
    if (!placed)
        return;
    captureContext(f.data, f.component, d, solved());
    if (args.contains("data"))
        captureContext(args["data"], f.component, d, solved());
}

namespace {

// Every configuration has every column: what one lacks, it takes from the model as it is; what's gone from the model goes from all.
void fillConfigurations(Definition& d)
{
    std::set<std::string> params, features;
    for (const Configuration& c : d.configurations) {
        for (const auto& [name, expression] : c.params)
            if (d.params.contains(name))
                params.insert(name);
        for (const auto& [id, on] : c.suppressed)
            if (d.feature(id))
                features.insert(id);
    }
    for (Configuration& c : d.configurations) {
        std::map<std::string, std::string> keptParams;
        for (const std::string& name : params) {
            const auto it = c.params.find(name);
            keptParams[name] = it != c.params.end() ? it->second : d.params.find(name)->expression;
        }
        c.params = std::move(keptParams);
        std::map<std::string, bool> keptFeatures;
        for (const std::string& id : features) {
            const auto it = c.suppressed.find(id);
            keptFeatures[id] = it != c.suppressed.end() ? it->second : d.feature(id)->suppressed;
        }
        c.suppressed = std::move(keptFeatures);
    }
}

// The active configuration's cells follow the model: a change made while it's active is a change to it.
void syncActiveConfiguration(Definition& d)
{
    if (d.activeConfiguration.empty())
        return;
    fillConfigurations(d);
    for (Configuration& c : d.configurations)
        if (c.name == d.activeConfiguration) {
            for (auto& [name, expression] : c.params)
                expression = d.params.find(name)->expression;
            for (auto& [id, on] : c.suppressed)
                on = d.feature(id)->suppressed;
        }
}

void applyConfiguration(Definition& d, const Configuration& c)
{
    for (const auto& [name, expression] : c.params)
        d.params.setExpression(name, expression);
    for (FeaturePtr& f : d.features) {
        const auto it = c.suppressed.find(f->id);
        if (it != c.suppressed.end() && f->suppressed != it->second) {
            auto copy = std::make_shared<FeatureDef>(*f);
            copy->suppressed = it->second;
            f = copy;
        }
    }
}

// A configuration's cells from an op's arguments: {"params": {name: expression}, "suppress": {feature: bool}}.
void configurationCells(Definition& d, Configuration& c, const Json& args)
{
    if (args.contains("params"))
        for (auto it = args["params"].begin(); it != args["params"].end(); ++it) {
            if (!d.params.contains(it.key()))
                throw OpError("'params': no parameter '" + it.key() + "'");
            const std::string text = it.value().is_string() ? it.value().get<std::string>() : it.value().dump();
            // It has to make sense where it'll be used: no typing errors or loops discovered at activation.
            ParameterTable probe = d.params;
            probe.setExpression(it.key(), text);
            c.params[it.key()] = text;
        }
    if (args.contains("suppress"))
        for (auto it = args["suppress"].begin(); it != args["suppress"].end(); ++it) {
            const FeaturePtr f = d.feature(it.key());
            if (!f)
                throw OpError("'suppress': no feature '" + it.key() + "'");
            c.suppressed[f->id] = it.value().get<bool>();
        }
    if (args.contains("description"))
        c.description = args["description"].get<std::string>();
}

} // namespace

namespace {

// A standard part that cuts its hole (data "cut"): the Hole feature {"part": <its id>} doing it, right after it, in the component
// it was placed from (features/StandardParts.cpp). Added, taken off and deleted with the part, in the same op.
bool wantsCut(const Json& data)
{
    return data.is_object() && data.contains("cut") && !data["cut"].is_null() && !(data["cut"].is_boolean() && !data["cut"].get<bool>());
}
std::optional<size_t> cutOf(const Definition& d, const std::string& partId)
{
    for (size_t i = 0; i < d.features.size(); ++i)
        if (d.features[i]->type == "hole" && d.features[i]->data.is_object() && d.features[i]->data.value("part", std::string()) == partId)
            return i;
    return std::nullopt;
}
std::shared_ptr<FeatureDef> makeCutFeature(Definition& d, const FeatureDef& part, const std::string& component)
{
    auto h = std::make_shared<FeatureDef>();
    h->type = "hole";
    h->id = "f" + std::to_string(++d.featureCounter);
    h->data = Json{{"part", part.id}};
    h->component = component;
    h->branch = part.branch;
    h->name = part.name + " Hole";
    if (d.sameName(h->name, false))
        h->name = d.uniqueFeatureName("Hole");
    return h;
}

// What an assembly may hold: what places, joins and moves designs, and what helps it do so.
bool assemblyFeature(const std::string& type, const Json& data)
{
    // A reference sketch: to lay out parts by, and for the parts to take in (Insert Sketch from Assembly). Not for features.
    if (type == "sketch" && data.is_object() && data.value("reference", false))
        return true;
    if (type == "joint" || type == "joint_origin" || type == "rigid_group" || type == "motion_link" || type == "external_design" || type == "plane" ||
        type == "axis" || type == "point" || type == "copy_component" || type == "position" || type == "tendon" || type == "deformation")
        return true;
    // A library part is a part of its own, placed: as Toolbox's in an assembly.
    return type == "standard_part" && data.is_object() && data.value("op", std::string("new")) == "component" && !wantsCut(data);
}

std::string typeLabel(const std::string& type)
{
    const FeatureType* t = findFeatureType(type);
    return t && !t->namePrefix.empty() ? t->namePrefix : type;
}

// An assembly only assembles: what would model in one is refused, saying where it belongs. Throws OpError.
void assemblyRefusal(std::string_view op, const Json& args, const Definition& d)
{
    const std::string part = " Model it in a part (a .ccd: File > New Design) and insert that";
    if (op == "feature.add") {
        const std::string type = args.value("type", std::string());
        const Json data = args.value("data", Json::object());
        if (type == "standard_part" && wantsCut(data))
            throw OpError("an assembly only assembles: a standard part's cut is a hole, for parts (cut it in the part, or leave 'cut' off)");
        if (type == "standard_part" && !assemblyFeature(type, data))
            throw OpError("an assembly only assembles: a standard part comes into one as a component of its own (op \"component\")");
        if (!type.empty() && findFeatureType(type) && !assemblyFeature(type, data))
            throw OpError("an assembly only assembles: " + typeLabel(type) + " is for parts." + part);
    } else if (op == "feature.edit") {
        const std::string which = args.value("feature", std::string());
        if (const FeaturePtr f = d.feature(which)) {
            // (Only a sketch's and a standard part's data say whether an assembly may hold them: an insert's, tens of MB, isn't copied.)
            Json data;
            if (f->type == "sketch" || f->type == "standard_part") {
                data = f->data;
                if (args.contains("data") && args["data"].is_object() && data.is_object())
                    data.merge_patch(args["data"]);
            }
            if (!assemblyFeature(f->type, data))
                throw OpError("an assembly only assembles: " + f->name + " (" + typeLabel(f->type) + ") is for parts." + part);
        }
    } else if (op == "sketch.edit") {
        const auto i = d.indexOf(args.value("feature", std::string()));
        const FeaturePtr f = i ? d.features[*i] : nullptr;
        if (!f || !f->data.value("reference", false))
            throw OpError("an assembly only assembles: its sketches are reference sketches (to lay parts out by)." + part);
    } else if (op == "material.set" || op == "material.define" || op == "material.undefine") {
        throw OpError("an assembly only assembles: a body's material is its part's (open the part to set it)");
    } else if (op == "design.flatten") {
        throw OpError("an assembly only assembles: it has no modelling history to drop");
    } else if (op == "component.from_bodies") {
        throw OpError("an assembly only assembles: its bodies are already in the components they came in");
    }
}

// A group is features next to each other: what's gone leaves it, and if what's left isn't side by side any more (one moved out from the middle), the group's gone too.
void normalizeGroups(Definition& d)
{
    std::map<std::string, size_t> at;
    for (size_t i = 0; i < d.features.size(); ++i)
        at[d.features[i]->id] = i;
    std::vector<TimelineGroup> kept;
    for (TimelineGroup g : d.timelineGroups) {
        std::erase_if(g.features, [&](const std::string& id) { return !at.count(id); });
        std::sort(g.features.begin(), g.features.end(), [&](const std::string& a, const std::string& b) { return at[a] < at[b]; });
        bool together = g.features.size() >= 2;
        for (size_t i = 1; i < g.features.size(); ++i)
            together = together && at[g.features[i]] == at[g.features[i - 1]] + 1;
        if (together)
            kept.push_back(std::move(g));
    }
    d.timelineGroups = std::move(kept);
}

} // namespace

Json Document::applyUnjournaled(std::string_view op, Json& args)
{
    if (!args.is_object() && !args.is_null())
        throw OpError("op arguments must be an object");
    if (m_def->isAssembly())
        assemblyRefusal(op, args, *m_def);
    Definition d = *m_def;
    opMark("definition copied");
    Json result = Json::object();
    std::string label(op);

    try {
        if (op == "checkpoint.restore") {
            Definition restored = Definition::fromJson(args.at("definition"));
            if (restored.uuid != d.uuid || restored.kind != d.kind)
                throw OpError("a checkpoint must belong to this design");
            d = std::move(restored);
            label = "Restore " + args.value("label", std::string("checkpoint"));
        } else if (op == "view.save") {
            const std::string name = argString(args, "name");
            if (name.empty())
                throw OpError("a view needs a name");
            NamedView v;
            v.name = name;
            if (args.contains("target"))
                v.target = args["target"].get<std::array<double, 3>>();
            v.yaw = args.value("yaw", -45.0);
            v.pitch = args.value("pitch", 30.0);
            v.distance = args.value("distance", 100.0);
            if (v.distance <= 0)
                throw OpError("'distance' must be above zero");
            std::erase_if(d.namedViews, [&](const NamedView& o) { return o.name == name; });
            d.namedViews.push_back(std::move(v));
            label = "Save view " + name;
        } else if (op == "view.delete") {
            const std::string name = argString(args, "name");
            if (!std::erase_if(d.namedViews, [&](const NamedView& o) { return o.name == name; }))
                throw OpError("no view '" + name + "'");
            label = "Delete view " + name;
        } else if (op == "timeline.group") {
            std::vector<std::string> ids;
            for (const Json& f : args.value("features", Json::array())) {
                const FeaturePtr found = d.feature(f.get<std::string>());
                if (!found)
                    throw OpError("'features': no feature " + f.dump());
                ids.push_back(found->id);
            }
            if (ids.size() < 2)
                throw OpError("a group is two or more features");
            std::vector<size_t> places;
            for (const std::string& id : ids)
                places.push_back(*d.indexOf(id));
            std::sort(places.begin(), places.end());
            for (size_t i = 1; i < places.size(); ++i)
                if (places[i] != places[i - 1] + 1)
                    throw OpError("a group's features must be next to each other on the timeline");
            for (const TimelineGroup& g : d.timelineGroups)
                for (const std::string& id : g.features)
                    if (std::find(ids.begin(), ids.end(), id) != ids.end())
                        throw OpError("'" + d.feature(id)->name + "' is in a group already");
            TimelineGroup g;
            g.id = "g" + std::to_string(++d.groupCounter);
            g.name = args.value("name", std::string("Group") + std::to_string(d.groupCounter));
            g.features = std::move(ids);
            g.collapsed = args.value("collapsed", false);
            result["id"] = g.id;
            label = "Group " + g.name;
            d.timelineGroups.push_back(std::move(g));
        } else if (op == "timeline.group_set" || op == "timeline.ungroup") {
            const std::string which = argString(args, "group");
            const auto it = std::find_if(d.timelineGroups.begin(), d.timelineGroups.end(), [&](const TimelineGroup& g) { return g.id == which || g.name == which; });
            if (it == d.timelineGroups.end())
                throw OpError("no group '" + which + "'");
            if (op == "timeline.ungroup") {
                label = "Ungroup " + it->name;
                d.timelineGroups.erase(it);
            } else {
                if (args.contains("name"))
                    it->name = argString(args, "name");
                if (args.contains("collapsed"))
                    it->collapsed = args["collapsed"].get<bool>();
                label = "Change group " + it->name;
            }
        } else if (op == "design.flatten") {
            // Fusion's Do Not Capture Design History: the bodies as they are, and no recipe. Undo brings it back.
            if (!d.occurrences.empty())
                throw OpError("an assembly keeps its history: its occurrences and joints are on it");
            const RegenResultPtr r = this->result(true);
            if (!r || !r->finalState)
                throw OpError("nothing's built yet");
            Json bodies = Json::array();
            std::vector<std::string> oldIds;
            for (const auto& b : r->finalState->bodies) {
                bodies.push_back({{"name", r->bodyName(b->id)}, {"shape", cc::kernel::shapeToBlob(b->shape)}});
                oldIds.push_back(b->id);
            }
            // Parameters keep their values; those that were a feature's go.
            const ParameterValues values = d.params.evaluate();
            std::vector<Parameter> all(d.params.all());
            for (const Parameter& p : all)
                if (p.user) {
                    const auto v = values.find(p.name);
                    if (v != values.end() && v->second.ok())
                        d.params.setExpression(p.name, formatValue(v->second.value, p.unit));
                }
            for (const Parameter& p : all)
                if (!p.user)
                    d.params.remove(p.name);
            std::map<std::string, std::string> names, materials;
            std::map<std::string, double> opacity;
            std::map<std::string, Appearance> looks;
            d.features.clear();
            d.rollback = -1;
            d.timelineGroups.clear();
            d.folderOf.clear();
            d.selectionSets.clear();
            d.faceAppearance.clear();
            d.datumExtents.clear();
            d.disregardedWarnings.clear();
            d.configurations.clear();
            d.activeConfiguration.clear();
            if (!bodies.empty()) {
                auto f = std::make_shared<FeatureDef>();
                f->type = "base_feature";
                f->id = "f" + std::to_string(++d.featureCounter);
                f->name = d.uniqueFeatureName("Base");
                f->data = {{"bodies", bodies}};
                for (size_t i = 0; i < oldIds.size(); ++i) {
                    const std::string now = f->id + ".b" + std::to_string(i);
                    names[now] = bodies[i]["name"].get<std::string>();
                    if (const auto m = d.bodyMaterial.find(oldIds[i]); m != d.bodyMaterial.end())
                        materials[now] = m->second;
                    if (const auto o = d.bodyOpacity.find(oldIds[i]); o != d.bodyOpacity.end())
                        opacity[now] = o->second;
                    if (const auto l = d.bodyAppearance.find(oldIds[i]); l != d.bodyAppearance.end())
                        looks[now] = l->second;
                }
                d.features.push_back(f);
            }
            d.bodyNames = std::move(names);
            d.bodyMaterial = std::move(materials);
            d.bodyOpacity = std::move(opacity);
            d.bodyAppearance = std::move(looks);
            label = "Do not capture design history";
        } else if (op.rfind("drawing.", 0) == 0) {
            const auto sheet = [&]() -> DrawingSheet& {
                const std::string wanted = argString(args, "drawing");
                for (DrawingSheet& s : d.drawings)
                    if (s.id == wanted || s.name == wanted)
                        return s;
                throw OpError("no drawing '" + wanted + "'");
            };
            try {
                if (op == "drawing.add") {
                    DrawingSheet s;
                    s.id = "dr" + std::to_string(++d.drawingCounter);
                    s.name = args.value("name", std::string());
                    if (s.name.empty())
                        s.name = "Sheet" + std::to_string(d.drawingCounter);
                    for (const DrawingSheet& other : d.drawings)
                        if (other.name == s.name)
                            throw OpError("there's already a drawing '" + s.name + "'");
                    s.data = args.value("data", Json::object());
                    validateSheet(s.data);
                    result["id"] = s.id;
                    label = "Add drawing " + s.name;
                    d.drawings.push_back(std::move(s));
                } else if (op == "drawing.set") {
                    DrawingSheet& s = sheet();
                    if (!args.contains("data"))
                        throw OpError("missing 'data'");
                    validateSheet(args["data"]);
                    s.data = args["data"];
                    label = args.value("label", std::string("Change ") + s.name);
                } else if (op == "drawing.rename") {
                    const std::string name = argString(args, "name");
                    if (name.empty())
                        throw OpError("a drawing needs a name");
                    DrawingSheet& s = sheet();
                    for (const DrawingSheet& other : d.drawings)
                        if (other.name == name && other.id != s.id)
                            throw OpError("there's already a drawing '" + name + "'");
                    s.name = name;
                    label = "Rename drawing to " + name;
                } else if (op == "drawing.delete") {
                    const std::string id = sheet().id;
                    std::erase_if(d.drawings, [&](const DrawingSheet& s) { return s.id == id; });
                    label = "Delete drawing";
                } else {
                    throw OpError("unknown op '" + std::string(op) + "'");
                }
            } catch (const std::runtime_error& e) {
                if (dynamic_cast<const OpError*>(&e))
                    throw;
                throw OpError(e.what());
            }
        } else if (op.rfind("branch.", 0) == 0) {
            // A branch of the timeline (Definition.h: Branch), with the configuration that builds it.
            const auto findBranch = [&](const std::string& wanted) -> Branch& {
                for (Branch& b : d.branches)
                    if (b.id == wanted || b.name == wanted)
                        return b;
                throw OpError("no branch '" + wanted + "'");
            };
            if (op == "branch.create") {
                const std::string name = argString(args, "name");
                if (name.empty())
                    throw OpError("a branch needs a name");
                if (d.branch(name))
                    throw OpError("there's already a branch '" + name + "'");
                if (!d.activeBranch().empty())
                    throw OpError("a branch comes off the main timeline: activate a configuration on it first");
                Branch b;
                b.id = "b" + std::to_string(++d.branchCounter);
                b.name = name;
                if (args.contains("after") && !args["after"].is_null()) {
                    const std::string a = args["after"].get<std::string>();
                    const auto at = d.indexOf(a);
                    if (!at)
                        throw OpError("'after': no feature '" + a + "'");
                    if (!d.features[*at]->branch.empty())
                        throw OpError("'after': a branch comes off the main timeline, not another branch");
                    b.after = d.features[*at]->id;
                } else if (!args.contains("after")) {
                    // Off the end (where the marker is): the last main feature before it.
                    for (int i = std::min(d.activeCount(), int(d.features.size())) - 1; i >= 0; --i)
                        if (d.features[size_t(i)]->branch.empty()) {
                            b.after = d.features[size_t(i)]->id;
                            break;
                        }
                }
                // Its configuration: the one named, made if it isn't there, and active (what's added next goes in it).
                const std::string config = args.value("configuration", name);
                syncActiveConfiguration(d);
                if (d.configurations.empty() && config != "Default") {
                    d.configurations.push_back({"Default", {}, {}, {}, {}});
                    d.activeConfiguration = "Default";
                }
                if (!d.configuration(config)) {
                    Configuration c;
                    c.name = config;
                    configurationCells(d, c, Json::object());
                    d.configurations.push_back(std::move(c));
                    fillConfigurations(d);
                }
                for (Configuration& c : d.configurations)
                    if (c.name == config)
                        c.branch = b.id;
                d.branches.push_back(b);
                for (const Configuration& c : d.configurations)
                    if (c.name == config)
                        applyConfiguration(d, c);
                d.activeConfiguration = config;
                result["id"] = b.id;
                result["name"] = b.name;
                result["configuration"] = config;
                label = "Branch " + name;
            } else if (op == "branch.rename") {
                Branch& b = findBranch(argString(args, "branch"));
                const std::string name = argString(args, "name");
                if (name.empty())
                    throw OpError("a branch needs a name");
                if (const Branch* other = d.branch(name); other && other->id != b.id)
                    throw OpError("there's already a branch '" + name + "'");
                b.name = name;
                label = "Rename branch to " + name;
            } else if (op == "branch.delete") {
                const std::string id = findBranch(argString(args, "branch")).id;
                // Its features go (with their parameters), its configurations build the main timeline again.
                std::vector<std::string> gone;
                for (const FeaturePtr& f : d.features)
                    if (f->branch == id)
                        gone.push_back(f->id);
                for (const std::string& fid : gone) {
                    const auto i = d.indexOf(fid);
                    if (!i)
                        continue;
                    for (const Parameter& p : std::vector<Parameter>(d.params.all()))
                        if (!p.user && p.owner == fid)
                            d.params.remove(p.name);
                    d.features.erase(d.features.begin() + long(*i));
                    if (d.rollback >= 0 && int(*i) < d.rollback)
                        --d.rollback;
                }
                for (Configuration& c : d.configurations)
                    if (c.branch == id)
                        c.branch.clear();
                std::erase_if(d.branches, [&](const Branch& b) { return b.id == id; });
                label = "Delete branch";
            } else {
                throw OpError("unknown op '" + std::string(op) + "'");
            }
        } else if (op.rfind("config.", 0) == 0) {
            const std::string name = argString(args, "name");
            const auto find = [&](const std::string& wanted) -> Configuration& {
                for (Configuration& c : d.configurations)
                    if (c.name == wanted)
                        return c;
                throw OpError("no configuration '" + wanted + "'");
            };
            if (name.empty())
                throw OpError("a configuration needs a name");
            if (op == "config.add") {
                if (d.configuration(name))
                    throw OpError("there's already a configuration '" + name + "'");
                // The first is what the model is now, as SolidWorks' Default is.
                if (d.configurations.empty() && name != "Default") {
                    d.configurations.push_back({"Default", {}, {}, {}});
                    d.activeConfiguration = "Default";
                }
                Configuration c;
                c.name = name;
                configurationCells(d, c, args);
                if (args.contains("branch") && args["branch"].is_string() && !args["branch"].get<std::string>().empty()) {
                    const Branch* b = d.branch(args["branch"].get<std::string>());
                    if (!b)
                        throw OpError("no branch '" + args["branch"].get<std::string>() + "'");
                    c.branch = b->id;
                }
                d.configurations.push_back(std::move(c));
                if (d.activeConfiguration.empty())
                    d.activeConfiguration = name;
                fillConfigurations(d);
                result["name"] = name;
                label = "Add configuration " + name;
            } else if (op == "config.set") {
                Configuration& c = find(name);
                configurationCells(d, c, args);
                if (args.contains("branch")) {   // (null / "": the main timeline)
                    const std::string want = args["branch"].is_string() ? args["branch"].get<std::string>() : std::string();
                    const Branch* b = want.empty() ? nullptr : d.branch(want);
                    if (!want.empty() && !b)
                        throw OpError("no branch '" + want + "'");
                    c.branch = b ? b->id : std::string();
                }
                for (const Json& gone : args.value("remove", Json::array())) {
                    const std::string column = gone.get<std::string>();
                    const FeaturePtr f = d.feature(column);
                    for (Configuration& other : d.configurations) {
                        other.params.erase(column);
                        if (f)
                            other.suppressed.erase(f->id);
                    }
                }
                fillConfigurations(d);
                if (name == d.activeConfiguration)
                    applyConfiguration(d, find(name));
                label = "Change configuration " + name;
            } else if (op == "config.activate") {
                syncActiveConfiguration(d);
                applyConfiguration(d, find(name));
                d.activeConfiguration = name;
                label = "Activate " + name;
            } else if (op == "config.rename") {
                const std::string to = argString(args, "to");
                if (to.empty())
                    throw OpError("a configuration needs a name");
                if (d.configuration(to))
                    throw OpError("there's already a configuration '" + to + "'");
                find(name).name = to;
                if (d.activeConfiguration == name)
                    d.activeConfiguration = to;
                label = "Rename configuration to " + to;
            } else if (op == "config.delete") {
                find(name);
                if (name == d.activeConfiguration && d.configurations.size() > 1)
                    throw OpError("'" + name + "' is active: activate another first");
                std::erase_if(d.configurations, [&](const Configuration& c) { return c.name == name; });
                if (d.configurations.empty())
                    d.activeConfiguration.clear();
                label = "Delete configuration " + name;
            } else {
                throw OpError("unknown op '" + std::string(op) + "'");
            }
        } else if (op == "param.add") {
            Parameter p;
            p.name = argString(args, "name");
            p.expression = exprText(args.value("expression", Json()), "expression");
            const std::string unit = args.value("unit", "length");
            auto k = unitKindFromName(unit);
            if (!k)
                throw OpError("unit must be length, angle or unitless (got '" + unit + "')");
            p.unit = *k;
            p.comment = args.value("comment", "");
            d.params.add(p);
            result["name"] = p.name;
            label = "Add parameter " + p.name;
        } else if (op == "param.set") {
            const std::string name = argString(args, "name");
            d.params.setExpression(name, exprText(args.value("expression", Json()), "expression"));
            label = "Change " + name;
        } else if (op == "param.comment") {
            d.params.setComment(argString(args, "name"), args.value("comment", ""));
        } else if (op == "param.favorite") {
            const std::string name = argString(args, "name");
            d.params.setFavorite(name, args.value("favorite", true));
            label = "Favorite " + name;
        } else if (op == "param.remove") {
            const std::string name = argString(args, "name");
            const Parameter* p = d.params.find(name);
            if (p && !p->user)
                throw OpError("'" + name + "' belongs to a feature; edit or delete the feature instead");
            // Feature fields may use it too.
            for (const FeaturePtr& f : d.features)
                forEachExpression(*f, [&](const std::string& text, UnitKind) {
                    try {
                        if (Expression::parse(text).names().count(name))
                            throw OpError("'" + name + "' is used by " + f->name);
                    } catch (const ExprError&) {
                    }
                });
            d.params.remove(name);
            label = "Delete parameter " + name;
        } else if (op == "param.rename") {
            const std::string from = argString(args, "from"), to = argString(args, "to");
            d.params.rename(from, to);
            if (d.extras.contains("design_checks") && d.extras["design_checks"].is_object() &&
                d.extras["design_checks"].contains("rules") && d.extras["design_checks"]["rules"].is_array())
                for (auto& rule : d.extras["design_checks"]["rules"])
                    if (rule.is_object() && rule.value("kind", std::string()) == "parameter" && rule.value("parameter", std::string()) == from)
                        rule["parameter"] = to;
            for (Configuration& c : d.configurations) {
                const auto node = c.params.extract(from);
                if (!node.empty())
                    c.params[to] = node.mapped();
                for (auto& [name, expression] : c.params)
                    try {
                        const Expression e = Expression::parse(expression);
                        if (e.names().count(from))
                            expression = e.renamed(from, to);
                    } catch (const ExprError&) {
                    }
            }
            // Parameters were rewritten by the table; feature fields here.
            Definition tmp = d;
            for (FeaturePtr& f : d.features) {
                const FeatureType* t = findFeatureType(f->type);
                if (!t || !t->expressions)
                    continue;
                Json data = f->data;
                bool changed = false;
                t->expressions(data, [&](Json& field, UnitKind) {
                    if (!field.is_string())
                        return;
                    try {
                        const Expression e = Expression::parse(field.get<std::string>());
                        if (e.names().count(from)) {
                            field = e.renamed(from, to);
                            changed = true;
                        }
                    } catch (const ExprError&) {
                    }
                });
                if (changed) {
                    auto nf = std::make_shared<FeatureDef>(*f);
                    nf->data = std::move(data);
                    f = nf;
                }
            }
            label = "Rename " + from + " to " + to;
        } else if (op == "feature.add") {
            const std::string type = argString(args, "type");
            const FeatureType* t = findFeatureType(type);
            if (!t)
                throw OpError("unknown feature type '" + type + "'");
            auto f = std::make_shared<FeatureDef>();
            f->type = type;
            f->id = "f" + std::to_string(++d.featureCounter);
            f->data = args.value("data", Json::object());
            f->component = d.activeComponent;
            if (args.contains("component"))
                f->component = args["component"].is_string() ? args["component"].get<std::string>() : std::string();
            if (!f->component.empty()) {
                const Component* in = d.component(f->component);
                if (!in)
                    throw OpError("'component': no component '" + f->component + "'");
                f->component = in->id;
            }
            // A new sketch on a face or a construction plane: its origin where the model's projects
            // onto it (Fusion's), so its grid and axes line up with the model's. (Older sketches
            // keep theirs: their geometry is in their own coordinates.)
            if (type == "sketch" && !f->data.contains("origin") && f->data.contains("plane")) {
                const Json& pl = f->data["plane"];
                // (A plane written out, a derived or an assembly's sketch: where it stood, origin and all.)
                if (!(pl.is_string() && (pl == "XY" || pl == "XZ" || pl == "YZ")) && !(pl.is_object() && pl.contains("frame")))
                    f->data["origin"] = "model";
            }
            if (args.contains("name") && args["name"].is_string() && !args["name"].get<std::string>().empty()) {
                f->name = args["name"].get<std::string>();
                // (A sketch may share a name with another feature, as in Fusion: unique within each kind.)
                if (const FeatureDef* other = d.sameName(f->name, type == "sketch"))
                    throw OpError(nameTaken(*other));
            } else {
                f->name = d.uniqueFeatureName(t->namePrefix);
            }
            if (t->validate)
                t->validate(f->data, d);
            const std::string placedFrom = f->component;   // (a standard part's cut goes here)
            // Made as a new component (Fusion's New Component operation): it builds into one
            // under the active component, placed where the geometry is.
            if (f->data.is_object() && f->data.value("op", std::string()) == "component") {
                f->component = addComponentFor(d, args.value("component_name", std::string()));
                result["component"] = f->component;
                result["occurrence"] = d.occurrences.back().id;
            }
            bindDimensions(d, *f, nullptr);

            size_t at = size_t(d.activeCount());
            if (args.contains("after")) {
                if (args["after"].is_null()) {
                    at = 0;
                } else {
                    auto i = d.indexOf(args["after"].get<std::string>());
                    if (!i)
                        throw OpError("no feature '" + args["after"].get<std::string>() + "'");
                    at = *i + 1;
                }
            }
            // A branch active (its configuration): what's added is the branch's, after the point it comes off.
            if (const std::string ab = d.activeBranch(); !ab.empty()) {
                f->branch = ab;
                const Branch* b = d.branch(ab);
                size_t point = 0;
                if (b && !b->after.empty())
                    if (const auto pi = d.indexOf(b->after))
                        point = *pi + 1;
                at = std::max(at, point);
            }
            // Face / edge references by index become persistent ones (against the model before it).
            {
                const Json& probe = f->data;
                bool raw = false;
                std::function<void(const Json&)> scan = [&](const Json& j) {
                    if (isRawReference(j))
                        raw = true;
                    else if (j.is_structured())
                        for (const Json& v : j)
                            scan(v);
                };
                scan(probe);
                if (raw) {
                    const auto before = stateBefore(at);
                    try {
                        bindReferences(f->data, *before);
                        bindReferences(args["data"], *before);   // the journal: same refs, original expressions
                    } catch (const std::runtime_error& e) {
                        throw OpError(f->name + ": " + e.what());
                    }
                }
            }
            bindAssemblyContext(*f, args, d, at);
            // A profile choice ("auto", points) is fixed now: later sketch edits don't add profiles. (Only when it isn't yet:
            // the state before it is built to fix it, and a recovery replaying the journal, where it already is, rebuilt the
            // design feature by feature for nothing.)
            if (profilesToFreeze(f->data)) {
                const Json frozen = features::freezeProfiles(f->data["profiles"], *stateBefore(at), d);
                if (frozen != f->data["profiles"]) {
                    f->data["profiles"] = frozen;
                    if (args.contains("data") && args["data"].is_object())
                        args["data"]["profiles"] = frozen;
                }
            }
            d.features.insert(d.features.begin() + long(at), f);
            if (d.rollback >= 0 && int(at) <= d.rollback)
                ++d.rollback;
            if (f->type == "standard_part" && wantsCut(f->data)) {
                const auto cut = makeCutFeature(d, *f, placedFrom);
                d.features.insert(d.features.begin() + long(at) + 1, cut);
                if (d.rollback >= 0 && int(at) + 1 <= d.rollback)
                    ++d.rollback;
                result["cut"] = cut->id;
                result["cut_name"] = cut->name;
            }
            checkExpressions(d, *f);
            checkReferences(d, at);
            if (args.value("name_bodies", false))
                nameStoredBodies(d, *f);
            result["id"] = f->id;
            result["name"] = f->name;
            Json params = Json::object();
            for (const DimensionField& dim : t->dimensions)
                if (f->data.contains(dim.key))
                    params[dim.key] = f->data[dim.key];
            result["params"] = params;
            label = args.contains("label") && args["label"].is_string() ? args["label"].get<std::string>() : "Add " + f->name;   // (Capture Position names its own)
        } else if (op == "feature.edit") {
            const size_t i = featureIndex(d, args);
            const FeatureDef& old = *d.features[i];
            Json patch = args.value("data", Json::object());
            if (!patch.is_object())
                throw OpError("'data' must be an object");
            opMark("args read");
            // Stored bodies (an insert, an import, a derive: tens of MB of them) hold no references to bind: not walked.
            const bool stored = old.type == "external_design" || old.type == "base_feature" || old.type == "derive";
            if (!stored) {
                bool raw = false;
                std::function<void(const Json&)> scan = [&](const Json& j) {
                    if (isRawReference(j))
                        raw = true;
                    else if (j.is_structured())
                        for (const Json& v : j)
                            scan(v);
                };
                scan(patch);
                if (raw) {
                    try {
                        bindReferences(patch, *stateBefore(i));
                    } catch (const std::runtime_error& e) {
                        throw OpError(old.name + ": " + e.what());
                    }
                    args["data"] = patch;
                }
            }
            if (profilesToFreeze(patch)) {
                const Json frozen = features::freezeProfiles(patch["profiles"], *stateBefore(i), d);
                if (frozen != patch["profiles"]) {
                    patch["profiles"] = frozen;
                    args["data"] = patch;
                }
            }
            // A stored-body feature's changed bodies only ("bodies_patch": [[index, body], ...]: an Update of a sub-assembly where
            // one part changed), the rest kept as they are.
            Json bodiesPatch;
            if (stored && patch.contains("bodies_patch")) {
                bodiesPatch = std::move(patch["bodies_patch"]);
                patch.erase("bodies_patch");
                if (!bodiesPatch.is_array())
                    throw OpError("'bodies_patch' must be a list of [index, body]");
            }
            // The bodies with the patch applied already, worked out by the caller off this thread (Update: what the file below
            // holds now) and moved in (not journaled: the patch is): the old ones, 14 MB of a sub-assembly's, not copied here.
            Json patched;
            if (args.contains("_patched_bodies")) {
                patched = std::move(args["_patched_bodies"]);
                args.erase("_patched_bodies");
                if (bodiesPatch.is_null() || !patched.is_array() || !old.data.contains("bodies") || !old.data["bodies"].is_array() ||
                    patched.size() != old.data["bodies"].size())
                    patched = Json();   // (doesn't fit: the patch applied here, as replayed)
            }
            opMark(patched.is_null() ? "patch read" : "patch read (bodies moved in)");
            std::shared_ptr<FeatureDef> f;
            if (stored && old.data.is_object()) {
                // (The old bodies, tens of MB, aren't copied only to be replaced: what the patch doesn't give, copied.)
                f = std::make_shared<FeatureDef>(FeatureDef{old.id, old.type, old.name, old.component, old.suppressed, old.branch,
                                                            Json::object()});
                // (Room for every key first: an ordered_json object is a vector of pairs whose keys are const, so growing it
                // copies each value rather than moving it, a sub-assembly's 14 MB of bodies 20 ms a time.)
                f->data.get_ref<Json::object_t&>().reserve(old.data.size() + patch.size() + 1);
                for (auto it = old.data.begin(); it != old.data.end(); ++it)
                    if (!patch.contains(it.key()) && !(it.key() == "bodies" && !patched.is_null()))
                        f->data[it.key()] = it.value();
                if (!patched.is_null()) {
                    f->data["bodies"] = std::move(patched);
                    bodiesPatch = Json();
                }
            } else {
                f = std::make_shared<FeatureDef>(old);
            }
            opMark("feature copied");
            if (patch.value("op", std::string()) == "component" && old.data.value("op", std::string()) != "component")
                f->component = addComponentFor(d, std::string());
            for (auto it = patch.begin(); it != patch.end(); ++it) {
                if (it.value().is_null())
                    f->data.erase(it.key());
                else if (stored)
                    f->data[it.key()] = std::move(it.value());   // (the patch is this op's own copy; a stored-body feature has no dimensions)
                else
                    f->data[it.key()] = it.value();
            }
            if (!bodiesPatch.is_null()) {
                if (!f->data.contains("bodies") || !f->data["bodies"].is_array())
                    throw OpError(old.name + ": 'bodies_patch' with no bodies to patch");
                Json& bodies = f->data["bodies"];
                for (Json& p : bodiesPatch) {
                    if (!p.is_array() || p.size() != 2 || !p[0].is_number_unsigned() || p[0].get<size_t>() >= bodies.size())
                        throw OpError(old.name + ": 'bodies_patch': " + p.dump().substr(0, 40) + " isn't [index, body] of its bodies");
                    bodies[p[0].get<size_t>()] = std::move(p[1]);
                }
            }
            // Dimension fields set to null were erased above; keep the key so bindDimensions frees the parameter.
            const FeatureType* t = findFeatureType(f->type);
            for (const DimensionField& dim : t->dimensions)
                if (patch.contains(dim.key) && patch[dim.key].is_null())
                    f->data[dim.key] = nullptr;
            opMark("data");
            if (t->validate) {
                const bool nulls = std::any_of(t->dimensions.begin(), t->dimensions.end(), [&](const DimensionField& dim) {
                    return f->data.contains(dim.key) && f->data[dim.key].is_null();
                });
                if (nulls) {
                    Json probe = f->data;
                    for (const DimensionField& dim : t->dimensions)
                        if (probe.contains(dim.key) && probe[dim.key].is_null())
                            probe.erase(dim.key);
                    t->validate(probe, d);
                } else {
                    t->validate(f->data, d);   // (an insert's data isn't copied to be looked at)
                }
            }
            opMark("validate");
            if (!stored)
                bindAssemblyContext(*f, args, d, i);
            bindDimensions(d, *f, &old.data);
            d.features[i] = f;
            // A standard part's cut: added when it's asked for, taken off when it isn't.
            if (f->type == "standard_part") {
                const auto cut = cutOf(d, f->id);
                if (wantsCut(f->data) && !cut) {
                    std::string from = f->component;
                    if (f->data.value("op", std::string()) == "component")
                        for (const Occurrence& o : d.occurrences)
                            if (o.component == f->component) {
                                from = o.parent;
                                break;
                            }
                    const auto made = makeCutFeature(d, *f, from);
                    d.features.insert(d.features.begin() + long(i) + 1, made);
                    if (d.rollback >= 0 && int(i) + 1 <= d.rollback)
                        ++d.rollback;
                    result["cut"] = made->id;
                    result["cut_name"] = made->name;
                } else if (!wantsCut(f->data) && cut) {
                    d.features.erase(d.features.begin() + long(*cut));
                    if (d.rollback >= 0 && int(*cut) < d.rollback)
                        --d.rollback;
                }
            }
            checkExpressions(d, *f);
            opMark("dimensions");
            checkReferences(d, i);
            opMark("references");
            if (args.value("name_bodies", false))
                nameStoredBodies(d, *f);
            opMark("names");
            result["id"] = f->id;
            label = "Edit " + f->name;
        } else if (op == "feature.delete") {
            const size_t i = featureIndex(d, args);
            const FeaturePtr f = d.features[i];
            // Its model parameters go too; expressions that used them keep the value they had.
            const ParameterValues values = d.params.evaluate();
            for (const Parameter& p : std::vector<Parameter>(d.params.all())) {
                if (p.user || p.owner != f->id)
                    continue;
                auto v = values.find(p.name);
                const std::string literal = (v != values.end() && v->second.ok())
                    ? "(" + formatValue(v->second.value, p.unit) + ")" : "(" + p.expression + ")";
                rewriteReferences(d, p.name, literal);
            }
            // A branch that came off it comes off the main feature before it.
            for (Branch& b : d.branches)
                if (b.after == f->id) {
                    b.after.clear();
                    for (size_t k = i; k-- > 0;)
                        if (d.features[k]->branch.empty()) {
                            b.after = d.features[k]->id;
                            break;
                        }
                }
            d.features.erase(d.features.begin() + long(i));
            for (const Parameter& p : std::vector<Parameter>(d.params.all()))
                if (!p.user && p.owner == f->id)
                    d.params.remove(p.name);
            d.disregardedWarnings.erase(f->id);
            if (d.rollback >= 0 && int(i) < d.rollback)
                --d.rollback;
            // A component's copy: the copy goes with its entry.
            if (f->type == "copy_component")
                deleteOccurrences(d, {f->data.value("occurrence", std::string())});
            // A standard part's cut goes with it.
            if (f->type == "standard_part")
                if (const auto cut = cutOf(d, f->id)) {
                    d.disregardedWarnings.erase(d.features[*cut]->id);
                    d.features.erase(d.features.begin() + long(*cut));
                    if (d.rollback >= 0 && int(*cut) < d.rollback)
                        --d.rollback;
                }
            label = "Delete " + f->name;
        } else if (op == "feature.rename") {
            const size_t i = featureIndex(d, args);
            const std::string name = argString(args, "name");
            if (name.empty())
                throw OpError("a feature name can't be empty");
            const bool sketch = d.features[i]->type == "sketch";
            if (const FeatureDef* other = d.sameName(name, sketch, d.features[i]->id))
                throw OpError(nameTaken(*other));
            auto f = std::make_shared<FeatureDef>(*d.features[i]);
            label = "Rename " + f->name + " to " + name;
            // (Its parameters' comments start as its name: they keep up.)
            for (const Parameter& p : d.params.all())
                if (!p.user && p.owner == f->id && p.comment == f->name)
                    d.params.setComment(p.name, name);
            f->name = name;
            d.features[i] = f;
        } else if (op == "feature.suppress") {
            const size_t i = featureIndex(d, args);
            auto f = std::make_shared<FeatureDef>(*d.features[i]);
            f->suppressed = args.value("suppressed", true);
            label = std::string(f->suppressed ? "Suppress " : "Unsuppress ") + f->name;
            d.features[i] = f;
        } else if (op == "feature.disregard_warning") {
            // {feature, disregard: true | false, messages?}: its warnings as they are now set aside (by their text: a new one
            // shows again), or shown again. An error can't be. The texts go in the journal.
            const size_t i = featureIndex(d, args);
            const FeatureDef& f = *d.features[i];
            if (args.value("disregard", true)) {
                std::vector<std::string> texts;
                if (args.contains("messages") && args["messages"].is_array()) {
                    texts = args["messages"].get<std::vector<std::string>>();
                } else {
                    RegenResultPtr r = this->result(true);   // (the op's own `result` is the Json it returns)
                    if (r && r->definition != m_def) {
                        const DefinitionPtr def = m_def;
                        RegenCache& cache = m_regen->cache();
                        const uint64_t gen = m_generation;
                        r = Regenerator::pumped([&] { return regenerate(def, gen, cache, nullptr, false); }, "the whole timeline");
                    }
                    const auto at = r && r->definition ? r->definition->indexOf(f.id) : std::nullopt;
                    if (!at || *at >= r->records.size())
                        throw OpError(f.name + " isn't built: nothing to disregard");
                    const FeatureRecord& rec = r->records[*at];
                    if (rec.status == FeatureRecord::Status::Error)
                        throw OpError(f.name + " failed: an error can't be disregarded (fix it, or suppress " + f.name + ")");
                    texts = rec.disregarded;
                    texts.insert(texts.end(), rec.messages.begin(), rec.messages.end());
                    args["messages"] = texts;
                }
                if (texts.empty())
                    throw OpError(f.name + " has no warning to disregard");
                d.disregardedWarnings[f.id] = texts;
                label = "Disregard warning on " + f.name;
            } else {
                if (!d.disregardedWarnings.erase(f.id))
                    throw OpError(f.name + " has no disregarded warning");
                label = "Show the warning on " + f.name + " again";
            }
        } else if (op == "feature.move") {
            const size_t i = featureIndex(d, args);
            const FeaturePtr f = d.features[i];
            if (!args.contains("after"))
                throw OpError("missing 'after' (a feature, or null for the start)");
            d.features.erase(d.features.begin() + long(i));
            size_t at = 0;
            if (!args["after"].is_null()) {
                auto j = d.indexOf(args["after"].get<std::string>());
                if (!j)
                    throw OpError("no feature '" + args["after"].get<std::string>() + "'");
                at = *j + 1;
            }
            d.features.insert(d.features.begin() + long(at), f);
            for (size_t k = 0; k < d.features.size(); ++k)
                checkReferences(d, k);
            label = "Move " + f->name;
        } else if (op == "timeline.rollback") {
            if (!args.contains("to") || args["to"].is_null()) {
                d.rollback = -1;
                label = "Roll forward to end";
            } else {
                const size_t i = featureIndex(d, args, "to");
                d.rollback = (i + 1 >= d.features.size()) ? -1 : int(i + 1);
                label = "Roll back to " + d.features[i]->name;
            }
        } else if (op == "body.rename") {
            const std::string body = argString(args, "body"), name = argString(args, "name");
            if (name.empty())
                throw OpError("a body name can't be empty");
            d.bodyNames[body] = name;
            label = "Rename body to " + name;
        } else if (op == "sketch.edit") {
            // Geometry, constraints and dimensions in one step, solved: what conflicts is refused,
            // what's redundant but holds is kept (see features/SketchData.h for the arguments).
            const size_t i = featureIndex(d, args);
            const FeatureDef& old = *d.features[i];
            if (old.type != "sketch")
                throw OpError(old.name + " isn't a sketch");
            // Projected geometry needs the bodies before the sketch: from the latest result.
            features::Projector projector;
            std::shared_ptr<const ModelState> before;
            gp_Ax3 frame;
            const bool hasProjections = features::hasSketchReferences(old.data) ||
                                        (args.contains("add") && features::hasSketchReferences(args["add"]));
            if (hasProjections) {
                RegenResultPtr r = this->result(true);
                if (r && r->definition)
                    if (auto idx = r->definition->indexOf(old.id))
                        before = *idx > 0 ? stateBefore(*idx) : nullptr;   // (built, if the file's state skipped it)
                if (r && r->finalState)
                    for (const auto& [sid, g] : r->finalState->sketches)
                        if (sid == old.id)
                            frame = g->frame;
                if (r && r->finalState && !r->finalState->sketches.count(old.id)) {
                    // Not built yet: a standard plane from the data (a construction plane's
                    // frame comes with the first build).
                    gp_Ax3 ax;
                    if (old.data.contains("plane") && old.data["plane"].is_string() &&
                        standardPlane(old.data["plane"].get<std::string>(), ax))
                        frame = ax;
                }
                if (!before)
                    before = std::make_shared<const ModelState>();
                // New projections by index become persistent references (the journal keeps those).
                if (args.contains("add") && args["add"].contains("projections")) {
                    // New: their ids are the rewrite's from the start (no older ids to match).
                    if (args["add"]["projections"].is_array())
                        for (Json& pj : args["add"]["projections"])
                            if (pj.is_object() && !pj.contains("made") && !pj.contains("curves"))
                                pj["made"] = Json::array();
                    RegenResultPtr last = this->result(true);
                    for (Json& pj : args["add"]["projections"])
                        pj = prepareProjection(*before, pj, d, old.component, last ? last->assembly.get() : nullptr);
                    // Projection Link off (SolidCraft's projection_link): projected once, now, and kept as plain fixed curves
                    // that no longer follow the body (its source dropped; the ids as they'd have been).
                    if (args["add"]["projections"].is_array())
                        for (Json& pj : args["add"]["projections"]) {
                            if (!pj.is_object() || pj.value("linked", true) || pj.contains("curves"))
                                continue;
                            Json curves = Json::array();
                            for (const features::ProjectedCurve& c : features::projectOntoSketch(*before, pj, frame)) {
                                Json j = features::projectedCurveJson(c);
                                j["k"] = c.k;
                                curves.push_back(std::move(j));
                            }
                            if (curves.empty())
                                throw OpError("nothing to project there (Projection Link off keeps only what it gives now)");
                            Json frozen{{"id", pj.value("id", std::string())}, {"curves", std::move(curves)}, {"linked", false}};
                            if (pj.value("construction", false))
                                frozen["construction"] = true;
                            pj = std::move(frozen);
                        }
                }
                // Another occurrence's body as it stands now (followProjections: as the regeneration builds it).
                const AssemblyPtr placed = r ? r->assembly : nullptr;
                const DefinitionPtr placedDef = r ? r->definition : nullptr;
                const std::string component = old.component;
                projector = [before, frame, placed, placedDef, component](const Json& pj) {
                    if (placed && placedDef && pj.is_object() && pj.contains("occurrence")) {
                        Json here = pj;
                        if (followProjection(here, component, *placedDef, placed.get()))
                            return features::projectOntoSketch(*before, here, frame);
                    }
                    return features::projectOntoSketch(*before, pj, frame);
                };
            }
            auto evalWith = [&d](const ParameterValues& values) {
                return [&d, &values](const Json& field, UnitKind unit) -> double {
                    if (field.is_number())
                        return field.get<double>() * (unit == UnitKind::Angle ? 3.14159265358979323846 / 180.0 : 1.0);
                    if (!field.is_string())
                        throw FeatureError("expected an expression, got " + field.dump());
                    try {
                        return evaluateExpression(field.get<std::string>(), unit, d.params, values);
                    } catch (const ExprError& e) {
                        throw FeatureError("'" + field.get<std::string>() + "': " + e.what());
                    }
                };
            };
            // What already failed is not this edit's fault.
            std::set<std::string> failedBefore;
            {
                const ParameterValues values = d.params.evaluate();
                try {
                    cc::sketch::Sketch sk = features::parseSketch(old.data, evalWith(values), false,
                                                                  projector ? &projector : nullptr);
                    cc::sketch::SolveOptions o;
                    o.analyze = false;
                    const auto r = cc::sketch::solve(sk, o);
                    failedBefore.insert(r.failed.begin(), r.failed.end());
                } catch (const std::exception&) {
                }
            }
            // The tools (trim, extend, break) meet the projected curves too: as context.
            Json editArgs = args;
            if (projector && args.contains("make"))
                try {
                    const cc::sketch::Sketch sk = features::parseSketch(old.data, evalWith(d.params.evaluate()), false, &projector);
                    editArgs["_context"] = features::projectedContext(sk);
                } catch (const std::exception&) {
                }
            features::SketchEdit edit = features::applySketchEdit(old.data, editArgs);
            auto f = std::make_shared<FeatureDef>(old);
            f->data = std::move(edit.data);
            if (before && f->data.contains("constraints")) {
                const auto last = this->result(true);
                for (Json& k : f->data["constraints"]) {
                    if (k.value("type", "") != "pierce" || !k.contains("source"))
                        continue;
                    Json& source = k["source"];
                    source = prepareProjection(*before, source, d, old.component, last ? last->assembly.get() : nullptr);
                    if (!source.contains("pierce_parameter")) {
                        const auto refs = k.value("refs", Json::array());
                        if (!source.contains("near") && refs.size() == 1 && refs[0].is_string()) {
                            const auto point = refs[0].get<std::string>();
                            if (f->data.contains("points") && f->data["points"].contains(point))
                                source["near"] = f->data["points"][point];
                        }
                        source["pierce_parameter"] = features::piercePoint(*before, source, frame).parameter;
                    }
                }
            }
            findFeatureType("sketch")->validate(f->data, d);
            bindDimensions(d, *f, &old.data);
            // Linked dimensions: their parameter is the source's (one offset value for all).
            if (!edit.linked.empty()) {
                auto paramOf = [&](const std::string& dim) -> std::string {
                    for (const Json& dm : f->data.value("dimensions", Json::array()))
                        if (dm.value("id", "") == dim && dm.contains("value") && dm["value"].is_string())
                            return dm["value"].get<std::string>();
                    return {};
                };
                for (const auto& [dim, src] : edit.linked) {
                    const std::string p = paramOf(dim), q = paramOf(src);
                    if (!p.empty() && !q.empty())
                        d.params.setExpression(p, q);
                }
            }
            // Scaled dimensions: a plain value is multiplied out; an expression is wrapped.
            for (const auto& [dim, k] : edit.scaled) {
                std::string p;
                for (const Json& dm : f->data.value("dimensions", Json::array()))
                    if (dm.value("id", "") == dim && dm.contains("value") && dm["value"].is_string())
                        p = dm["value"].get<std::string>();
                for (const Json& tx : f->data.value("texts", Json::array()))   // a text's height
                    if (tx.value("id", "") == dim && tx.contains("height") && tx["height"].is_string())
                        p = tx["height"].get<std::string>();
                const Parameter* param = p.empty() ? nullptr : d.params.find(p);
                if (!param || param->owner != f->id)
                    continue;   // a user parameter (or one shared): leave it
                const std::string e = param->expression;
                static const std::regex plain(R"(^\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*(mm)?\s*$)");
                std::smatch mt;
                std::ostringstream os;
                os.precision(12);
                if (std::regex_match(e, mt, plain))
                    os << std::stod(mt[1].str()) * k << " mm";
                else
                    os << "(" << e << ") * " << k;
                d.params.setExpression(p, os.str());
            }
            std::vector<cc::sketch::DragTarget> drag;
            for (const Json& t : args.value("drag", Json::array())) {
                const Json& to = t.at("to");
                // ({"curve": a circle, "to"}: its rim dragged there, its size following)
                drag.push_back({(t.contains("curve") ? t.at("curve") : t.at("point")).get<std::string>(), to.at(0).get<double>(),
                                to.at(1).get<double>()});
            }
            const Json bound = f->data;
            const ParameterValues values = d.params.evaluate();
            const features::SketchSolveReport rep = features::solveSketchEdit(
                f->data, evalWith(values), edit.added, drag, args.value("redundant", "driven") != "error", failedBefore,
                projector ? &projector : nullptr, edit.inferred, args.contains("values"));
            if (!rep.madeDriven.empty())
                bindDimensions(d, *f, &bound);   // their parameters go
            // What each projection gives now, kept: its curves keep their ids when the model before the sketch changes.
            if (projector && f->data.contains("projections") && f->data["projections"].is_array())
                for (Json& pj : f->data["projections"])
                    if (pj.is_object() && !pj.contains("curves"))
                        try {
                            pj["made"] = features::madeOf(projector(pj));
                        } catch (const std::exception&) {
                        }
            d.features[i] = f;
            checkExpressions(d, *f);

            result["id"] = f->id;
            result["ids"] = edit.ids;
            result["ok"] = rep.result.ok;
            result["dof"] = rep.result.dof;
            result["free_points"] = rep.result.freePoints;
            result["free_curves"] = rep.result.freeCurves;
            result["failed"] = rep.result.failed;
            result["made_driven"] = rep.madeDriven;
            // Added but adding nothing (kept, drawn dimmed), with what each follows from; inferred
            // ones left out.
            result["redundant"] = rep.redundant;
            Json implied = Json::object();
            for (const auto& id : rep.redundant)
                if (auto it = rep.result.impliedBy.find(id); it != rep.result.impliedBy.end())
                    implied[id] = it->second;
            result["implied_by"] = implied;
            result["dropped"] = rep.dropped;
            result["made"] = edit.made;
            Json params = Json::object();
            for (const Json& dm : f->data.value("dimensions", Json::array()))
                if (std::find(edit.added.begin(), edit.added.end(), dm.value("id", "")) != edit.added.end() &&
                    dm.contains("value"))
                    params[dm["id"].get<std::string>()] = dm["value"];
            result["params"] = params;
            label = args.value("label", "Edit " + f->name);
        } else if (op == "appearance.set") {
            // (cc/doc/Definition.h)
            const bool clear = !args.contains("color") || args["color"].is_null();
            Appearance look;
            if (!clear) {
                if (!args["color"].is_string())
                    throw OpError("'color': \"#rrggbb\", or null for the default");
                look.color = args["color"].get<std::string>();
                const bool hex = look.color.size() == 7 && look.color[0] == '#' &&
                                 std::all_of(look.color.begin() + 1, look.color.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
                if (!hex)
                    throw OpError("'color': \"#rrggbb\" (got '" + look.color + "')");
                look.name = args.value("name", "");
                look.surface = validateSurface(args.value("surface", Json::object()));
            }
            const Json bodies = args.value("bodies", Json::array()), faces = args.value("faces", Json::array());
            if (bodies.empty() && faces.empty())
                throw OpError("'bodies' or 'faces': what it's for");
            if (!bodies.is_array() || !faces.is_array())
                throw OpError("'bodies' and 'faces' are lists");
            auto state = shownState();
            // A body the model as shown doesn't have yet (its feature just added, its rebuild not in: an insert colours its
            // bodies right after adding them, and a second part inserted while the first one's rebuild ran was refused, "no
            // body 'f2.b0'"): the model as it is now.
            for (const Json& b : bodies)
                if (b.is_string() && !state->body(b.get<std::string>())) {
                    state = stateBefore(m_def->features.size());
                    break;
                }
            for (const Json& b : bodies) {
                const std::string id = b.is_string() ? b.get<std::string>() : std::string();
                if (!state->body(id))
                    throw OpError("'bodies': no body '" + id + "'");
                if (!clear && look.surface.contains("skin")) validateSkin(*state->body(id), look.surface["skin"]);
                if (clear)
                    d.bodyAppearance.erase(id);
                else
                    d.bodyAppearance[id] = look;
                if (args.value("clear_faces", false))
                    std::erase_if(d.faceAppearance, [&](const FaceAppearance& a) { return resolveReference(*state, a.face).body == id; });
            }
            // A face already with a look gets this one in its place.
            if (!faces.empty() && look.surface.contains("skin")) throw OpError("a skin applies to an entire body");
            for (const Json& raw : faces) {
                Json holder{{"face", raw}};
                try {
                    bindReferences(holder, *state);
                } catch (const std::runtime_error& e) {
                    throw OpError(std::string("'faces': ") + e.what());
                }
                const Resolved at = resolveReference(*state, holder["face"]);
                if (at.body.empty() || at.topo.empty() || at.kind != RefKind::Face)
                    throw OpError("'faces': a face");
                d.faceAppearance.erase(std::remove_if(d.faceAppearance.begin(), d.faceAppearance.end(), [&](const FaceAppearance& f) {
                                           const Resolved o = resolveReference(*state, f.face);
                                           return o.body == at.body && o.topo == at.topo;
                                       }), d.faceAppearance.end());
                if (!clear)
                    d.faceAppearance.push_back({holder["face"], look});
            }
            label = "Appearance";
        } else if (op == "contact.set") {
            d.contactEnabled = args.value("enabled", true);
            d.contactOccurrences.clear();
            for (const Json& p : args.value("occurrences", Json::array()))
                d.contactOccurrences.push_back(p.get<std::string>());
            label = d.contactEnabled ? "Enable Contact Sets" : "Disable Contact Sets";
        } else if (op == "selection_set.add") {
            const std::string name = argString(args, "name");
            if (name.empty())
                throw OpError("a selection set needs a name");
            const auto state = shownState();
            Json holder{{"items", args.value("items", Json::array())}};
            if (holder["items"].empty())
                throw OpError("'items': what it holds");
            Json kept = Json::array();
            for (const Json& raw : holder["items"]) {
                if (raw.is_string()) {
                    std::string body, path;
                    splitObjectId(raw.get<std::string>(), body, path);
                    if (!state->body(body))
                        throw OpError("'items': no body '" + body + "'");
                    kept.push_back(raw);
                    continue;
                }
                Json one{{"face", raw}};
                try {
                    bindReferences(one, *state);
                } catch (const std::runtime_error& e) {
                    throw OpError(std::string("'items': ") + e.what());
                }
                kept.push_back(one["face"]);
            }
            auto it = std::find_if(d.selectionSets.begin(), d.selectionSets.end(), [&](const auto& s) { return s.name == name; });
            if (it != d.selectionSets.end())
                it->items = kept;
            else
                d.selectionSets.push_back({name, kept});
            label = "Selection set " + name;
        } else if (op == "selection_set.delete") {
            const std::string name = argString(args, "name");
            auto it = std::find_if(d.selectionSets.begin(), d.selectionSets.end(), [&](const auto& s) { return s.name == name; });
            if (it == d.selectionSets.end())
                throw OpError("no selection set '" + name + "'");
            d.selectionSets.erase(it);
            label = "Delete selection set " + name;
        } else if (op == "material.set") {
            // (cc/doc/Materials.h)
            const bool clear = !args.contains("name") || args["name"].is_null();
            std::string name;
            if (!clear) {
                name = argString(args, "name");
                if (!findMaterial(d, name))
                    throw OpError("no material '" + name + "'");
            }
            const Json bodies = args.value("bodies", Json::array());
            if (bodies.empty())
                throw OpError("'bodies': what it's for");
            auto state = shownState();
            // A body the model as shown doesn't have yet (its feature just added, its rebuild not in: an insert colours its
            // bodies right after adding them, and a second part inserted while the first one's rebuild ran was refused, "no
            // body 'f2.b0'"): the model as it is now.
            for (const Json& b : bodies)
                if (b.is_string() && !state->body(b.get<std::string>())) {
                    state = stateBefore(m_def->features.size());
                    break;
                }
            for (const Json& b : bodies) {
                const std::string id = b.is_string() ? b.get<std::string>() : std::string();
                if (!state->body(id))
                    throw OpError("'bodies': no body '" + id + "'");
                if (clear) {
                    d.bodyMaterial.erase(id);
                } else {
                    d.bodyMaterial[id] = name;
                    // "appearance": true (Fusion's Physical Material): the body takes the material's look, its own
                    // appearance dropped (faces painted on their own keep theirs). Without it (older journals), kept.
                    if (args.value("appearance", false))
                        d.bodyAppearance.erase(id);
                }
            }
            label = clear ? std::string("Remove material") : "Material " + name;
        } else if (op == "material.define") {
            const std::string name = argString(args, "name");
            if (name.empty())
                throw OpError("a material needs a name");
            if (!args.contains("density") || !args["density"].is_number() || !(args["density"].get<double>() > 0))
                throw OpError("'density': above zero, in g/cm3");
            std::string color = args.value("color", std::string("#b3b8bf"));
            const bool hex = color.size() == 7 && color[0] == '#' &&
                             std::all_of(color.begin() + 1, color.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
            if (!hex)
                throw OpError("'color': \"#rrggbb\" (got '" + color + "')");
            Material m{name, args["density"].get<double>(), color};
            m.surface = validateSurface(args.value("surface", Json::object()));
            if (m.surface.contains("skin")) throw OpError("a body skin cannot be a reusable physical material");
            auto it = std::find_if(d.customMaterials.begin(), d.customMaterials.end(), [&](const Material& o) { return o.name == name; });
            if (it != d.customMaterials.end())
                *it = m;
            else
                d.customMaterials.push_back(m);
            label = "Define material " + name;
        } else if (op == "material.undefine") {
            const std::string name = argString(args, "name");
            for (const auto& [body, used] : d.bodyMaterial)
                if (used == name)
                    throw OpError(name + " is in use: take it off its bodies first");
            auto it = std::find_if(d.customMaterials.begin(), d.customMaterials.end(), [&](const Material& o) { return o.name == name; });
            if (it == d.customMaterials.end())
                throw OpError("no material of your own called '" + name + "'");
            d.customMaterials.erase(it);
            label = "Remove material " + name;
        } else if (op == "section.add" || op == "section.edit") {
            // (cc/doc/Section.h)
            SectionAnalysis* s = nullptr;
            SectionAnalysis fresh;
            if (op == "section.add") {
                s = &fresh;
                fresh.id = "section" + std::to_string(++d.sectionCounter);
                fresh.name = "Section" + std::to_string(d.sectionCounter);
                if (!args.contains("plane") && !args.contains("planes"))
                    throw OpError("missing 'plane' (a zonal section: 'planes')");
            } else {
                const std::string which = argString(args, "section");
                for (SectionAnalysis& x : d.sections)
                    if (x.id == which || x.name == which)
                        s = &x;
                if (!s)
                    throw OpError("no section '" + which + "'");
            }
            // A plane as given, as it's kept: a feature by its id, a face as a persistent reference.
            std::shared_ptr<const ModelState> before;
            const auto bindPlane = [&](const Json& given, const std::string& field) {
                Json holder{{"plane", given}};
                if (holder["plane"].is_string()) {
                    const auto idx = d.indexOf(holder["plane"].get<std::string>());
                    if (idx)
                        holder["plane"] = d.features[*idx]->id;
                }
                if (holder["plane"].is_object()) {
                    if (!before)
                        before = shownState();
                    try {
                        bindReferences(holder, *before);
                    } catch (const std::runtime_error& e) {
                        throw OpError("'" + field + "': " + e.what());
                    }
                    if (!sectionPlane(*before, holder["plane"], 0, false))
                        throw OpError("'" + field + "': a plane or a flat face");
                } else if (holder["plane"].is_string()) {
                    const std::string name = holder["plane"].get<std::string>();
                    gp_Ax3 frame;
                    const auto idx = d.indexOf(name);
                    if (!standardPlane(name, frame) && !(idx && d.features[*idx]->type == "plane"))
                        throw OpError("'" + field + "': a plane or a flat face (got '" + name + "')");
                } else {
                    throw OpError("'" + field + "': a plane or a flat face");
                }
                return holder["plane"];
            };
            const bool wasZonal = op == "section.edit" && s->zonal();
            if (args.contains("method")) {
                const std::string method = args["method"].is_string() ? args["method"].get<std::string>() : std::string();
                if (method != "planar" && method != "zonal")
                    throw OpError("'method': \"planar\" or \"zonal\" (got " + args["method"].dump() + ")");
                s->method = method;
            } else if (op == "section.add" && args.contains("planes")) {
                s->method = "zonal";
            }
            const size_t planesBefore = s->planes.size();
            if (args.contains("plane"))
                s->plane = bindPlane(args["plane"], "plane");
            if (args.contains("offset")) {
                if (!args["offset"].is_number())
                    throw OpError("'offset': a number (mm)");
                s->offset = args["offset"].get<double>();
            }
            if (args.contains("flip"))
                s->flip = args["flip"].get<bool>();
            if (args.contains("planes")) {
                const Json& list = args["planes"];
                if (!list.is_array() || list.empty() || list.size() > kMaxZonalPlanes)
                    throw OpError("'planes': a list of 1 to " + std::to_string(kMaxZonalPlanes) + " planes or flat faces");
                std::vector<SectionZonePlane> planes;
                for (size_t i = 0; i < list.size(); ++i) {
                    const Json& p = list[i];
                    const std::string field = "planes[" + std::to_string(i) + "]";
                    SectionZonePlane z;
                    // {"plane": ..., "offset"?} or the plane alone (a face reference is an object too: it has no "plane").
                    if (p.is_object() && p.contains("plane")) {
                        z.plane = bindPlane(p["plane"], field);
                        if (p.contains("offset")) {
                            if (!p["offset"].is_number())
                                throw OpError("'" + field + ".offset': a number (mm)");
                            z.offset = p["offset"].get<double>();
                        }
                    } else {
                        z.plane = bindPlane(p, field);
                    }
                    planes.push_back(std::move(z));
                }
                if (planes.size() != s->planes.size()) {
                    std::vector<std::string> fit;
                    for (const std::string& z : s->removed)
                        if (z.size() == planes.size())
                            fit.push_back(z);
                    s->removed = std::move(fit);
                }
                s->planes = std::move(planes);
            }
            if (s->zonal() && s->planes.empty() && !s->plane.is_null())
                s->planes.push_back({s->plane, s->offset});   // (a planar one turned zonal: its plane to start)
            if (args.contains("zones")) {
                const Json& list = args["zones"];
                if (!list.is_array())
                    throw OpError("'zones': a list of the zones taken away, each a '+' or '-' a plane (\"+-\")");
                std::vector<std::string> zones;
                for (const Json& z : list) {
                    const std::string text = z.is_string() ? z.get<std::string>() : std::string();
                    const bool signs = !text.empty() && text.find_first_not_of("+-") == std::string::npos;
                    if (!signs || text.size() != s->planes.size())
                        throw OpError("'zones': " + z.dump() + " isn't a zone of " + std::to_string(s->planes.size()) +
                                      " plane" + (s->planes.size() == 1 ? "" : "s") + ": a '+' or '-' a plane, in order");
                    if (std::find(zones.begin(), zones.end(), text) == zones.end())
                        zones.push_back(text);
                }
                s->removed = std::move(zones);
            }
            if (s->zonal()) {
                if (s->planes.empty())
                    throw OpError("missing 'planes': a zonal section needs a plane or more");
                // New planes (or newly zonal) and no zones said: the one on every normal's side goes.
                const bool replanned = !wasZonal || s->planes.size() != planesBefore;
                if (replanned && s->removed.empty() && !args.contains("zones"))
                    s->removed.push_back(std::string(s->planes.size(), '+'));
                // Read by what knows only planar sections: the first plane.
                s->plane = s->planes.front().plane;
                s->offset = s->planes.front().offset;
                s->flip = false;
            } else if (s->plane.is_null()) {
                if (!s->planes.empty()) {
                    s->plane = s->planes.front().plane;   // (a zonal one turned planar: its first plane)
                    s->offset = s->planes.front().offset;
                }
                if (s->plane.is_null())
                    throw OpError("missing 'plane'");
            }
            if (args.contains("name")) {
                const std::string name = args["name"].get<std::string>();
                if (name.empty())
                    throw OpError("a section's name can't be empty");
                for (const SectionAnalysis& x : d.sections)
                    if (x.name == name && x.id != s->id)
                        throw OpError("a section named '" + name + "' already exists");
                s->name = name;
            }
            result["id"] = s->id;
            result["name"] = s->name;
            label = op == "section.add" ? "Section Analysis" : "Edit " + s->name;
            if (op == "section.add")
                d.sections.push_back(std::move(fresh));
        } else if (op == "section.delete") {
            const std::string which = argString(args, "section");
            const auto it = std::find_if(d.sections.begin(), d.sections.end(),
                                         [&](const SectionAnalysis& x) { return x.id == which || x.name == which; });
            if (it == d.sections.end())
                throw OpError("no section '" + which + "'");
            label = "Delete " + it->name;
            d.sections.erase(it);
        } else if (op == "body.opacity") {
            const std::string body = argString(args, "body");
            if (!args.contains("opacity") || !args["opacity"].is_number())
                throw OpError("missing 'opacity' (0 to 1)");
            const double v = args["opacity"].get<double>();
            if (v < 0.0 || v > 1.0)
                throw OpError("opacity must be between 0 and 1");
            if (v >= 1.0)
                d.bodyOpacity.erase(body);
            else
                d.bodyOpacity[body] = v;
            label = "Change opacity";
        } else if (op == "datum.extent") {
            // How big a construction plane ([u0, u1, v0, v1]) or axis ([t0, t1]) is drawn.
            const size_t i = featureIndex(d, args);
            const FeatureDef& f = *d.features[i];
            if (f.type != "plane" && f.type != "axis")
                throw OpError(f.name + " isn't a construction plane or axis");
            if (!args.contains("extent") || !args["extent"].is_array())
                throw OpError("missing 'extent'");
            std::vector<double> e;
            for (const Json& v : args["extent"])
                e.push_back(v.get<double>());
            if (e.size() != (f.type == "plane" ? 4u : 2u))
                throw OpError(f.type == "plane" ? "a plane's extent is [u0, u1, v0, v1]" : "an axis' extent is [t0, t1]");
            if (e[1] <= e[0] || (e.size() == 4 && e[3] <= e[2]))
                throw OpError("an extent runs from its low end to its high end");
            d.datumExtents[f.id] = e;
            label = "Resize " + f.name;
        } else if (op == "folder.create") {
            // A browser folder: {kind: bodies | sketches | components, name?, parent?}.
            const std::string kind = argString(args, "kind");
            if (kind != "bodies" && kind != "sketches" && kind != "components")
                throw OpError("a folder's kind is bodies, sketches or components, not '" + kind + "'");
            BrowserFolder f;
            f.kind = kind;
            if (const std::string parent = args.value("parent", std::string()); !parent.empty()) {
                const BrowserFolder* p = d.folder(parent);
                if (!p)
                    throw OpError("no folder '" + parent + "'");
                if (p->kind != kind)
                    throw OpError("folder '" + p->name + "' holds " + p->kind + ", not " + kind);
                f.parent = p->id;
            }
            f.id = "folder" + std::to_string(++d.folderCounter);
            f.name = args.value("name", std::string());
            if (f.name.empty()) {
                for (int n = 1;; ++n) {
                    f.name = "Folder" + std::to_string(n);
                    if (std::none_of(d.folders.begin(), d.folders.end(), [&](const BrowserFolder& o) { return o.name == f.name; }))
                        break;
                }
            }
            d.folders.push_back(f);
            result["id"] = f.id;
            result["name"] = f.name;
            label = "New folder " + f.name;
        } else if (op == "folder.rename") {
            const std::string which = argString(args, "folder"), name = argString(args, "name");
            const BrowserFolder* f = d.folder(which);
            if (!f)
                throw OpError("no folder '" + which + "'");
            if (name.empty())
                throw OpError("a folder name can't be empty");
            const_cast<BrowserFolder*>(f)->name = name;
            label = "Rename folder to " + name;
        } else if (op == "folder.delete") {
            // The folder goes; what it held moves up a level (nothing is deleted with it).
            const std::string which = argString(args, "folder");
            const BrowserFolder* f = d.folder(which);
            if (!f)
                throw OpError("no folder '" + which + "'");
            const std::string id = f->id, parent = f->parent, name = f->name;
            for (BrowserFolder& o : d.folders)
                if (o.parent == id)
                    o.parent = parent;
            for (auto it = d.folderOf.begin(); it != d.folderOf.end();) {
                if (it->second == id && parent.empty()) {
                    it = d.folderOf.erase(it);
                    continue;
                }
                if (it->second == id)
                    it->second = parent;
                ++it;
            }
            d.folders.erase(std::remove_if(d.folders.begin(), d.folders.end(), [&](const BrowserFolder& o) { return o.id == id; }),
                            d.folders.end());
            label = "Delete folder " + name;
        } else if (op == "folder.move") {
            // {items: ["body:<id>" | "sketch:<id>" | "folder:<id>", ...], folder: id | name | "" (the top)}
            if (!args.contains("items") || !args["items"].is_array())
                throw OpError("missing 'items' (body:<id>, sketch:<id> or folder:<id> keys)");
            std::string target;
            const BrowserFolder* to = nullptr;
            if (args.contains("folder") && args["folder"].is_string() && !args["folder"].get<std::string>().empty()) {
                to = d.folder(args["folder"].get<std::string>());
                if (!to)
                    throw OpError("no folder '" + args["folder"].get<std::string>() + "'");
                target = to->id;
            }
            for (const Json& item : args["items"]) {
                const std::string key = item.get<std::string>();
                const std::string kind = key.substr(0, key.find(':'));
                const std::string rest = key.find(':') == std::string::npos ? "" : key.substr(key.find(':') + 1);
                if (kind == "folder") {
                    const BrowserFolder* f = d.folder(rest);
                    if (!f)
                        throw OpError("no folder '" + rest + "'");
                    if (to && to->kind != f->kind)
                        throw OpError("folder '" + to->name + "' holds " + to->kind + ", not " + f->kind);
                    // Not into itself or one of its own folders.
                    for (const BrowserFolder* a = to; a; a = a->parent.empty() ? nullptr : d.folder(a->parent))
                        if (a->id == f->id)
                            throw OpError("folder '" + f->name + "' can't go inside itself");
                    const_cast<BrowserFolder*>(f)->parent = target;
                } else if (kind == "body" || kind == "sketch") {
                    if (to && (kind == "sketch") != (to->kind == "sketches"))
                        throw OpError("folder '" + to->name + "' holds " + to->kind);
                    if (target.empty())
                        d.folderOf.erase(key);
                    else
                        d.folderOf[key] = target;
                } else {
                    throw OpError("can't file '" + key + "' in a folder (body:<id>, sketch:<id> or folder:<id>)");
                }
            }
            label = to ? "Move to " + to->name : std::string("Move out of folder");
        } else if (op == "design.extra") {
            // What a tool keeps with the design that is no feature's: {key, value} (null removes it). Nothing rebuilds.
            const std::string key = argString(args, "key");
            if (key.empty())
                throw OpError("missing 'key'");
            if (key == "design_checks" && args.contains("value") && !args["value"].is_null())
                validateDesignChecks(args["value"]);
            if (!args.contains("value") || args["value"].is_null())
                d.extras.erase(key);
            else
                d.extras[key] = args["value"];
            label = args.value("label", std::string("Change ") + key);
        } else if (op == "doc.rename") {
            d.name = argString(args, "name");
            label = "Rename design";
        } else if (op.rfind("component.", 0) == 0 || op.rfind("occurrence.", 0) == 0 || op.rfind("assembly.", 0) == 0 ||
                   op.rfind("joint.", 0) == 0 || op.rfind("pose.", 0) == 0) {
            // Placing things doesn't wait for the regeneration; what reads the model does.
            RegenResultPtr last;
            if (op == "component.from_bodies" || op == "occurrence.ground" || op == "joint.drive" || op == "joint.lock")
                last = this->result(true);
            if (op == "joint.lock" && !args.contains("values") && last && last->assembly) {
                // Freeze only this joint, at its current live values, without committing any unrelated pending moves.
                Json pending = Json::object();
                if (m_liveGeneration == m_generation && liveFor(last->assembly.get()))
                    pending = m_live->pending();
                const auto f = d.feature(args.value("joint", std::string()));
                const Json snapshot = assemblySnapshot(*last->assembly, pending);
                args["values"] = Json::object();
                if (f)
                    for (const auto& joint : last->assembly->joints)
                        if (joint.feature == f->id && snapshot["values"].contains(joint.key))
                            args["values"][joint.key] = snapshot["values"][joint.key];
            }
            if (op == "pose.save" && !args.contains("poses")) {
                // Where everything stands now: the solve, and moves not captured over it (kept in the pose, not settled).
                last = this->result(true);
                if (!last || !last->assembly)
                    throw OpError("'poses': nothing placed to keep (an assembly's occurrences)");
                Json pending = Json::object();
                if (m_liveGeneration == m_generation && liveFor(last->assembly.get()))
                    pending = m_live->pending();
                const Json snap = assemblySnapshot(*last->assembly, pending);
                args["poses"] = snap["poses"];
                args["values"] = snap["values"];
            }
            Json travelled;
            if (op == "pose.activate" && !args.contains("reached")) {
                // Through the joints, from where everything stands now (moves not captured included: the pose replaces them),
                // as the mechanism would move there; what it moved is written as it came out (journaled with the op).
                last = this->result(true);
                const std::string name = args.value("name", std::string());
                const auto it = std::find_if(d.namedPoses.begin(), d.namedPoses.end(), [&](const NamedPose& p) { return p.name == name; });
                if (last && last->assembly && it != d.namedPoses.end()) {
                    const bool live = m_liveGeneration == m_generation && liveFor(last->assembly.get());
                    LiveAssembly scratch = live ? LiveAssembly(last->assembly, m_live->solver()) : LiveAssembly(last->assembly);
                    if (last->definition && last->definition->contactEnabled)   // (parts that stop at each other stop there too)
                        scratch.enableContact(*last, last->definition->contactOccurrences);
                    travelled = scratch.goToPose(*it);
                    // (Every joint's values, not only those that changed: a stored value the last solve didn't keep, a loop closed
                    // from values that didn't close it, would otherwise be solved from again.)
                    Json reached = scratch.pending();
                    Json values = Json::object();
                    const Assembly& sa = scratch.assembly();
                    for (size_t j = 0; j < sa.joints.size(); ++j) {
                        const int n = cc::assembly::dofCount(sa.model.joints[j].type);
                        if (n <= 0)
                            continue;
                        std::vector<double> q(static_cast<size_t>(n));
                        for (int k = 0; k < n; ++k)
                            q[size_t(k)] = scratch.solver().value(int(j), k);
                        values[sa.joints[j].key] = std::move(q);
                    }
                    reached["values"] = std::move(values);
                    args["reached"] = std::move(reached);
                    args["missing"] = travelled["missing"];
                }
            }
            if (!applyAssemblyOp(op, args, d, result, label, last ? last->assembly.get() : nullptr,
                                 last ? last->finalState.get() : nullptr))
                throw OpError("unknown op '" + std::string(op) + "'");
            for (const char* k : {"ok", "limited", "message"})
                if (travelled.is_object() && travelled.contains(k))
                    result[k] = travelled[k];
        } else {
            throw OpError("unknown op '" + std::string(op) + "'");
        }
    } catch (const ParameterError& e) {
        throw OpError(e.what());
    } catch (const FeatureError& e) {
        throw OpError(e.what(), e.related);
    } catch (const Json::exception& e) {
        throw OpError(std::string("bad arguments: ") + e.what());
    }

    opMark("op");
    if (op.rfind("config.", 0) != 0)
        syncActiveConfiguration(d);
    if (!d.timelineGroups.empty())
        normalizeGroups(d);
    opMark("configurations");
    if (m_capture) {
        *m_capture = std::move(d);
        return result;
    }
    // Tendon reference capture is view metadata at the current live pose. Undo
    // it before undoing the pending drag, as for locking a joint where it stands.
    const bool liveMetadata = op == "design.extra" && args.value("key", std::string()) == "cleancad.tendon";
    commitDefinition(std::move(d), std::move(label), op == "joint.lock" || liveMetadata ? this->result(true) : RegenResultPtr{});
    return result;
}

// ---- Undo / transactions ---------------------------------------------------------------

bool Document::undo()
{
    requireWritable();
    if (elsewhere())
        return onMain([&] { return undo(); }, "undo");
    if (m_txDepth > 0)
        throw OpError("finish the transaction before undoing");
    if (!m_undo.empty() && m_undo.back().live && (!m_live || m_liveGeneration != m_generation))
        assembly();   // a preceding model undo may still leave its old live solver here
    const bool undoLock = !m_undo.empty() && m_undo.back().live && m_live && m_live->samePosition(*m_undo.back().live);
    if (positionPending() && !undoLock) {
        // Moves not captured: the latest of them goes back (all of them when they can't be told apart).
        if (!m_live->undoStep())
            m_live->revert();
        return true;
    }
    if (m_undo.empty())
        return false;
    UndoStep s = std::move(m_undo.back());
    m_undo.pop_back();
    m_redo.push_back({m_def, s.label, s.geometry, s.live && m_live ? std::make_shared<LiveAssembly>(*m_live) : nullptr});
    setDefinition(s.def);
    ++m_generation;
    m_modified = true;
    if (s.live) {
        m_live = std::make_unique<LiveAssembly>(*s.live);
        m_liveGeneration = m_generation;
        m_liveCarried = true;
    }
    requestRegen(std::move(s.geometry));
    writeJournal({{"op", "undo"}});
    return true;
}

bool Document::redo()
{
    requireWritable();
    if (elsewhere())
        return onMain([&] { return redo(); }, "redo");
    if (m_txDepth > 0)
        throw OpError("finish the transaction before redoing");
    if (m_redo.empty())
        return false;
    if (m_redo.back().live && (!m_live || m_liveGeneration != m_generation))
        assembly();
    if (!m_redo.back().live)
        settlePosition("redo");
    UndoStep s = std::move(m_redo.back());
    m_redo.pop_back();
    m_undo.push_back({m_def, s.label, s.geometry, s.live && m_live ? std::make_shared<LiveAssembly>(*m_live) : nullptr});
    setDefinition(s.def);
    ++m_generation;
    m_modified = true;
    if (s.live) {
        m_live = std::make_unique<LiveAssembly>(*s.live);
        m_liveGeneration = m_generation;
        m_liveCarried = true;
    }
    requestRegen(std::move(s.geometry));
    writeJournal({{"op", "redo"}});
    return true;
}

bool Document::canUndo() const
{
    if (elsewhere())
        return onMain([&] { return canUndo(); }, "undo state");
    return !m_undo.empty() || positionPending();
}

bool Document::canRedo() const
{
    if (elsewhere())
        return onMain([&] { return canRedo(); }, "undo state");
    return !m_redo.empty();
}

size_t Document::undoDepth() const
{
    if (elsewhere())
        return onMain([&] { return undoDepth(); }, "undo state");
    return m_undo.size();
}

std::string Document::undoLabel() const
{
    if (elsewhere())
        return onMain([&] { return undoLabel(); }, "undo state");
    if (!m_undo.empty() && m_undo.back().live && m_live && m_live->samePosition(*m_undo.back().live))
        return m_undo.back().label;
    if (positionPending())
        return "Move (not captured)";
    return m_undo.empty() ? std::string() : m_undo.back().label;
}

std::string Document::redoLabel() const
{
    if (elsewhere())
        return onMain([&] { return redoLabel(); }, "undo state");
    return m_redo.empty() ? std::string() : m_redo.back().label;
}

bool Document::inTransaction() const
{
    if (elsewhere())
        return onMain([&] { return inTransaction(); }, "transaction state");
    return m_txDepth > 0;
}

void Document::beginTransaction(std::string label)
{
    requireWritable();
    if (elsewhere())
        return onMain([&] { beginTransaction(std::move(label)); }, "transaction");
    if (m_txDepth == 0)
        settlePosition("transaction");   // (before it: a capture is its own undo step)
    if (m_txDepth++ == 0) {
        m_txStart = m_def;
        m_txLabel = label;
        m_txOnlyLocks = true;
        m_txGeometry.reset();
        m_txLive.reset();
    }
    writeJournal({{"op", "tx.begin"}, {"label", label}});
}

void Document::commitTransaction()
{
    requireWritable();
    if (elsewhere())
        return onMain([&] { commitTransaction(); }, "transaction");
    if (m_txDepth == 0)
        throw OpError("no transaction to commit");
    if (--m_txDepth == 0 && m_def != m_txStart) {
        if (!m_replaying) rememberCheckpoint(m_txStart, m_txLabel);
        m_undo.push_back({m_txStart, m_txLabel, m_txGeometry, m_txLive});
        if (m_undo.size() > kMaxUndo)
            m_undo.erase(m_undo.begin());
        m_txStart.reset();
        m_txGeometry.reset();
        m_txLive.reset();
    }
    writeJournal({{"op", "tx.commit"}});
}

void Document::abortTransaction()
{
    requireWritable();
    if (elsewhere())
        return onMain([&] { abortTransaction(); }, "transaction");
    if (m_txDepth == 0)
        throw OpError("no transaction to abort");
    m_txDepth = 0;
    if (m_def != m_txStart) {
        setDefinition(m_txStart);
        ++m_generation;
        if (m_txLive) {
            m_live = std::make_unique<LiveAssembly>(*m_txLive);
            m_liveGeneration = m_generation;
            m_liveCarried = true;
        }
        requestRegen(std::move(m_txGeometry));
    }
    m_txStart.reset();
    m_txGeometry.reset();
    m_txLive.reset();
    writeJournal({{"op", "tx.abort"}});
}

// ---- Files -----------------------------------------------------------------------------

std::string Document::readDesignText(const fs::path& path)
{
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_file(&zip, path.string().c_str(), 0))
        throw OpError("can't open " + path.string() + " (not a CleanCAD design?)");
    size_t size = 0;
    void* data = mz_zip_reader_extract_file_to_heap(&zip, "design.json", &size, 0);
    mz_zip_reader_end(&zip);
    if (!data)
        throw OpError(path.string() + " has no design.json");
    std::string text(static_cast<const char*>(data), size);
    mz_free(data);
    return text;
}

void Document::writeDesignText(const fs::path& path, const std::string& json, const std::string* built,
                               const std::pair<std::string, std::string>* state)
{
    const auto level = [](const std::string& s, bool text) -> mz_uint {
        if (s.size() <= (4u << 20))
            return mz_uint(MZ_DEFAULT_COMPRESSION);
        return text ? mz_uint(MZ_NO_COMPRESSION) : mz_uint(MZ_BEST_SPEED);
    };
    const fs::path tmp = path.string() + ".tmp";
    {
        mz_zip_archive zip{};
        if (!mz_zip_writer_init_file(&zip, tmp.string().c_str(), 0))
            throw OpError("can't write " + tmp.string());
        // A definition-only archive is source in a Git project. Use a fixed local DOS date so saving
        // the same definition on a different day (or in another time zone) produces the same bytes.
        std::tm date{};
        date.tm_year = 100; date.tm_mday = 1; date.tm_isdst = -1;
        auto stamp = std::mktime(&date);
        const bool ok = mz_zip_writer_add_mem_ex_v2(&zip, "design.json", json.data(), json.size(), nullptr, 0, level(json, true),
                                                     0, 0, built || state ? nullptr : &stamp, nullptr, 0, nullptr, 0) &&
                        (!built || mz_zip_writer_add_mem(&zip, "built.json", built->data(), built->size(), level(*built, true))) &&
                        (!state || (mz_zip_writer_add_mem(&zip, "state.json", state->first.data(), state->first.size(),
                                                          level(state->first, true)) &&
                                    mz_zip_writer_add_mem(&zip, "state.bin", state->second.data(), state->second.size(),
                                                          level(state->second, false)))) &&
                        mz_zip_writer_finalize_archive(&zip);
        mz_zip_writer_end(&zip);
        if (!ok) {
            std::error_code ec;
            fs::remove(tmp, ec);
            throw OpError("writing " + path.string() + " failed");
        }
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);   // atomic replace: a crash mid-save never leaves half a file
#ifdef _WIN32
    // A reference scan (or an indexer) can still have the old file open when the background save reaches the rename.
    // A short, bounded retry keeps a fast Update from silently leaving its sub-assembly file out of date. Never remove
    // the old file to get past the lock; permanent errors still fail with the original intact. Pump if saving in the UI.
    if (ec == std::errc::permission_denied || ec.value() == 32 || ec.value() == 33)
        Regenerator::pumped([&] {
            for (int attempt = 0; attempt < 10 &&
                 (ec == std::errc::permission_denied || ec.value() == 32 || ec.value() == 33); ++attempt) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                fs::rename(tmp, path, ec);
            }
        }, "save: waiting for a file reader");
#endif
    if (ec)
        throw OpError("can't replace " + path.string() + ": " + ec.message());
}

namespace {
std::string saveText(const Document& doc, const fs::path& path, bool& gitProject)
{
    auto json = doc.definition()->toJson();
    const auto root = gitProjectRoot(path);
    gitProject = !root.empty();
    if (gitProject) projectLinks(json, doc.path(), path, root);
    return json.dump(1);
}
}

void Document::save(const fs::path& path)
{
    requireWritable();
    if (elsewhere()) {
        reserveAgentDocument(*this, path);
        result(true);   // wait on the script thread, before carrying the file operation to the window
        return onMain([&] { save(path); }, "save");
    }
    reserveAgentDocument(*this, path);
    const std::string ext = path.extension().string();
    if (m_def->isAssembly() && ext == ".ccd")
        throw OpError("an assembly is saved as .cca (.ccd is a part's)");
    if (!m_def->isAssembly() && ext == ".cca")
        throw OpError("a part is saved as .ccd (.cca is an assembly's)");
    if (m_txDepth == 0 && !m_settling)
        if (!capturePosition().empty())   // (moves not captured go into the file as they're seen: Fusion's save keeps them, a Position)
            result(true);                 // (its rebuild finds everything cached: waited for, so the file keeps what it built)
    if (m_geometryDeferred) {
        result(true);
        ++m_generation;
        requestRegen();
        result(true);   // Lock itself builds nothing; save resolves any projection following the captured position.
    }
    // Native/UI callers need the same guarantee as Python: saving just after an edit must keep its built state, rather
    // than leaving every later open/insert/update to build this part from scratch. Also flushes a script's batch.
    const RegenResultPtr saving = result(true);
    waitForPendingWrite(path);   // (being written in the background: that first, then this over it)
    bool gitProject;
    const std::string text = saveText(*this, path, gitProject);
    // What it built goes in beside it when the latest rebuild is of this very definition (the whole timeline, nothing
    // since): inserting or deriving this file elsewhere, or updating a reference to it, then reads it instead of building
    // the design again (minutes for a big part: cc/doc/Project.h readBuilt).
    std::optional<std::string> built;
    std::optional<std::pair<std::string, std::string>> state;
    // Saved over the file it was opened from (or last saved to), that file as it was then: its built.json's blobs for the bodies
    // that are as they were (builtSnapshot).
    std::optional<SavedBase> base;
    {
        std::error_code ec;
        if (m_base && fs::equivalent(m_base->path, path, ec) && !ec && fs::last_write_time(path, ec) == m_base->time && !ec &&
            fs::file_size(path, ec) == m_base->size && !ec)
            base = m_base;
    }
    if (const RegenResultPtr r = saving; !gitProject && r && r->definition == m_def && r->finalState) {
        Regenerator::pumped([&] {
            try {
                const auto b0 = std::chrono::steady_clock::now();
                RegenResultPtr then;
                std::optional<Json> thenBuilt;
                if (base) {
                    then = base->result;
                    if (!then && base->definition)   // (opened, not saved since: its kept state, as the file has it, nothing built)
                        then = regenerate(base->definition, 0, m_regen->cache(), nullptr, false);
                    if (then)
                        thenBuilt = readBuilt(path);
                }
                built = builtSnapshot(*r, text, then.get(), thenBuilt && thenBuilt->contains("bodies") ? &(*thenBuilt)["bodies"] : nullptr).dump();
                if (std::getenv("CLEANCAD_TIMING"))
                    spdlog::info("TIMING save {}: built.json {:.0f} ms", path.filename().string(),
                                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - b0).count());
            } catch (const std::exception& e) {
                spdlog::warn("save: the built bodies weren't kept with {}: {}", path.string(), e.what());
            }
            // And the whole built state, so opening it builds nothing (cc/doc/StateFile.h).
            const auto s0 = std::chrono::steady_clock::now();
            if (auto s = writeState(*r))
                state = std::make_pair(std::move(s->json), std::move(s->shapes));
            if (std::getenv("CLEANCAD_TIMING"))
                spdlog::info("TIMING save {}: state {:.0f} ms", path.filename().string(),
                             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - s0).count());
        }, "save: the built state");
    }
    const auto w0 = std::chrono::steady_clock::now();
    writeDesignText(path, text, built ? &*built : nullptr, state ? &*state : nullptr);
    m_gitDefinition = m_def;
    m_gitVersion = gitProject ? designVersion(text) : std::string();
    noteFileVersion(path, text);   // (what inserts it asks its version next: known, not read back)
    noteFileLinks(path, *m_def);   // (and what it refers to: the window asks every second)
    if (std::getenv("CLEANCAD_TIMING"))
        spdlog::info("TIMING save {}: zip {:.0f} ms ({} MB)", path.filename().string(),
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - w0).count(),
                     (text.size() + (built ? built->size() : 0) + (state ? state->second.size() : 0)) >> 20);
    {
        std::lock_guard lock(m_defMutex);
        m_path = path;
    }
    {
        std::error_code ec;
        const auto time = fs::last_write_time(path, ec);
        const uintmax_t size = fs::file_size(path, ec);
        m_base.reset();
        if (!ec && built && saving && saving->definition == m_def)
            m_base = SavedBase{path, time, size, m_def, saving};
    }
    m_modified = false;
    if (m_journal)
        openJournalFile(true);   // the saved file is the new base
}

Document::BackgroundSave Document::saveInBackground(const fs::path& path, const Json* previousBodies)
{
    requireWritable();
    reserveAgentDocument(*this, path);
    const std::string ext = path.extension().string();
    if ((m_def->isAssembly() && ext == ".ccd") || (!m_def->isAssembly() && ext == ".cca") || m_mainOwned) {
        save(path);   // (refused as save refuses it; a shown design saves as ever)
        return {};
    }
    const RegenResultPtr r = result(true);
    if (!r || r->definition != m_def || !r->finalState || r->geometryDeferred) {
        save(path);
        return {};
    }
    waitForPendingWrite(path);   // (one write to a file at a time: the last one written is the last asked for)
    const auto t0 = std::chrono::steady_clock::now();
    bool gitProject;
    auto text = std::make_shared<const std::string>(saveText(*this, path, gitProject));
    // What the file holds for its bodies: the previous result (opened from it, or last saved to it) and its blobs (given, as the
    // level above holds them, else read back), so a body that didn't change keeps its blob.
    RegenResultPtr then;
    Json readBodies;
    const Json* thenBodies = previousBodies;
    {
        std::error_code ec;
        if (m_base && fs::equivalent(m_base->path, path, ec) && !ec && fs::last_write_time(path, ec) == m_base->time && !ec &&
            fs::file_size(path, ec) == m_base->size && !ec) {
            then = m_base->result;
            if (!then && m_base->definition)
                then = regenerate(m_base->definition, 0, m_regen->cache(), nullptr, false);
            if (then && !thenBodies)
                if (auto b = readBuilt(path); b && b->contains("bodies")) {
                    readBodies = std::move((*b)["bodies"]);
                    thenBodies = &readBodies;
                }
        }
    }
    auto built = std::make_shared<const Json>(builtSnapshot(*r, *text, then.get(), then ? thenBodies : nullptr));
    BackgroundSave out;
    out.version = designVersion(*text);
    {
        Json bodies = Json::array();
        for (const Json& b : (*built)["bodies"]) {
            Json c = b;
            c.erase("id");
            bodies.push_back(std::move(c));
        }
        std::error_code ec;
        const fs::path canonical = fs::weakly_canonical(path, ec);
        out.prepared = {{"source", (ec ? path : canonical).generic_string()},
                        {"version", out.version},
                        {"source_name", path.stem().string()},
                        {"bodies", std::move(bodies)}};
        if (built->contains("bbox"))
            out.prepared["bbox"] = (*built)["bbox"];
    }
    if (std::getenv("CLEANCAD_TIMING"))
        spdlog::info("TIMING save {} (in the background): handed on after {:.0f} ms", path.filename().string(),
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    // The file written after (its state, the zip): what reads it meanwhile gets this version and definition, or waits.
    beginPendingWrite(path, out.version, m_def);
    std::thread([r, text, built, path, gitProject, def = m_def] {
        const auto w0 = std::chrono::steady_clock::now();
        try {
            if (gitProject) {
                writeDesignText(path, *text);   // the parent still receives the built bodies in memory
            } else {
                const std::string builtText = built->dump();
                std::optional<std::pair<std::string, std::string>> state;
                if (auto s = writeState(*r))
                    state = std::make_pair(std::move(s->json), std::move(s->shapes));
                writeDesignText(path, *text, &builtText, state ? &*state : nullptr);
            }
            noteFileVersion(path, *text);
            noteFileLinks(path, *def);
        } catch (const std::exception& e) {
            spdlog::error("writing {} in the background failed (the file is as it was): {}", path.string(), e.what());
        }
        if (std::getenv("CLEANCAD_TIMING"))
            spdlog::info("TIMING save {} (in the background): written in {:.0f} ms", path.filename().string(),
                         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - w0).count());
        endPendingWrite(path);
    }).detach();
    {
        std::lock_guard lock(m_defMutex);
        m_path = path;
    }
    m_base.reset();
    m_modified = false;
    return out;
}

std::pair<std::string, RegenResultPtr> Document::savedGitGeometry()
{
    if (m_gitVersion.empty() || modified() || m_gitDefinition.lock() != m_def) return {};
    const auto built = result(false);
    if (!built || built->definition != m_def || !built->finalState || built->geometryDeferred ||
        built->generation != generation()) return {};
    return {m_gitVersion, built};
}

std::shared_ptr<const Definition> Document::readDefinition(const fs::path& path)
{
    waitForPendingWrite(path);   // (being written in the background: what it will be)
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_file(&zip, path.string().c_str(), 0))
        throw OpError("can't open " + path.string() + " (not a CleanCAD design?)");
    size_t size = 0;
    void* data = mz_zip_reader_extract_file_to_heap(&zip, "design.json", &size, 0);
    mz_zip_reader_end(&zip);
    if (!data)
        throw OpError(path.string() + " has no design.json");
    std::string text(static_cast<const char*>(data), size);
    mz_free(data);
    try {
        auto json = Json::parse(text);
        openProjectLinks(json, path);
        return std::make_shared<const Definition>(Definition::fromJson(json));
    } catch (const std::exception& e) {
        throw OpError("can't read " + path.string() + ": " + e.what());
    }
}

namespace {
// Where a journal's design keeps its built state while it's worked on (Document::keepStateForRecovery).
fs::path stateBesideJournal(const fs::path& journal)
{
    return fs::path(journal.string() + ".state");
}
} // namespace

namespace {
// A result's built state written to `path` (a zip of state.json and state.bin), replaced whole only once it's all there.
bool writeStateFile(const RegenResult& r, const fs::path& path)
{
    if (const char* delay = std::getenv("CLEANCAD_TEST_RECOVERY_WRITE_DELAY_MS"))
        std::this_thread::sleep_for(std::chrono::milliseconds(std::clamp(std::atoi(delay), 0, 10000)));
    const auto s = writeState(r);
    if (!s)
        return false;
    const fs::path tmp = path.string() + ".tmp";
    mz_zip_archive zip{};
    if (!mz_zip_writer_init_file(&zip, tmp.string().c_str(), 0))
        return false;
    const bool ok = mz_zip_writer_add_mem(&zip, "state.json", s->json.data(), s->json.size(), MZ_DEFAULT_COMPRESSION) &&
                    mz_zip_writer_add_mem(&zip, "state.bin", s->shapes.data(), s->shapes.size(), MZ_DEFAULT_COMPRESSION) &&
                    mz_zip_writer_finalize_archive(&zip);
    mz_zip_writer_end(&zip);
    std::error_code ec;
    if (ok)
        fs::rename(tmp, path, ec);
    else
        fs::remove(tmp, ec);
    return ok && !ec;
}
} // namespace

void Document::keepStateForRecovery(bool whenStill)
{
    requireWritable();
    if (elsewhere())
        return onMain([&] { keepStateForRecovery(whenStill); }, "keep state");
    if (m_journalPath.empty() || !m_journal)
        return;
    const RegenResultPtr r = m_regen->latest();
    if (!r || r->definition != m_def || !r->finalState ||
        (r->finalState->key == m_keptKey && m_keptWritten->load() == m_keptKey))
        return;
    if (whenStill && std::exchange(m_stillKey, r->finalState->key) != r->finalState->key)
        return;   // (changed since the last look: next time, if it's still this)
    // Coalesce while a snapshot is being written. The next timer tick takes the newest result; never queue stale states
    // or let two zip writers use the same temporary file. A failed write remains eligible for retry.
    if (m_recoveryWriting->exchange(true))
        return;
    m_keptKey = r->finalState->key;
    const fs::path path = stateBesideJournal(m_journalPath);
    // Written off this thread (a big part's is a second's work).
    try {
        std::thread([r, path, written = m_keptWritten, writing = m_recoveryWriting, key = m_keptKey] {
            try {
                if (writeStateFile(*r, path))
                    *written = key;
            } catch (const std::exception& e) {
                spdlog::warn("keeping recovery state {} failed: {}", path.string(), e.what());
            } catch (...) {
                spdlog::warn("keeping recovery state {} failed", path.string());
            }
            writing->store(false);
            writing->notify_all();
        }).detach();
    } catch (...) {
        m_recoveryWriting->store(false);
        m_recoveryWriting->notify_all();
        throw;
    }
}

void Document::keepForNextStart()
{
    requireWritable();
    if (elsewhere())
        return onMain([&] { keepForNextStart(); }, "keep for next start");
    if (m_journalPath.empty() || !m_journal)
        return;
    // Disable the periodic writer before pumping: it must not start another snapshot during this final handoff.
    std::fclose(m_journal);
    m_journal = nullptr;
    Regenerator::pumped([writing = m_recoveryWriting] { writing->wait(true); }, "finish recovery snapshot");
    // The state first (what the journal's new header will be built to), here and now unless the background write has it.
    const RegenResultPtr r = m_regen->latest();
    if (r && r->definition == m_def && r->finalState && m_keptWritten->load() != r->finalState->key)
        if (Regenerator::pumped([r, path = stateBesideJournal(m_journalPath)] { return writeStateFile(*r, path); },
                               "keep final recovery snapshot")) {
            m_keptKey = r->finalState->key;
            *m_keptWritten = m_keptKey;
        }
    // (Not built yet, a rebuild still on: the state kept last, if any, still seeds the features it's of.)
    // The journal: its header the definition as it is, through a file beside it renamed over it (a crash halfway leaves
    // the old one whole).
    const fs::path real = m_journalPath, tmp = m_journalPath.string() + ".tmp";
    m_journalPath = tmp;
    openJournalFile(true);
    if (m_journal)
        std::fclose(m_journal);
    m_journal = nullptr;
    m_journalPath = real;
    std::error_code ec;
    fs::rename(tmp, real, ec);
    if (ec) {
        fs::remove(tmp, ec);
        spdlog::warn("can't shorten the journal {}: it replays as it is next start", real.string());
    }
    m_journalPath.clear();   // (kept for next start: a close() after this mustn't take it)
}

void Document::seedFromFile(const fs::path& path)
{
    requireWritable();
    // The built state kept in the file (cc/doc/StateFile.h): the regeneration starts from it, nothing built.
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_file(&zip, path.string().c_str(), 0))
        return;
    const auto entry = [&](const char* name) {
        size_t size = 0;
        void* data = mz_zip_reader_extract_file_to_heap(&zip, name, &size, 0);
        if (!data)
            return std::optional<std::string>();
        std::string text(static_cast<const char*>(data), size);
        mz_free(data);
        return std::optional<std::string>(std::move(text));
    };
    const auto json = entry("state.json"), bin = entry("state.bin");
    mz_zip_reader_end(&zip);
    if (!json || !bin)
        return;
    const auto t0 = std::chrono::steady_clock::now();
    if (auto s = readState(*json, *bin)) {
        // Kept before keys were what they are now (StateFile.h legacyChainEnd): found by the old kind of key, the first
        // regeneration that has none of the new kind to start from works its chain out the old way once (Regen.cpp).
        if (s->legacyKey)
            m_regen->cache().seedLegacy(s->key, {s->state, std::move(s->records)});
        else
            m_regen->cache().seed(s->key, {s->state, std::move(s->records)});
        spdlog::info("{}: its built state read in {:.0f} ms (nothing to build)", path.filename().string(),
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
}

std::unique_ptr<Document> Document::open(const fs::path& path, bool tessellate)
{
    checkAgentPath(path);
    waitForPendingWrite(path);   // (being written in the background: opened once it's there)
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_file(&zip, path.string().c_str(), 0))
        throw OpError("can't open " + path.string() + " (not a CleanCAD design?)");
    size_t size = 0;
    void* data = mz_zip_reader_extract_file_to_heap(&zip, "design.json", &size, 0);
    mz_zip_reader_end(&zip);
    if (!data)
        throw OpError(path.string() + " has no design.json");
    std::string text(static_cast<const char*>(data), size);
    mz_free(data);

    auto doc = std::make_unique<Document>();
    if (tessellate)
        doc->setTessellate(true);   // (else as every design no window shows: meshed on demand)
    try {
        auto json = Json::parse(text);
        openProjectLinks(json, path);
        doc->setDefinition(std::make_shared<const Definition>(Definition::fromJson(json)));
    } catch (const std::exception& e) {
        throw OpError("can't read " + path.string() + ": " + e.what());
    }
    doc->m_path = path;   // (no other thread has it yet)
    if (!gitProjectRoot(path, false).empty()) {
        doc->m_gitDefinition = doc->m_def;
        doc->m_gitVersion = designVersion(text);
    }
    {
        std::error_code ec;
        const auto time = fs::last_write_time(path, ec);
        const uintmax_t size = fs::file_size(path, ec);
        if (!ec)
            doc->m_base = SavedBase{path, time, size, doc->m_def, nullptr};
    }
    doc->seedFromFile(path);
    ++doc->m_generation;
    doc->requestRegen();
    return doc;
}

// ---- Journal ---------------------------------------------------------------------------

fs::path Document::defaultRecoveryDir()
{
    // CLEANCAD_STATE_DIR: everything the app keeps (journals, bridge.json, mesh cache) somewhere
    // else, so two checkouts (two agents) can run apps side by side without meeting.
    if (const char* s = std::getenv("CLEANCAD_STATE_DIR"); s && *s)
        return fs::path(s) / "recovery";
#if defined(_WIN32)
    const char* base = std::getenv("LOCALAPPDATA");
    return fs::path(base ? base : ".") / "CleanCAD" / "recovery";
#else
    if (const char* x = std::getenv("XDG_STATE_HOME"); x && *x)
        return fs::path(x) / "cleancad" / "recovery";
    const char* home = std::getenv("HOME");
    return fs::path(home ? home : ".") / ".local" / "state" / "cleancad" / "recovery";
#endif
}

void Document::startJournal(const fs::path& journalPath)
{
    requireWritable();
    if (elsewhere())
        return onMain([&] { startJournal(journalPath); }, "journal");
    if (m_journal) {
        std::fclose(m_journal);
        m_journal = nullptr;
    }
    Regenerator::pumped([writing = m_recoveryWriting] { writing->wait(true); }, "finish recovery snapshot");
    m_keptKey = m_stillKey = 0;
    *m_keptWritten = 0;
    m_journalPath = journalPath;
    openJournalFile(true);
}

void Document::openJournalFile(bool truncate)
{
    if (m_journal) {
        std::fclose(m_journal);
        m_journal = nullptr;
    }
    std::error_code ec;
    fs::create_directories(m_journalPath.parent_path(), ec);
    m_journal = std::fopen(m_journalPath.string().c_str(), truncate ? "wb" : "ab");
    if (!m_journal) {
        spdlog::error("can't open journal {}", m_journalPath.string());
        return;
    }
    m_journalSeq = 0;
    Json header{{"journal", kFormat},
#ifdef _WIN32
                {"process", _getpid()},
#else
                {"process", getpid()},
#endif
                {"path", m_path.string()},
                {"modified", m_modified.load()},   // (false: the file as saved; replayed with no ops, it comes back unmodified)
                {"time", std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::system_clock::now().time_since_epoch()).count()}};
    std::error_code fileError;
    const bool asFile = !m_modified.load() && !m_path.empty() && fs::is_regular_file(m_path, fileError);
    if (asFile) {
        header["definition_from"] = "file";
        header["file_size"] = uint64_t(fs::file_size(m_path, fileError));
        header["file_time"] = int64_t(fs::last_write_time(m_path, fileError).time_since_epoch().count());
    } else {
        header["definition"] = m_def->toJson();
    }
    const std::string line = header.dump() + "\n";
    std::fwrite(line.data(), 1, line.size(), m_journal);
    std::fflush(m_journal);
    // Saved inside a transaction (an Update All saving the parts it brought up to date): it goes on in the new journal, so
    // its commit replays as one (it had come back "tx.commit failed: no transaction to commit").
    for (int i = 0; i < m_txDepth; ++i)
        writeJournal({{"op", "tx.begin"}, {"label", m_txLabel}});
}

void Document::writeJournal(const Json& entry)
{
    if (!m_journal || m_replaying)
        return;
    // Its sequence number put in as text, the entry not copied (an insert's or an update's is tens of MB).
    std::string line = entry.is_object() ? entry.dump() : Json::object().dump();
    const std::string seq = "\"seq\":" + std::to_string(++m_journalSeq) + "}\n";
    line.pop_back();   // (the closing brace)
    line += line.size() > 1 ? "," + seq : seq;
    std::fwrite(line.data(), 1, line.size(), m_journal);
    std::fflush(m_journal);   // in the OS's hands now: survives the app crashing or being killed
}

void Document::close()
{
    requireWritable();
    if (elsewhere())
        return onMain([&] { close(); }, "close");
    forgetDesignChecks(m_checkScope);
    if (m_journal) {
        std::fclose(m_journal);
        m_journal = nullptr;
    }
    Regenerator::pumped([writing = m_recoveryWriting] { writing->wait(true); }, "finish recovery snapshot");
    // (Closed on purpose: nothing comes back next start. The journal goes whether or not it was open just now, and the
    // path is forgotten: shown again, the design starts a fresh one.)
    if (!m_journalPath.empty()) {
        std::error_code ec;
        fs::remove(m_journalPath, ec);
        if (ec)
            spdlog::warn("can't remove the journal {}: {}", m_journalPath.string(), ec.message());
        fs::remove(stateBesideJournal(m_journalPath), ec);
        m_journalPath.clear();
    }
}

std::unique_ptr<Document> Document::recover(const fs::path& journalPath, const std::function<void(Document&)>& prepare,
                                           const std::function<bool()>& keepGoing)
{
    std::ifstream in(journalPath, std::ios::binary);
    if (!in)
        throw OpError("can't read journal " + journalPath.string());
    std::string line;
    if (!std::getline(in, line))
        throw OpError("empty journal " + journalPath.string());
    Json header;
    try {
        header = Json::parse(line);
    } catch (const std::exception& e) {
        throw OpError("bad journal header: " + std::string(e.what()));
    }
    auto doc = std::make_unique<Document>();
    if (header.contains("definition")) {
        doc->setDefinition(std::make_shared<const Definition>(Definition::fromJson(header.at("definition"))));
    } else {
        // Its file as saved was the base (openJournalFile): read from it. Changed since (saved again elsewhere), what was done is
        // replayed on it as it is now, said so.
        const fs::path file = header.value("path", "");
        std::error_code ec;
        if (file.empty() || !fs::is_regular_file(file, ec))
            throw OpError("the journal's design file is gone: " + file.string());
        const bool same = uint64_t(fs::file_size(file, ec)) == header.value("file_size", uint64_t(0)) &&
                          int64_t(fs::last_write_time(file, ec).time_since_epoch().count()) == header.value("file_time", int64_t(0));
        if (!same)
            spdlog::warn("recovering {}: {} changed since it was opened; what was done is replayed on it as it is now",
                         journalPath.string(), file.string());
        doc->setDefinition(readDefinition(file));
    }
    doc->m_path = header.value("path", "");   // (no other thread has it yet)
    if (prepare)
        prepare(*doc);
    // What was built and kept (cc/doc/StateFile.h): the design's own file (the journal's base when it was saved), and what
    // was kept beside the journal while it was worked on (keepStateForRecovery). The replay then builds only what came after.
    if (!doc->m_path.empty() && fs::exists(doc->m_path))
        doc->seedFromFile(doc->m_path);
    if (const fs::path kept = stateBesideJournal(journalPath); fs::exists(kept))
        doc->seedFromFile(kept);
    doc->m_replaying = true;
    std::vector<std::string> lines;
    while (std::getline(in, line))
        if (!line.empty())
            lines.push_back(std::move(line));
    const std::string name = doc->m_def->name.empty() ? journalPath.stem().string() : doc->m_def->name;
    ProgressTask progress("Recovering " + name, int(lines.size()));
    const auto t0 = std::chrono::steady_clock::now();
    size_t applied = 0, failed = 0;
    for (size_t n = 0; n < lines.size(); ++n) {
        if (keepGoing && !keepGoing()) {
            spdlog::info("recovery of {} stopped after {} of {} ops: the journal is kept", journalPath.string(), n, lines.size());
            return nullptr;
        }
        line = std::move(lines[n]);
        Json e;
        try {
            e = Json::parse(line);
        } catch (const std::exception&) {
            break;   // a line cut short by the crash: everything before it is intact
        }
        const std::string op = e.value("op", "");
        {
            const Json* args = e.contains("args") && e["args"].is_object() ? &e["args"] : nullptr;
            const Json* named = args && args->contains("name") ? &(*args)["name"]
                              : args && args->contains("feature") ? &(*args)["feature"] : nullptr;
            progress.update(int(n), named && named->is_string() ? op + " " + named->get<std::string>() : op);
        }
        try {
            if (op == "undo") doc->undo();
            else if (op == "redo") doc->redo();
            else if (op == "tx.begin") doc->beginTransaction(e.value("label", ""));
            else if (op == "tx.commit") doc->commitTransaction();
            else if (op == "tx.abort") doc->abortTransaction();
            else {
                Json a = e.value("args", Json::object());
                doc->applyUnjournaled(op, a);
            }
            ++applied;
        } catch (const std::exception& err) {
            // A recovery must never be offered as complete after silently dropping an edit.
            // Leave the source journal intact so a newer build or a repair can replay it.
            throw OpError("Recovery stopped at " + op + ": " + err.what() + ". The recovery journal was kept.");
        }
    }
    while (doc->m_txDepth > 0)
        doc->commitTransaction();   // an interrupted transaction keeps what it did
    doc->m_replaying = false;
    doc->m_modified = true;
    // Nothing done since it was opened or saved (the app was killed with it open, its journal only the header): it's its
    // file as saved, and comes back so (unmodified), not as unsaved work it would then keep coming back as every start.
    if (lines.empty() && !doc->m_path.empty() && fs::exists(doc->m_path)) {
        // (Its header says whether it was the file as saved; a journal from before that flag: the file's definition the same.)
        bool same = false;
        try {
            same = readDefinition(doc->m_path)->toJson() == doc->m_def->toJson();
        } catch (const std::exception&) {
        }
        const bool flagged = header.contains("modified") && header["modified"].is_boolean() && header["modified"].get<bool>();
        doc->m_modified = flagged || !same;
    }
    ++doc->m_generation;
    doc->requestRegen();
    spdlog::info("recovered {} ({} ops replayed, {} failed, {:.1f} s)", journalPath.string(), applied, failed,
                 std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    return doc;
}

} // namespace cc::doc

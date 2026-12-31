#include "cc/doc/Project.h"

#include "cc/doc/Definition.h"
#include "cc/doc/Dependencies.h"
#include "cc/doc/Exchange.h"
#include "cc/doc/Feature.h"
#include "cc/doc/Regen.h"
#include "cc/doc/Assembly.h"
#include "cc/assembly/Solver.h"
#include "features/SketchData.h"
#include "features/Common.h"
#include "cc/kernel/Exchange.h"

#include <BRepBndLib.hxx>
#include <TopoDS_Shape.hxx>
#include <gp_Trsf.hxx>
#include <miniz.h>
#include <spdlog/spdlog.h>
#include <Bnd_Box.hxx>

#include <algorithm>
#include <array>
#include <tuple>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <map>
#include <mutex>
#include <optional>
#include <cctype>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace cc::doc {

namespace features {
// The shape a stored body's blob reads as, if it has been read (BaseFeature.cpp); null if not.
TopoDS_Shape storedShapeIfRead(const std::string& blob);
}

namespace {

Json insertedOrigins(const RegenResult& r);

// CLEANCAD_TIMING=1: each step of an update logged with its time ("TIMING update: ...").
struct Timed {
    std::string what;
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    explicit Timed(std::string w) : what(std::move(w)) {}
    ~Timed()
    {
        static const bool on = std::getenv("CLEANCAD_TIMING") != nullptr;
        if (on)
            spdlog::info("TIMING update: {} {:.0f} ms", what,
                         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
};

bool isReferenceType(const std::string& t)
{
    return t == "external_design" || t == "derive";
}

std::string canonicalPath(const fs::path& p)
{
    std::error_code ec;
    fs::path c = fs::weakly_canonical(p, ec);
    return (ec ? p : c).generic_string();
}

// Where a reference's file is now: where it was, or beside this design under the same relative path or name.
fs::path resolveSource(const Json& data, const fs::path& docPath)
{
    const fs::path source = data.value("source", std::string());
    std::error_code ec;
    if (!docPath.empty() && data.contains("relative")) {
        const fs::path relative = data["relative"].get<std::string>();
        // Portable and Git copies have no absolute fallback. A missing link must stay missing even if
        // another checkout or the process working directory contains a file of the same name.
        if (!source.empty() && source.is_relative() && source == relative) {
            auto base = docPath.parent_path();
            if (base.parent_path().filename() == ".versions") base = base.parent_path().parent_path();
            return (base / relative).lexically_normal();
        }
        const fs::path near = docPath.parent_path() / relative;
        if (fs::exists(near, ec))
            return near;
    }
    if (fs::exists(source, ec) || (!docPath.empty() && !gitProjectRoot(docPath, false).empty()))
        return source;
    if (!docPath.empty()) {
        const fs::path beside = docPath.parent_path() / source.filename();
        if (fs::exists(beside, ec))
            return beside;
    }
    return source;
}

const FeatureDef& referenceFeature(const Document& doc, const std::string& ref, FeaturePtr& keep)
{
    keep = doc.definition()->feature(ref);
    if (!keep || !isReferenceType(keep->type) || keep->data.value("source", std::string()).empty())
        throw OpError("no reference '" + ref + "'");
    return *keep;
}

void forReferences(const Definition& def, const std::function<void(const FeatureDef&)>& fn)
{
    for (const FeaturePtr& f : def.features)
        if (isReferenceType(f->type) && !f->data.value("source", std::string()).empty())
            fn(*f);
}

// A file's own references, read once per time and size (files can be big, and this is asked often).
struct Link {
    fs::path source;
    std::string version;
    bool pinned = false;
    std::string also;   // a later version of it an update found the same as what's held (extras "reference_versions")
};

// Is the file as the reference holds it? Its version now (a design's: its definition's), or the version an update found
// the same, or (references made before versions were the definition's) the file's bytes as they were.
bool versionCurrent(const fs::path& source, const std::string& stored, const std::string& also);
std::string alsoVersion(const Definition& def, const std::string& feature)
{
    const auto it = def.extras.find("reference_versions");
    if (it == def.extras.end() || !it->is_object())
        return {};
    return it->value(feature, std::string());
}
// ---- Files being written in the background (Document::saveInBackground): by canonical path, what's being written
struct Pending {
    std::string version;
    std::shared_ptr<const Definition> definition;
};
std::mutex g_pendingMutex;
std::condition_variable g_pendingDone;
std::map<std::string, Pending> g_pending;
std::optional<Pending> pendingFor(const fs::path& path)
{
    {
        std::lock_guard lock(g_pendingMutex);
        if (g_pending.empty())
            return std::nullopt;
    }
    const std::string key = canonicalPath(path);
    std::lock_guard lock(g_pendingMutex);
    const auto it = g_pending.find(key);
    if (it == g_pending.end())
        return std::nullopt;
    return it->second;
}

std::vector<Link> linksIn(const Definition& def, const fs::path& path)
{
    std::vector<Link> links;
    forReferences(def, [&](const FeatureDef& f) {
        links.push_back({resolveSource(f.data, path), f.data.value("version", std::string()), f.data.value("pinned", false),
                         alsoVersion(def, f.id)});
    });
    return links;
}
std::mutex g_linksMutex;
std::map<std::string, std::tuple<fs::file_time_type, uintmax_t, std::vector<Link>>> g_links;   // path -> (time, size, links)

std::vector<Link> linksOf(const fs::path& path)
{
    // Being written: what it will hold (not the file as it was, nor a wait: the window asks this every second).
    if (const auto pending = pendingFor(path); pending && pending->definition)
        return linksIn(*pending->definition, path);
    std::error_code ec;
    const auto time = fs::last_write_time(path, ec);
    const uintmax_t size = fs::file_size(path, ec);
    if (ec)
        return {};
    const std::string key = path.generic_string();
    {
        std::lock_guard lock(g_linksMutex);
        const auto it = g_links.find(key);
        if (it != g_links.end() && std::get<0>(it->second) == time && std::get<1>(it->second) == size)
            return std::get<2>(it->second);
    }
    std::vector<Link> links;
    try {
        links = linksIn(*Document::readDefinition(path), path);
    } catch (const std::exception&) {
        return {};
    }
    std::lock_guard lock(g_linksMutex);
    g_links[key] = {time, size, links};
    return links;
}

// Everything `path` draws on, however deep, in canonical form.
void dependenciesOf(const fs::path& path, std::set<std::string>& seen)
{
    if (!seen.insert(canonicalPath(path)).second)
        return;
    for (const Link& l : linksOf(path))
        dependenciesOf(l.source, seen);
}

// Is anything under `path` older than the file it was taken from?
bool staleUnder(const fs::path& path, std::set<std::string>& seen)
{
    if (!seen.insert(canonicalPath(path)).second)
        return false;
    std::error_code ec;
    for (const Link& l : linksOf(path))
        if (!l.pinned && fs::exists(l.source, ec) && (!versionCurrent(l.source, l.version, l.also) || staleUnder(l.source, seen)))
            return true;
    return false;
}

std::string uniqueFeatureName(const Definition& def, const std::string& wanted)
{
    const auto taken = [&](const std::string& n) {
        return std::any_of(def.features.begin(), def.features.end(), [&](const FeaturePtr& f) { return f->name == n; });
    };
    std::string candidate = wanted;
    for (int k = 2; taken(candidate); ++k)
        candidate = wanted + " " + std::to_string(k);
    return candidate;
}

// The ids of the bodies a feature of stored bodies holds. (Their names and colours, as the file had them, come with the op
// that adds or changes it: "name_bodies": true. An op a body each, each waiting for a rebuild, was what made inserting
// big assemblies take an hour.)
void bodyIds(const std::string& feature, const Json& bodies, Json& ids)
{
    for (size_t k = 0; k < bodies.size(); ++k)
        ids.push_back(feature + ".b" + std::to_string(k));
}

Json linkFields(const Json& prepared, const fs::path& docPath)
{
    Json data = prepared;
    data.erase("_built");
    std::error_code ec;
    if (!docPath.empty()) {
        const fs::path rel = fs::relative(prepared.at("source").get<std::string>(), docPath.parent_path(), ec);
        if (!ec && !rel.empty())
            data["relative"] = rel.generic_string();
    }
    return data;
}

std::string quantityText(double value, UnitKind unit)
{
    std::ostringstream out;
    out << std::setprecision(14);
    if (unit == UnitKind::Length)
        out << value << " mm";
    else if (unit == UnitKind::Angle)
        out << value * 180.0 / 3.14159265358979323846 << " deg";
    else
        out << value;
    return out.str();
}

// A sketch as a feature for another design: where it stands written out, its expressions now plain values.
std::optional<Json> frozenSketch(const RegenResult& r, const FeatureDef& f)
{
    if (!f.data.value("projections", Json::array()).empty())
        return std::nullopt;   // it hangs on that design's model
    const auto geometry = r.finalState->sketches.find(f.id);
    if (geometry == r.finalState->sketches.end() || !geometry->second)
        return std::nullopt;
    Json data = f.data;
    const gp_Ax3& frame = geometry->second->frame;
    const auto v = [](const gp_XYZ& p) { return Json::array({p.X(), p.Y(), p.Z()}); };
    data["plane"] = {{"frame", {{"origin", v(frame.Location().XYZ())}, {"x", v(frame.XDirection().XYZ())}, {"normal", v(frame.Direction().XYZ())}}}};
    const ParameterValues values = r.definition->params.evaluate();
    if (const FeatureType* t = findFeatureType("sketch"); t && t->expressions)
        t->expressions(data, [&](Json& field, UnitKind unit) {
            if (field.is_string())
                field = quantityText(evaluateExpression(field.get<std::string>(), unit, r.definition->params, values), unit);
        });
    return data;
}

// ---- The built geometry kept in a design's file ("built.json")

namespace {

std::string textHash(const std::string& text)
{
    uint64_t h = 1469598103934665603ULL;
    for (const unsigned char c : text) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    std::ostringstream out;
    out << std::hex << std::setw(16) << std::setfill('0') << h;
    return out.str();
}

std::optional<std::string> zipEntry(const fs::path& path, const char* name)
{
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_file(&zip, path.string().c_str(), 0))
        return std::nullopt;
    size_t size = 0;
    void* data = mz_zip_reader_extract_file_to_heap(&zip, name, &size, 0);
    mz_zip_reader_end(&zip);
    if (!data)
        return std::nullopt;
    std::string text(static_cast<const char*>(data), size);
    mz_free(data);
    return text;
}

struct PlacedKey {
    const void* tshape = nullptr;
    int orientation = 0;
    std::array<double, 12> m{};
    bool operator<(const PlacedKey& o) const
    {
        return std::tie(tshape, orientation, m) < std::tie(o.tshape, o.orientation, o.m);
    }
};
PlacedKey placedKey(const TopoDS_Shape& s)
{
    PlacedKey k;
    k.tshape = s.TShape().get();
    k.orientation = int(s.Orientation());
    const gp_Trsf t = s.Location().Transformation();
    for (int r = 1; r <= 3; ++r)
        for (int c = 1; c <= 4; ++c)
            k.m[size_t((r - 1) * 4 + c - 1)] = t.Value(r, c);
    return k;
}
class KnownBlobs {
public:
    void add(const TopoDS_Shape& s, const std::string& blob) { m_blobs[placedKey(s)] = {s, &blob}; }
    size_t size() const { return m_blobs.size(); }
    const std::string* find(const TopoDS_Shape& s) const
    {
        const auto it = m_blobs.find(placedKey(s));
        return it == m_blobs.end() || !it->second.first.IsPartner(s) ? nullptr : it->second.second;
    }

private:
    std::map<PlacedKey, std::pair<TopoDS_Shape, const std::string*>> m_blobs;   // (the shape held: its address isn't reused)
};

// A body as prepareExternal / deriveData hand it on ("name", "shape", "color", "face_names", "faces").
Json bodyJson(const cc::kernel::ExportBody& b, bool withFaces, const KnownBlobs* known = nullptr)
{
    const std::string* blob = known ? known->find(b.shape) : nullptr;
    Json j{{"name", b.name}, {"shape", blob ? *blob : cc::kernel::shapeToBlob(b.shape)}};
    if (b.color)
        j["color"] = *b.color;
    if (!b.decalsJson.empty()) j["decals"] = Json::parse(b.decalsJson);
    if (!b.surfaceJson.empty()) j["surface"] = Json::parse(b.surfaceJson);
    for (const auto& [face, surface] : b.faceSurfaceJson) j["face_surfaces"][std::to_string(face)] = Json::parse(surface);
    if (!b.faceNames.empty())
        j["face_names"] = b.faceNames;   // (the stored shape keeps its faces' order)
    if (withFaces && !b.faceColors.empty()) {   // (the stored shape keeps its faces' order)
        Json faces = Json::array();
        for (const auto& [topo, color] : b.faceColors)
            faces.push_back({{"topo", topo}, {"color", color}});
        j["faces"] = std::move(faces);
    }
    return j;
}

Json withoutKeys(Json j, std::initializer_list<const char*> keys)
{
    for (const char* k : keys)
        j.erase(k);
    return j;
}

} // namespace

} // namespace

Json builtSnapshot(const RegenResult& r, const std::string& designText)
{
    return builtSnapshot(r, designText, nullptr, nullptr);
}

Json builtSnapshot(const RegenResult& r, const std::string& designText, const RegenResult* previous, const Json* previousBodies)
{
    // What the file holds already for the bodies that are as they were: their blobs (KnownBlobs), lined up with the previous
    const auto t0 = std::chrono::steady_clock::now();
    const auto ms = [](std::chrono::steady_clock::time_point a) {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
    };
    // result's bodies as its exportBodies gave them (built.json is written in that order, each with its id).
    KnownBlobs known;
    if (previous && previousBodies && previousBodies->is_array()) {
        const std::vector<cc::kernel::ExportBody> then = exportBodies(*previous);
        const Json& kept = *previousBodies;
        bool lined = then.size() == kept.size();
        // (Each by its id, as built.json has them; the same bodies held by what inserts the file have no ids: by their names.)
        for (size_t i = 0; i < then.size() && lined; ++i)
            lined = kept[i].is_object() && kept[i].contains("shape") && kept[i]["shape"].is_string() &&
                    (kept[i].contains("id") ? kept[i].value("id", std::string()) == then[i].id
                                            : kept[i].value("name", std::string()) == then[i].name);
        if (lined)
            for (size_t i = 0; i < then.size(); ++i)
                known.add(then[i].shape, kept[i]["shape"].get_ref<const std::string&>());
    }
    size_t stored = 0;
    if (r.definition)
        for (const FeaturePtr& f : r.definition->features)
            if ((f->type == "external_design" || f->type == "base_feature" || f->type == "derive") && f->data.is_object() &&
                f->data.contains("bodies") && f->data["bodies"].is_array())
                for (const Json& b : f->data["bodies"])
                    if (b.is_object() && b.contains("shape") && b["shape"].is_string()) {
                        const std::string& blob = b["shape"].get_ref<const std::string&>();
                        // (What the file held before is kept first: the level above holds those blobs, the same shapes.)
                        if (const TopoDS_Shape s = features::storedShapeIfRead(blob); !s.IsNull() && !known.find(s)) {
                            known.add(s, blob);
                            ++stored;
                        }
                    }
    const double pairedAt = ms(t0);
    double boxMs = 0, blobMs = 0;
    size_t written = 0;
    Json bodies = Json::array();
    Bnd_Box box;
    const std::vector<cc::kernel::ExportBody> now = exportBodies(r);
    const double exportedAt = ms(t0);
    for (const cc::kernel::ExportBody& b : now) {
        const auto b0 = std::chrono::steady_clock::now();
        BRepBndLib::Add(b.shape, box);
        boxMs += ms(b0);
        const auto j0 = std::chrono::steady_clock::now();
        written += known.find(b.shape) ? 0 : 1;
        Json j = bodyJson(b, true, &known);
        blobMs += ms(j0);
        j["id"] = b.id;
        bodies.push_back(std::move(j));
    }
    if (std::getenv("CLEANCAD_TIMING"))
        spdlog::info("TIMING built.json: paired {:.0f} ms ({} known, {} stored), exported {:.0f}, boxes {:.0f}, bodies {:.0f} ({} of {} written)",
                     pairedAt, known.size(), stored, exportedAt - pairedAt, boxMs, blobMs, written, now.size());
    Json sketches = Json::object();
    if (r.definition && r.finalState)
        for (const FeaturePtr& f : r.definition->features)
            if (f->type == "sketch")
                if (const auto data = frozenSketch(r, *f))
                    sketches[f->name] = *data;
    Json out{{"design_hash", textHash(designText)}, {"bodies", std::move(bodies)}, {"sketches", std::move(sketches)}};
    out["joint_origins"] = insertedOrigins(r);
    if (!box.IsVoid()) {
        double x0, y0, z0, x1, y1, z1;
        box.Get(x0, y0, z0, x1, y1, z1);
        out["bbox"] = Json::array({Json::array({x0, y0, z0}), Json::array({x1, y1, z1})});
    }
    return out;
}

std::optional<Json> readBuilt(const fs::path& path)
{
    waitForPendingWrite(path);
    const auto built = zipEntry(path, "built.json");
    if (!built)
        return std::nullopt;
    try {
        Json j = Json::parse(*built);
        // (Its design.json's hash is the file's version, worked out once per file: not unpacked and hashed again here, tens
        // of MB for a sub-assembly.)
        const std::string version = fileVersion(path);
        if (version.size() < 2 || version[0] != 'd' || j.value("design_hash", std::string()) != version.substr(1))
            return std::nullopt;   // (design.json written since, by something that didn't keep it)
        return j;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

namespace {

// What Derive asked for, from a result.
Json deriveData(const fs::path& path, const Json& options, Json& params, Json& sketches)
{
    // The file's own built bodies when it has them: nothing built again.
    if (const auto built = readBuilt(path)) {
        const auto def = Document::readDefinition(path);
        Json bodies = Json::array();
        if (options.contains("bodies") && options["bodies"].is_array()) {
            for (const Json& n : options["bodies"]) {
                bool found = false;
                for (const Json& b : (*built)["bodies"])
                    if (b.value("id", std::string()) == n.get<std::string>() || b.value("name", std::string()) == n.get<std::string>()) {
                        bodies.push_back(withoutKeys(b, {"id", "faces"}));
                        found = true;
                    }
                if (!found)
                    throw OpError("'bodies': no body " + n.dump() + " in " + path.filename().string());
            }
        } else if (!options.contains("bodies")) {
            for (const Json& b : (*built)["bodies"])
                bodies.push_back(withoutKeys(b, {"id", "faces"}));
        }
        const ParameterValues values = def->params.evaluate();
        for (const Json& n : options.value("params", Json::array())) {
            const Parameter* p = def->params.find(n.get<std::string>());
            if (!p)
                throw OpError("'params': no parameter " + n.dump() + " in " + path.filename().string());
            params.push_back({{"name", p->name},
                               {"expression", quantityText(values.at(p->name).value, p->unit)},
                               {"unit", p->unit == UnitKind::Length ? "length" : p->unit == UnitKind::Angle ? "angle" : "unitless"}});
        }
        for (const Json& n : options.value("sketches", Json::array())) {
            const FeaturePtr f = def->sketchFeature(n.get<std::string>());
            if (!f || f->type != "sketch")
                throw OpError("'sketches': no sketch " + n.dump() + " in " + path.filename().string());
            const Json& frozen = (*built)["sketches"];
            if (!frozen.contains(f->name))
                throw OpError("'sketches': " + f->name + " is drawn from that design's model (projected), so it can't come across");
            sketches.push_back({{"name", f->name}, {"data", frozen[f->name]}});
        }
        return Json{{"source", canonicalPath(path)},
                    {"version", fileVersion(path)},
                    {"source_name", path.stem().string()},
                    {"bodies", std::move(bodies)},
                    {"derive", options}};
    }
    auto source = Document::open(path, false);   // (read, never drawn: not meshed)
    const RegenResultPtr r = source->result(true);
    if (!r || !r->finalState)
        throw OpError("can't build " + path.string());
    const auto wanted = [](const Json& names, const std::string& n) {
        return std::find(names.begin(), names.end(), Json(n)) != names.end();
    };
    Json bodies = Json::array();
    std::vector<std::string> only;
    if (options.contains("bodies") && options["bodies"].is_array()) {
        for (const Json& n : options["bodies"]) {
            bool found = false;
            for (const auto& b : r->finalState->bodies)
                if (b && (b->id == n.get<std::string>() || r->bodyName(b->id) == n.get<std::string>())) {
                    only.push_back(b->id);
                    found = true;
                }
            if (!found)
                throw OpError("'bodies': no body " + n.dump() + " in " + path.filename().string());
        }
    }
    if (!options.contains("bodies") || !only.empty())
        for (const cc::kernel::ExportBody& b : exportBodies(*r, only)) {
            Json j{{"name", b.name}, {"shape", cc::kernel::shapeToBlob(b.shape)}};
            if (b.color)
                j["color"] = *b.color;
            if (!b.decalsJson.empty()) j["decals"] = Json::parse(b.decalsJson);
            if (!b.surfaceJson.empty()) j["surface"] = Json::parse(b.surfaceJson);
            for (const auto& [face, surface] : b.faceSurfaceJson) j["face_surfaces"][std::to_string(face)] = Json::parse(surface);
            if (!b.faceNames.empty())
                j["face_names"] = b.faceNames;   // (the stored shape keeps its faces' order)
            bodies.push_back(std::move(j));
        }
    const ParameterValues values = r->definition->params.evaluate();
    for (const Json& n : options.value("params", Json::array())) {
        const Parameter* p = r->definition->params.find(n.get<std::string>());
        if (!p)
            throw OpError("'params': no parameter " + n.dump() + " in " + path.filename().string());
        params.push_back({{"name", p->name},
                           {"expression", quantityText(values.at(p->name).value, p->unit)},
                           {"unit", p->unit == UnitKind::Length ? "length" : p->unit == UnitKind::Angle ? "angle" : "unitless"}});
    }
    const Json sketchNames = options.value("sketches", Json::array());
    for (const Json& n : sketchNames) {
        const FeaturePtr f = r->definition->sketchFeature(n.get<std::string>());
        if (!f || f->type != "sketch")
            throw OpError("'sketches': no sketch " + n.dump() + " in " + path.filename().string());
        const auto data = frozenSketch(*r, *f);
        if (!data)
            throw OpError("'sketches': " + f->name + " is drawn from that design's model (projected), so it can't come across");
        sketches.push_back({{"name", f->name}, {"data", *data}});
    }
    (void)wanted;
    return Json{{"source", canonicalPath(path)},
                {"version", fileVersion(path)},
                {"source_name", path.stem().string()},
                {"bodies", std::move(bodies)},
                {"derive", options},
                {"_built", true}};
}

OpenDesigns& openDesigns()
{
    static OpenDesigns hooks;
    return hooks;
}

// One Update's walk down the references, and what it did at each level.
struct Refresh {
    std::set<std::string> seen;            // files done (each once, however many use it)
    Json levels = Json::array();           // updateReferences' "levels"
    Json builtSources = Json::array();     // files read without a built state (built to read them)
    // The files below brought up to date and saved in the background (Document::saveInBackground): their built bodies and
    // version, handed to the level above in memory (not read back from the file, which may still be being written).
    std::map<std::string, Document::BackgroundSave> fresh;
    // What the level above holds of a file it's current with (its stored bodies): the blobs the file's save keeps.
    std::map<std::string, const Json*> held;
    Json inMemory = Json::array();         // updateReferences' "in_memory": the files taken from there
    Json patched = Json::object();         // and "patched": {reference: bodies sent} where only those changed
    const std::atomic<bool>* stop = nullptr;   // the board's Stop
    std::function<void(const std::string&)> step;   // what it's on (the board's card)
    void say(const std::string& what) const
    {
        if (step)
            step(what);
    }
    void checkStop() const
    {
        if (stop && stop->load())
            throw OpError("the update was stopped by hand: nothing changed here (the files below it brought up to date stay so)");
    }
};

void refreshFile(const fs::path& path, Refresh& ctx);

// Brings one reference of `doc` up to date. True if it changed.
bool refreshReference(Document& doc, const FeatureDef& f, const fs::path& source, bool recurse, Refresh& ctx)
{
    ctx.checkStop();
    const std::string key = canonicalPath(source);
    const std::string configuration = f.data.value("configuration", std::string());
    if (recurse) {
        // What this level holds of it, while it's current with the file: those blobs are what the file's built.json has.
        const bool held = f.type == "external_design" && configuration.empty() && f.data.contains("bodies") &&
                          f.data["bodies"].is_array() &&
                          versionCurrent(source, f.data.value("version", std::string()), alsoVersion(*doc.definition(), f.id));
        if (held && !ctx.held.count(key))
            ctx.held[key] = &f.data["bodies"];
        refreshFile(source, ctx);
        ctx.held.erase(key);
    }
    ctx.checkStop();
    // Brought up to date below just now: what it holds, in memory (its file may still be being written).
    const auto fresh = ctx.fresh.find(key);
    const bool useFresh = fresh != ctx.fresh.end() && f.type == "external_design" && configuration.empty();
    const std::string current = fresh != ctx.fresh.end() ? fresh->second.version : fileVersion(source);
    {
        const std::string stored = f.data.value("version", std::string()), also = alsoVersion(*doc.definition(), f.id);
        if (fresh != ctx.fresh.end() ? (stored == current || (!also.empty() && also == current))
                                     : versionCurrent(source, stored, also)) {
            if (f.type == "external_design" && !f.data.contains("joint_origins")) {
                // Upgrade old snapshots even when their source version did not
                // change. Only the small frame table goes into the journal.
                const Json prepared = prepareExternal(source, configuration);
                doc.apply("feature.edit", {{"feature", f.id}, {"data", {{"joint_origins", prepared.value("joint_origins", Json::object())}}}});
                return true;
            }
            return false;
        }
    }
    Json data;
    Json params = Json::array(), sketches = Json::array();
    if (f.type == "derive") {
        data = deriveData(source, f.data.value("derive", Json::object()), params, sketches);
    } else if (useFresh) {
        ctx.say(f.name);
        Timed t("take " + source.filename().string() + " as brought up to date");
        data = simplifyPrepared(fresh->second.prepared, f.data.value("simplify", Json()));
        ctx.inMemory.push_back(f.name);
    } else {
        ctx.say(f.name);
        Timed t("read " + source.filename().string());
        data = simplifyPrepared(prepareExternal(source, configuration), f.data.value("simplify", Json()));
    }
    if (data.value("_built", false)) {
        // (No built state kept in it, or one from before its design last changed: built to be read. Saved again from
        // CleanCAD, it keeps one, and this doesn't happen again.)
        const std::string name = source.stem().string();
        if (std::find(ctx.builtSources.begin(), ctx.builtSources.end(), Json(name)) == ctx.builtSources.end())
            ctx.builtSources.push_back(name);
        spdlog::warn("update {}: {} has no built state kept in it: built to read it (saved again, it keeps one)", f.name,
                     source.filename().string());
    }
    data = linkFields(data, doc.path());
    // What it brings is what it holds already (the file saved again, nothing in it changed): its version noted beside the
    // feature, not in it, so nothing rebuilds.
    Json versions = doc.definition()->extras.value("reference_versions", Json::object());
    bool same = true;
    for (auto it = data.begin(); it != data.end() && same; ++it)
        if (it.key() != "version" && it.key() != "source" && it.key() != "relative" && it.key() != "simplified")
            same = f.data.contains(it.key()) && f.data[it.key()] == it.value();
    if (same) {
        if (versions.value(f.id, std::string()) == current)
            return false;
        versions[f.id] = current;
        doc.apply("design.extra", {{"key", "reference_versions"}, {"value", versions}, {"label", "Update " + f.name}});
        spdlog::info("update {}: {} is the same as it holds, nothing to rebuild", f.name, source.filename().string());
        return false;
    }
    if (versions.contains(f.id)) {
        versions.erase(f.id);
        doc.apply("design.extra", {{"key", "reference_versions"}, {"value", versions.empty() ? Json() : versions}});
    }
    // Only the bodies that changed go into the op ("bodies_patch": [[index, body], ...]), worked out here: a sub-assembly's
    // update carried all of its 2,586 bodies (14 MB) into the op on the window's thread, copied there and journaled. The
    // bodies they come to go in beside them, moved ("_patched_bodies": the op neither copies the old ones nor journals these).
    Json patchedBodies;
    if (f.data.contains("bodies") && f.data["bodies"].is_array() && data.contains("bodies") && data["bodies"].is_array() &&
        f.data["bodies"].size() == data["bodies"].size() && !data["bodies"].empty()) {
        const Json& was = f.data["bodies"];
        Json patch = Json::array();
        for (size_t i = 0; i < was.size(); ++i)
            if (was[i] != data["bodies"][i])
                patch.push_back(Json::array({i, data["bodies"][i]}));
        if (patch.size() * 2 < was.size()) {
            ctx.patched[f.name] = patch.size();
            patchedBodies = std::move(data["bodies"]);   // (what it comes to, moved into the op: not copied on the window's thread)
            data.erase("bodies");
            data["bodies_patch"] = std::move(patch);
        } else {
            for (Json& p : patch)
                data["bodies"][p[0].get<size_t>()] = std::move(p[1]);
        }
    }
    {
        const std::string sent = patchedBodies.is_null() ? std::string()
            : " (" + std::to_string(data["bodies_patch"].size()) + " of " + std::to_string(patchedBodies.size()) + " bodies sent)";
        Timed t("edit " + f.name + " in " + doc.definition()->name + sent);
        Json args = Json::object();   // (moved in: the initializer list form copies)
        args.get_ref<Json::object_t&>().reserve(4);   // (grown, an ordered_json object copies what it holds: its keys are const)
        args["feature"] = f.id;
        args["data"] = std::move(data);
        args["name_bodies"] = true;
        if (!patchedBodies.is_null())
            args["_patched_bodies"] = std::move(patchedBodies);
        doc.apply("feature.edit", std::move(args));
    }
    const auto def = doc.definition();
    for (const Json& p : params) {
        const std::string name = p["name"].get<std::string>();
        if (def->params.contains(name))
            doc.apply("param.set", {{"name", name}, {"expression", p["expression"]}});
    }
    for (const Json& s : sketches)
        if (const FeaturePtr made = def->feature(s["name"].get<std::string>()); made && made->type == "sketch")
            doc.apply("feature.edit", {{"feature", made->id}, {"data", s["data"]}});
    return true;
}

// Is anything `def` (a design at `path`) refers to out of date, here or further down?
bool staleIn(const Definition& def, const fs::path& path)
{
    std::error_code ec;
    bool stale = false;
    forReferences(def, [&](const FeatureDef& f) {
        if (stale || f.data.value("pinned", false))
            return;
        const fs::path source = resolveSource(f.data, path);
        std::set<std::string> seen;
        stale = fs::exists(source, ec) && (!versionCurrent(source, f.data.value("version", std::string()), alsoVersion(def, f.id)) ||
                                           staleUnder(source, seen));
    });
    return stale;
}

// The flexible sub-assemblies a design holds: their own files (Definition extras "flexible_sources": {component: {"source",
// "relative"?}}, written when one's inserted flexible).
std::vector<fs::path> flexibleSources(const Definition& def, const fs::path& docPath)
{
    std::vector<fs::path> out;
    const auto it = def.extras.find("flexible_sources");
    if (it == def.extras.end() || !it->is_object())
        return out;
    for (auto s = it->begin(); s != it->end(); ++s)
        if (def.component(s.key()) && s.value().is_object())
            out.push_back(resolveSource(s.value(), docPath));
    return out;
}

// A source's own references first, however deep (bottom up); saved if that changed it. Open in a tab, it's done there.
void refreshFile(const fs::path& path, Refresh& ctx)
{
    if (!ctx.seen.insert(canonicalPath(path)).second)
        return;
    std::error_code ec;
    if (!fs::exists(path, ec))
        return;
    const OpenDesigns& open = openDesigns();
    std::shared_ptr<Document> tab = open.find ? open.find(path) : nullptr;
    if (tab ? !staleIn(*tab->definition(), path) && flexibleSources(*tab->definition(), path).empty() : [&] {
            std::set<std::string> probe;
            return !staleUnder(path, probe);
        }())
        return;
    ctx.say(path.filename().string());
    Timed whole("refresh " + path.filename().string() + " (all of it)");
    std::shared_ptr<Document> doc = tab;
    if (!doc) {
        Timed t("open " + path.filename().string());
        doc = Document::open(path, false);   // (read and saved again, never drawn: not meshed)
    }
    const bool hadChanges = tab && tab->modified();
    const auto def = doc->definition();
    Json updated = Json::array();
    {
        // One undo step in a tab; one rebuild for them all.
        const Document::RegenHold hold(*doc);
        doc->beginTransaction("Update references");
        try {
            for (const fs::path& flex : flexibleSources(*def, path))
                refreshFile(flex, ctx);
            for (const FeaturePtr& f : def->features) {
                if (!isReferenceType(f->type) || f->data.value("source", std::string()).empty() || f->data.value("pinned", false))
                    continue;
                ctx.checkStop();
                const fs::path source = resolveSource(f->data, path);
                if (fs::exists(source, ec) && refreshReference(*doc, *f, source, true, ctx))
                    updated.push_back(f->name);
            }
            doc->commitTransaction();
        } catch (...) {
            doc->abortTransaction();
            throw;
        }
    }
    if (doc->definition() == def)
        return;
    Json level{{"file", path.generic_string()}, {"name", path.stem().string()}, {"updated", updated}, {"saved", false}, {"tab", bool(tab)},
               {"unsaved", false}};
    // Open with changes of its own: saved only if the user says so (the update stays in the tab either way).
    if (hadChanges && (!open.askSave || open.askSave(def->name) != "save")) {
        level["unsaved"] = true;
        spdlog::warn("update: {} is open with changes of its own: updated in its tab, not saved", path.filename().string());
        ctx.levels.push_back(std::move(level));
        return;
    }
    {
        Timed t("rebuild " + path.filename().string());
        doc->result(true);   // (built first, so the file keeps what it built: whatever inserts it next reads, not builds it)
    }
    if (tab) {
        Timed t("save " + path.filename().string() + " (in its tab)");
        doc->save(path);
    } else {
        // Its built bodies handed up in memory, the file written in the background (whatever reads it meanwhile gets them).
        Timed t("save " + path.filename().string());
        const auto held = ctx.held.find(canonicalPath(path));
        Document::BackgroundSave saved = doc->saveInBackground(path, held == ctx.held.end() ? nullptr : held->second);
        if (!saved.prepared.is_null())
            ctx.fresh[canonicalPath(path)] = std::move(saved);
    }
    level["saved"] = true;
    ctx.levels.push_back(std::move(level));
}

} // namespace

void setOpenDesigns(OpenDesigns hooks)
{
    openDesigns() = std::move(hooks);
}


namespace {

// A hash of the file's bytes, hex (unchanged files aren't read again). Versions were this before they were a design's own.
std::string bytesVersion(const fs::path& path)
{
    static std::mutex mutex;
    static std::map<std::string, std::tuple<fs::file_time_type, uintmax_t, std::string>> cache;
    std::error_code ec;
    const auto time = fs::last_write_time(path, ec);
    if (ec)
        return {};
    const uintmax_t size = fs::file_size(path, ec);
    if (ec)
        return {};
    const std::string key = path.generic_string();
    {
        std::lock_guard lock(mutex);
        const auto it = cache.find(key);
        if (it != cache.end() && std::get<0>(it->second) == time && std::get<1>(it->second) == size)
            return std::get<2>(it->second);
    }
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return {};
    uint64_t h = 1469598103934665603ULL;
    char buffer[65536];
    while (in.read(buffer, sizeof buffer) || in.gcount() > 0) {
        for (std::streamsize i = 0; i < in.gcount(); ++i) {
            h ^= static_cast<unsigned char>(buffer[i]);
            h *= 1099511628211ULL;
        }
        if (!in)
            break;
    }
    std::ostringstream hex;
    hex << std::hex << std::setw(16) << std::setfill('0') << h;
    std::lock_guard lock(mutex);
    cache[key] = {time, size, hex.str()};
    return hex.str();
}

} // namespace

namespace {
std::mutex g_versionMutex;
std::map<std::string, std::tuple<fs::file_time_type, uintmax_t, std::string>> g_versions;   // path -> (time, size, version)
} // namespace

std::string designVersion(const std::string& designText)
{
    return "d" + textHash(designText);
}

void beginPendingWrite(const fs::path& path, const std::string& version, std::shared_ptr<const Definition> definition)
{
    const std::string key = canonicalPath(path);
    std::lock_guard lock(g_pendingMutex);
    g_pending[key] = {version, std::move(definition)};
}

void endPendingWrite(const fs::path& path)
{
    const std::string key = canonicalPath(path);
    {
        std::lock_guard lock(g_pendingMutex);
        g_pending.erase(key);
    }
    g_pendingDone.notify_all();
}

void waitForPendingWrite(const fs::path& path)
{
    {
        std::lock_guard lock(g_pendingMutex);
        if (g_pending.empty())
            return;
    }
    const std::string key = canonicalPath(path);
    std::unique_lock lock(g_pendingMutex);
    if (!g_pending.count(key))
        return;
    blocking([&] { g_pendingDone.wait(lock, [&] { return !g_pending.count(key); }); });
}

void waitForPendingWrites()
{
    std::unique_lock lock(g_pendingMutex);
    g_pendingDone.wait(lock, [] { return g_pending.empty(); });
}

size_t pendingWrites()
{
    std::lock_guard lock(g_pendingMutex);
    return g_pending.size();
}

void noteFileLinks(const fs::path& path, const Definition& definition)
{
    std::error_code ec;
    const auto time = fs::last_write_time(path, ec);
    const uintmax_t size = ec ? 0 : fs::file_size(path, ec);
    if (ec)
        return;
    std::vector<Link> links = linksIn(definition, path);
    std::lock_guard lock(g_linksMutex);
    g_links[path.generic_string()] = {time, size, std::move(links)};
}

void noteFileVersion(const fs::path& path, const std::string& designText)
{
    std::error_code ec;
    const auto time = fs::last_write_time(path, ec);
    const uintmax_t size = ec ? 0 : fs::file_size(path, ec);
    if (ec)
        return;
    std::lock_guard lock(g_versionMutex);
    g_versions[path.generic_string()] = {time, size, "d" + textHash(designText)};
}

std::string fileVersion(const fs::path& path)
{
    if (const auto pending = pendingFor(path))
        return pending->version;   // (being written: what it will be)
    std::mutex& mutex = g_versionMutex;
    auto& cache = g_versions;
    std::error_code ec;
    const auto time = fs::last_write_time(path, ec);
    if (ec)
        return {};
    const uintmax_t size = fs::file_size(path, ec);
    if (ec)
        return {};
    const std::string key = path.generic_string();
    {
        std::lock_guard lock(mutex);
        const auto it = cache.find(key);
        if (it != cache.end() && std::get<0>(it->second) == time && std::get<1>(it->second) == size)
            return std::get<2>(it->second);
    }
    std::string version;
    if (const auto text = zipEntry(path, "design.json"))
        version = "d" + textHash(*text);
    else
        version = bytesVersion(path);
    std::lock_guard lock(mutex);
    cache[key] = {time, size, version};
    return version;
}

namespace {
bool versionCurrent(const fs::path& source, const std::string& stored, const std::string& also)
{
    if (stored.empty())
        return false;
    const std::string now = fileVersion(source);
    if (now.empty())
        return false;
    return stored == now || (!also.empty() && also == now) || (stored[0] != 'd' && stored == bytesVersion(source));
}
} // namespace

namespace {
Json insertedOrigins(const RegenResult& r)
{
    Json out = Json::object();
    if (!r.definition || !r.finalState)
        return out;
    for (const auto& f : r.definition->features)
        if (f->type == "joint_origin")
            if (const auto frame = jointOriginWorld(r, f->id)) {
                ModelState state = *r.finalState;
                FeatureRecord record;
                BuildContext ctx(*r.definition, r.values, *f, state, record);
                Json entry{{"frame", transformJson(*frame)}, {"normal_axis", normalAxisOf(ctx, f->data.at("origin"))}};
                out[f->name] = entry;
                out[f->id] = std::move(entry);
            }
    return out;
}
}

Json prepareExternal(const fs::path& path, const std::string& configuration)
{
    std::error_code ec;
    if (!fs::exists(path, ec))
        throw OpError("no file " + path.string());
    // The file's own built bodies when it has them (saved with an up-to-date build): read, not built again.
    if (configuration.empty())
        if (const auto built = readBuilt(path); built && !(*built)["bodies"].empty()) {
            Json bodies = Json::array();
            for (const Json& b : (*built)["bodies"])
                bodies.push_back(withoutKeys(b, {"id"}));
            Json out{{"source", canonicalPath(path)}, {"version", fileVersion(path)}, {"source_name", path.stem().string()},
                     {"bodies", std::move(bodies)}};
            if (built->contains("bbox"))
                out["bbox"] = (*built)["bbox"];
            out["joint_origins"] = built->value("joint_origins", Json::object());
            if (!built->contains("joint_origins")) {
                const auto def = Document::readDefinition(path);
                if (std::any_of(def->features.begin(), def->features.end(), [](const FeaturePtr& f) { return f->type == "joint_origin"; })) {
                    const auto source = Document::open(path, false);
                    if (const auto result = source->result(true))
                        out["joint_origins"] = insertedOrigins(*result);
                }
            }
            return out;
        }
    auto source = Document::open(path, false);   // (read, never drawn: not meshed)
    if (!configuration.empty()) {
        if (!source->definition()->configuration(configuration))
            throw OpError(path.filename().string() + " has no configuration '" + configuration + "'");
        source->apply("config.activate", {{"name", configuration}});
    }
    const RegenResultPtr r = source->result(true);
    if (!r || !r->finalState)
        throw OpError("can't build " + path.string());
    Json bodies = Json::array();
    Bnd_Box box;   // (its size: where to put it, beside what's there)
    for (const cc::kernel::ExportBody& b : exportBodies(*r)) {
        BRepBndLib::Add(b.shape, box);
        Json j{{"name", b.name}, {"shape", cc::kernel::shapeToBlob(b.shape)}};
        if (b.color)
            j["color"] = *b.color;
        if (!b.decalsJson.empty()) j["decals"] = Json::parse(b.decalsJson);
        if (!b.surfaceJson.empty()) j["surface"] = Json::parse(b.surfaceJson);
        for (const auto& [face, surface] : b.faceSurfaceJson) j["face_surfaces"][std::to_string(face)] = Json::parse(surface);
        if (!b.faceNames.empty())
            j["face_names"] = b.faceNames;   // (the stored shape keeps its faces' order)
        if (!b.faceColors.empty()) {   // (the stored shape keeps its faces' order)
            Json faces = Json::array();
            for (const auto& [topo, color] : b.faceColors)
                faces.push_back({{"topo", topo}, {"color", color}});
            j["faces"] = std::move(faces);
        }
        bodies.push_back(std::move(j));
    }
    if (bodies.empty())
        throw OpError(path.filename().string() + " has no bodies");
    Json out{{"source", canonicalPath(path)}, {"version", fileVersion(path)}, {"source_name", path.stem().string()}, {"bodies", std::move(bodies)}};
    out["joint_origins"] = insertedOrigins(*r);
    if (!box.IsVoid()) {
        double x0, y0, z0, x1, y1, z1;
        box.Get(x0, y0, z0, x1, y1, z1);
        out["bbox"] = Json::array({Json::array({x0, y0, z0}), Json::array({x1, y1, z1})});
    }
    if (!configuration.empty()) {
        out["configuration"] = configuration;
        out["source_name"] = path.stem().string() + " (" + configuration + ")";
    }
    if (configuration.empty())
        out["_built"] = true;   // (no built state in it to read: built. Taken out by linkFields; an Update says so)
    return out;
}

Json describeDesign(const fs::path& path)
{
    if (const auto built = readBuilt(path)) {
        const auto def = Document::readDefinition(path);
        Json bodies = Json::array(), params = Json::array(), sketches = Json::array();
        for (const Json& b : (*built)["bodies"])
            bodies.push_back(b.value("name", std::string()));
        const ParameterValues values = def->params.evaluate();
        for (const Parameter& p : def->params.all())
            params.push_back({{"name", p.name}, {"expression", p.expression}, {"value", values.count(p.name) ? values.at(p.name).value : 0.0}});
        for (const FeaturePtr& f : def->features)
            if (f->type == "sketch")
                sketches.push_back(f->name);
        return Json{{"bodies", std::move(bodies)}, {"params", std::move(params)}, {"sketches", std::move(sketches)}};
    }
    auto source = Document::open(path, false);   // (read, never drawn: not meshed)
    const RegenResultPtr r = source->result(true);
    if (!r || !r->finalState)
        throw OpError("can't build " + path.string());
    Json bodies = Json::array(), params = Json::array(), sketches = Json::array();
    for (const auto& b : r->finalState->bodies)
        if (b)
            bodies.push_back(r->bodyName(b->id));
    const ParameterValues values = r->definition->params.evaluate();
    for (const Parameter& p : r->definition->params.all())
        params.push_back({{"name", p.name}, {"expression", p.expression}, {"value", values.count(p.name) ? values.at(p.name).value : 0.0}});
    for (const FeaturePtr& f : r->definition->features)
        if (f->type == "sketch")
            sketches.push_back(f->name);
    return Json{{"bodies", std::move(bodies)}, {"params", std::move(params)}, {"sketches", std::move(sketches)}};
}

// ---- A flexible sub-assembly (SolidWorks' Solve as Flexible): its parts, components and joints brought in as this design's
// own, so the parent's solve moves them. A rigid insert (the default) is one snapshot of all its bodies where its solve put
// them; this is its tree: a component for it, under it a component for each of its own (each part an inserted part as any,
// its file linked, so Update brings a changed part), the occurrences, and its joints, rigid groups, motion links and joint
// origins, planes, axes and points as features of those components (the solve runs a component's joints for each place it's
// in). Its poses and joint values come with it. What else an assembly can hold (a reference sketch, a standard part, a copy)
// is refused by name: insert it rigid. A change to the sub-assembly's own joints needs it inserted again.

namespace {

const std::set<std::string> kFlexibleTypes = {"external_design", "joint", "rigid_group", "motion_link", "joint_origin", "plane", "axis",
                                               "point"};

// The sub-assembly's ids in a copy of its data, as they are here: features (and what's named after them: bodies "f1.b0",
// faces "f1/f2:end", joint keys "f3@o1"), occurrences (paths "o1/o4", each step), components (under "component").
struct IdMap {
    std::map<std::string, std::string> features, occurrences, components;

    std::string path(const std::string& s) const
    {
        std::string out;
        size_t at = 0;
        while (at <= s.size()) {
            const size_t slash = s.find('/', at);
            const std::string step = s.substr(at, slash == std::string::npos ? std::string::npos : slash - at);
            const auto it = occurrences.find(step);
            if (it == occurrences.end())
                return {};
            out += (out.empty() ? "" : "/") + it->second;
            if (slash == std::string::npos)
                break;
            at = slash + 1;
        }
        return out;
    }
    static bool isPath(const std::string& s)
    {
        if (s.size() < 2 || s[0] != 'o')
            return false;
        for (size_t i = 0; i < s.size(); ++i) {
            const char c = s[i];
            if (c == '/') {
                if (i + 1 >= s.size() || s[i + 1] != 'o')
                    return false;
            } else if (c != 'o' && !std::isdigit(static_cast<unsigned char>(c))) {
                return false;
            }
        }
        return true;
    }
    std::string text(const std::string& s, const std::string& key) const
    {
        if (key == "component")
            if (const auto it = components.find(s); it != components.end())
                return it->second;
        if (isPath(s))
            if (const std::string p = path(s); !p.empty())
                return p;
        if (const auto it = features.find(s); it != features.end())
            return it->second;
        // A feature id leading something named after it.
        if (s.size() > 1 && s[0] == 'f') {
            size_t n = 1;
            while (n < s.size() && std::isdigit(static_cast<unsigned char>(s[n])))
                ++n;
            if (n > 1 && n < s.size() && (s[n] == '.' || s[n] == '/' || s[n] == ':' || s[n] == '@'))
                if (const auto it = features.find(s.substr(0, n)); it != features.end()) {
                    std::string rest = s.substr(n);
                    if (rest[0] == '@')   // (a joint key's prefix: an occurrence path)
                        if (const std::string p = path(rest.substr(1)); !p.empty())
                            rest = "@" + p;
                    return it->second + rest;
                }
        }
        return s;
    }
    Json json(const Json& j, const std::string& key = {}) const
    {
        if (j.is_string())
            return text(j.get<std::string>(), key);
        if (j.is_array()) {
            Json out = Json::array();
            for (const Json& x : j)
                out.push_back(json(x, key));
            return out;
        }
        if (j.is_object()) {
            Json out = Json::object();
            for (auto it = j.begin(); it != j.end(); ++it)
                out[it.key()] = json(it.value(), it.key());
            return out;
        }
        return j;
    }
};

} // namespace

Json applyFlexibleInsert(Document& doc, const fs::path& source, const Json& options)
{
    // (Its captured positions written into where it places things: its parts come in where it shows them, no Position
    // feature of its paths brought along.)
    const std::shared_ptr<const Definition> sub = [&] {
        auto baked = std::make_shared<Definition>(*Document::readDefinition(source));
        bakePositions(*baked);
        return baked;
    }();
    if (!sub->isAssembly())
        throw OpError("'flexible': " + source.filename().string() + " is a part: only an assembly's joints can move here");
    for (const FeaturePtr& f : sub->features)
        if (!kFlexibleTypes.count(f->type))
            throw OpError("'flexible': " + source.filename().string() + "'s " + f->type + " '" + f->name +
                          "' can't come across as this design's own: insert it rigid");
    if (!doc.path().empty()) {
        std::set<std::string> deps;
        dependenciesOf(source, deps);
        if (deps.count(canonicalPath(doc.path())))
            throw OpError(source.filename().string() + " contains this design: a design can't go inside itself");
    }
    const std::string previousActive = doc.definition()->activeComponent;
    const std::string wanted = options.value("name", source.stem().string());
    std::string base = wanted;
    if (const size_t colon = wanted.rfind(':'); colon != std::string::npos && colon > 0 && colon + 1 < wanted.size() &&
                                                wanted.find_first_not_of("0123456789", colon + 1) == std::string::npos)
        base = wanted.substr(0, colon);
    std::string componentName = base;
    for (int n = 2; doc.definition()->component(componentName); ++n)
        componentName = base + " (" + std::to_string(n) + ")";
    doc.beginTransaction("Insert " + wanted + " (flexible)");
    try {
        // Its own component, placed as an insert is.
        Json create{{"name", componentName}, {"activate", true}};
        if (options.contains("name"))
            create["occurrence_name"] = wanted;
        for (const char* k : {"parent", "transform", "grounded"})
            if (options.contains(k))
                create[k] = options[k];
        const Json made = doc.apply("component.create", create);
        const std::string top = made.at("id").get<std::string>(), topPath = made.at("path").get<std::string>();
        IdMap ids;
        ids.components[""] = top;
        // Its components and occurrences, parents first (an occurrence's parent is a component).
        std::set<std::string> placed;
        std::map<std::string, std::string> firstPath;   // a sub component -> where its first occurrence is here
        firstPath[""] = topPath;
        for (bool progress = true; progress;) {
            progress = false;
            for (const Occurrence& o : sub->occurrences) {
                if (placed.count(o.id) || !ids.components.count(o.parent))
                    continue;
                Json placedHere;
                const Json transform = Json::array({o.transform[0], o.transform[1], o.transform[2], o.transform[3], o.transform[4],
                                                    o.transform[5], o.transform[6], o.transform[7], o.transform[8], o.transform[9],
                                                    o.transform[10], o.transform[11]});
                if (!ids.components.count(o.component)) {
                    const Component* c = sub->component(o.component);
                    placedHere = doc.apply("component.create", {{"name", c ? c->name : o.name},
                                                                 {"parent", ids.components.at(o.parent)},
                                                                 {"occurrence_name", o.name},
                                                                 {"transform", transform},
                                                                 {"grounded", o.grounded}});
                    ids.components[o.component] = placedHere.at("id").get<std::string>();
                    ids.occurrences[o.id] = placedHere.at("occurrence").get<std::string>();
                } else {
                    placedHere = doc.apply("occurrence.add", {{"component", ids.components.at(o.component)},
                                                              {"parent", ids.components.at(o.parent)},
                                                              {"name", o.name},
                                                              {"transform", transform},
                                                              {"grounded", o.grounded}});
                    ids.occurrences[o.id] = placedHere.at("id").get<std::string>();
                }
                const std::string path = placedHere.at("path").get<std::string>();
                if (!firstPath.count(o.component))
                    firstPath[o.component] = path;
                placed.insert(o.id);
                progress = true;
            }
        }
        // Its features, in its timeline's order, each into its component here.
        Json first;
        for (const FeaturePtr& f : sub->features) {
            if (!ids.components.count(f->component))
                continue;   // (a component placed nowhere: nothing to build it for)
            doc.apply("component.activate", {{"component", ids.components.at(f->component)}});
            Json data = ids.json(f->data);
            if (f->type == "external_design") {
                data = f->data;   // (an inserted part's own data: its names are its own, not the sub-assembly's)
                data["source"] = resolveSource(f->data, source).generic_string();
                data.erase("relative");
                data = linkFields(data, doc.path());
            }
            Json add{{"type", f->type}, {"name", uniqueFeatureName(*doc.definition(), f->name)}, {"data", data}};
            if (f->type == "external_design")
                add["name_bodies"] = true;
            const Json added = doc.apply("feature.add", add);
            const std::string id = added.at("id").get<std::string>();
            ids.features[f->id] = id;
            if (f->type == "joint" && f->data.contains("locked_values")) {
                // Locked values are per solver instance, so both the feature id and its scope change on a flexible insert.
                Json locked = Json::object();
                for (auto value = f->data["locked_values"].begin(); value != f->data["locked_values"].end(); ++value) {
                    const std::string key = value.key();
                    const size_t at = key.find('@');
                    const std::string oldJoint = key.substr(0, at);
                    if (oldJoint.rfind(f->id, 0) != 0)
                        continue;
                    const std::string suffix = oldJoint.substr(f->id.size());   // a feature's additional mate, #m1 etc.
                    const std::string scope = at == std::string::npos ? std::string() : ids.path(key.substr(at + 1));
                    locked[id + suffix + "@" + (scope.empty() ? topPath : topPath + "/" + scope)] = value.value();
                }
                doc.apply("feature.edit", {{"feature", id}, {"data", {{"locked_values", std::move(locked)}}}});
            }
            if (f->suppressed)
                doc.apply("feature.suppress", {{"feature", id}, {"suppressed", true}});
            if (f->type == "external_design" && first.is_null())
                first = id;
        }
        // Where it had its parts and joints, here.
        Json poses = Json::object(), values = Json::object();
        for (const auto& [path, t] : sub->instancePoses)
            if (const std::string p = ids.path(path); !p.empty())
                poses[topPath + "/" + p] = Json::array({t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7], t[8], t[9], t[10], t[11]});
        for (const auto& [key, q] : sub->jointValues) {
            const size_t at = key.find('@');
            const std::string feature = key.substr(0, at);
            const auto fid = ids.features.find(feature);
            if (fid == ids.features.end())
                continue;
            const std::string prefix = at == std::string::npos ? std::string() : ids.path(key.substr(at + 1));
            values[fid->second + "@" + (prefix.empty() ? topPath : topPath + "/" + prefix)] = q;
        }
        if (!poses.empty() || !values.empty())
            doc.apply("assembly.pose", {{"poses", poses}, {"values", values}, {"label", "Insert " + wanted}});
        // Its own file noted, so Update brings that up to date too (its parts here are this design's own: updating them here
        // left the sub-assembly's file out of date).
        Json flexible = doc.definition()->extras.value("flexible_sources", Json::object());
        flexible[top] = linkFields(Json{{"source", canonicalPath(source)}}, doc.path());
        doc.apply("design.extra", {{"key", "flexible_sources"}, {"value", flexible}});
        doc.apply("component.activate", {{"component", previousActive}});
        doc.commitTransaction();
        return {{"occurrence", made.at("occurrence")}, {"path", topPath}, {"component", top}, {"feature", first},
                {"name", made.at("occurrence_name")}, {"component_name", made.at("name")}, {"flexible", true}};
    } catch (...) {
        doc.abortTransaction();
        throw;
    }
}

std::optional<Json> placeAgain(Document& doc, const fs::path& source, const std::string& configuration, const Json& options)
{
    if (options.value("flexible", false))
        return std::nullopt;
    const std::string wanted = canonicalPath(source);
    // occurrence.add replaces the definition. Keep this snapshot alive while
    // reading the matched feature after the op, including inside a held batch.
    const auto definition = doc.definition();
    for (const FeaturePtr& f : definition->features)
        if (f->type == "external_design" && !f->component.empty() && f->data.value("configuration", std::string()) == configuration &&
            f->data.value("simplify", Json()) == options.value("simplify", Json()) &&
            f->data.value("mirror", Json()) == options.value("mirror", Json()) &&   // (a mirrored insert is a component apart)
            !f->data.value("source", std::string()).empty() && canonicalPath(resolveSource(f->data, doc.path())) == wanted) {
            Json args{{"component", f->component}};
            for (const char* k : {"name", "parent", "transform", "grounded"})
                if (options.contains(k))
                    args[k] = options[k];
            const Json placed = doc.apply("occurrence.add", args);
            return Json{{"occurrence", placed.at("id")}, {"path", placed.at("path")}, {"component", f->component}, {"feature", f->id},
                        {"name", placed.at("name")}};
        }
    return std::nullopt;
}

std::string insertKey(const fs::path& source, const std::string& configuration, const Json& simplify, const Json& mirror)
{
    return canonicalPath(source) + "|" + configuration + (simplify.is_null() || simplify == false ? std::string() : "|" + simplify.dump()) +
           (mirror.is_null() ? std::string() : "|mirror:" + mirror.dump());
}

Json simplifyPrepared(Json prepared, const Json& spec)
{
    if (spec.is_null() || spec == false)
        return prepared;
    Json report;
    prepared["bodies"] = simplifyStoredBodies(prepared.at("bodies"), spec, report);
    prepared["simplify"] = spec;
    prepared["simplified"] = std::move(report);
    if (prepared["bodies"].empty())
        throw OpError("simplified, nothing of " + prepared.value("source_name", std::string("it")) + " was left");
    return prepared;
}

namespace {
// What's inserted here already, by insertKey: its feature and component.
std::map<std::string, std::pair<std::string, std::string>> insertedHere(const Definition& def, const fs::path& path)
{
    std::map<std::string, std::pair<std::string, std::string>> out;
    for (const FeaturePtr& f : def.features)
        if (f->type == "external_design" && !f->component.empty() && !f->data.value("source", std::string()).empty())
            out.emplace(insertKey(resolveSource(f->data, path), f->data.value("configuration", std::string()),
                                  f->data.value("simplify", Json()), f->data.value("mirror", Json())),
                        std::make_pair(f->id, f->component));
    return out;
}
std::string itemPath(const Json& item, size_t i)
{
    if (item.is_string())
        return item.get<std::string>();
    if (!item.is_object() || !item.contains("path") || !item["path"].is_string())
        throw OpError("item " + std::to_string(i + 1) + ": 'path' (the design's file) is missing");
    return item["path"].get<std::string>();
}
} // namespace

std::vector<InsertFile> insertFilesToRead(const Document& doc, const Json& items)
{
    if (!items.is_array())
        throw OpError("the items are a list");
    const auto here = insertedHere(*doc.definition(), doc.path());
    std::set<std::string> seen;
    std::vector<InsertFile> out;
    for (size_t i = 0; i < items.size(); ++i) {
        const Json& item = items[i];
        const fs::path path = itemPath(item, i);
        if (item.is_object() && item.value("flexible", false))
            continue;
        const std::string configuration = item.is_object() ? item.value("configuration", std::string()) : std::string();
        const Json simplify = item.is_object() ? item.value("simplify", Json()) : Json();
        const Json mirror = item.is_object() ? item.value("mirror", Json()) : Json();
        const std::string key = insertKey(path, configuration, simplify, mirror);
        if (here.count(key) || !seen.insert(key).second)
            continue;
        std::error_code ec;
        if (!fs::exists(path, ec))
            throw OpError("item " + std::to_string(i + 1) + ": no file " + path.string());
        out.push_back({path, configuration, simplify, mirror});
    }
    return out;
}

Json applyInsertMany(Document& doc, const Json& items, const std::map<std::string, Json>& prepared)
{
    if (!items.is_array())
        throw OpError("the items are a list");
    Json out = Json::array();
    if (items.empty())
        return out;
    auto here = insertedHere(*doc.definition(), doc.path());
    const Document::RegenHold hold(doc);
    doc.beginTransaction("Insert " + std::to_string(items.size()) + " designs");
    try {
        for (size_t i = 0; i < items.size(); ++i) {
            const Json& item = items[i];
            const fs::path path = itemPath(item, i);
            Json options = Json::object();
            if (item.is_object())
                for (const char* k : {"name", "parent", "transform", "grounded", "configuration", "flexible"})
                    if (item.contains(k) && !item[k].is_null())
                        options[k] = item[k];
            const std::string configuration = options.value("configuration", std::string());
            const Json simplify = item.is_object() ? item.value("simplify", Json()) : Json();
            const Json mirror = item.is_object() ? item.value("mirror", Json()) : Json();
            try {
                if (options.value("flexible", false)) {
                    if (!mirror.is_null())
                        throw OpError("a flexible insert can't be mirrored: insert it rigid");
                    out.push_back(applyFlexibleInsert(doc, path, options));
                    continue;
                }
                const std::string key = insertKey(path, configuration, simplify, mirror);
                if (const auto it = here.find(key); it != here.end()) {
                    Json args{{"component", it->second.second}};
                    for (const char* k : {"name", "parent", "transform", "grounded"})
                        if (options.contains(k))
                            args[k] = options[k];
                    const Json placed = doc.apply("occurrence.add", args);
                    out.push_back({{"occurrence", placed.at("id")}, {"path", placed.at("path")}, {"component", it->second.second},
                                   {"feature", it->second.first}, {"name", placed.at("name")}});
                    continue;
                }
                const auto p = prepared.find(key);
                if (p == prepared.end())
                    throw OpError(path.filename().string() + " wasn't read");
                const Json r = applyInsert(doc, p->second, options);
                here[key] = {r.at("feature").get<std::string>(), r.at("component").get<std::string>()};
                out.push_back(r);
            } catch (const OpError& e) {
                throw OpError("item " + std::to_string(i + 1) + " (" + path.filename().string() + "): " + e.what());
            }
        }
        doc.commitTransaction();
    } catch (...) {
        doc.abortTransaction();
        throw;
    }
    return out;
}

namespace {
const Occurrence& findOccurrence(const Definition& def, const std::string& which, std::string& path)
{
    for (const Occurrence& o : def.occurrences)
        if (o.name == which) {
            path = which;
            return o;
        }
    path = normalizePath(def, "", which, "occurrence");
    const std::string id = path.substr(path.rfind('/') == std::string::npos ? 0 : path.rfind('/') + 1);
    for (const Occurrence& o : def.occurrences)
        if (o.id == id)
            return o;
    throw OpError("no occurrence '" + which + "'");
}
FeaturePtr insertOf(const Definition& def, const std::string& component)
{
    for (const FeaturePtr& f : def.features)
        if (f->type == "external_design" && f->component == component)
            return f;
    return nullptr;
}
} // namespace

bool replaceNeedsRead(const Document& doc, const fs::path& source, const std::string& configuration, bool all)
{
    return all || !insertedHere(*doc.definition(), doc.path()).count(insertKey(source, configuration));   // (the full design)
}

Json replaceOccurrence(Document& doc, const std::string& occurrence, const fs::path& source, const Json& prepared,
                       const std::string& configuration, bool all)
{
    const DefinitionPtr def = doc.definition();
    std::string path;
    const Occurrence o = findOccurrence(*def, occurrence, path);
    const FeaturePtr old = insertOf(*def, o.component);
    if (!old)
        throw OpError("'occurrence': " + o.name + " isn't an inserted design (only those can be replaced)");
    if (!doc.path().empty()) {
        std::set<std::string> deps;
        dependenciesOf(source, deps);
        if (deps.count(canonicalPath(doc.path())) || canonicalPath(source) == canonicalPath(doc.path()))
            throw OpError(source.filename().string() + " contains this design: a design can't go inside itself");
    }
    size_t placements = 0;
    for (const Occurrence& x : def->occurrences)
        placements += x.component == o.component ? 1 : 0;
    const RegenResultPtr before = doc.result(true);
    const Document::RegenHold hold(doc);
    doc.beginTransaction("Replace " + o.name);
    Json out;
    try {
        const std::string key = insertKey(source, configuration);
        const auto here = insertedHere(*def, doc.path());
        const bool hereAlready = here.count(key) > 0 && here.at(key).second != o.component;
        if (!all && placements == 1 && hereAlready) {
            // Its only placement moves to the design placed here already; its old component, placed nowhere now, goes.
            doc.apply("occurrence.replace", {{"occurrence", path}, {"component", here.at(key).second}});
            doc.apply("component.delete", {{"component", o.component}});
            out = {{"component", here.at(key).second}, {"feature", here.at(key).first}};
        } else if (all || placements == 1) {
            if (prepared.is_null())
                throw OpError("the file wasn't read");
            // The component's inserted design swapped in place: every occurrence of it shows the new one.
            Json data = linkFields(prepared, doc.path());
            doc.apply("feature.edit", {{"feature", old->id}, {"data", data}, {"name_bodies", true}});
            const std::string wanted = prepared.value("source_name", source.stem().string());
            const Component* c = doc.definition()->component(o.component);
            if (c && c->name != wanted) {
                std::string name = wanted;
                for (int n = 2; doc.definition()->component(name) && doc.definition()->component(name)->id != o.component; ++n)
                    name = wanted + " (" + std::to_string(n) + ")";
                doc.apply("component.rename", {{"component", o.component}, {"name", name}});
            }
            if (old->name != wanted)
                doc.apply("feature.rename", {{"feature", old->id}, {"name", uniqueFeatureName(*doc.definition(), wanted)}});
            out = {{"component", o.component}, {"feature", old->id}};
        } else {
            std::string component, feature;
            if (const auto it = here.find(key); it != here.end()) {
                feature = it->second.first;
                component = it->second.second;
            } else {
                if (prepared.is_null())
                    throw OpError("the file wasn't read");
                Json options{{"parent", o.parent}};
                const Json made = applyInsert(doc, prepared, options);   // (placed once: that placement goes again, below)
                component = made.at("component").get<std::string>();
                feature = made.at("feature").get<std::string>();
                doc.apply("occurrence.replace", {{"occurrence", path}, {"component", component}});
                doc.apply("occurrence.delete", {{"occurrence", made.at("path")}});
                out = {{"component", component}, {"feature", feature}};
            }
            if (out.is_null()) {
                doc.apply("occurrence.replace", {{"occurrence", path}, {"component", component}});
                out = {{"component", component}, {"feature", feature}};
            }
        }
        doc.commitTransaction();
    } catch (...) {
        doc.abortTransaction();
        throw;
    }
    out["occurrence"] = o.id;
    out["path"] = path;
    out["joints"] = Json::array();
    out["moved"] = Json::array();
    if (before)
        if (const RegenResultPtr after = doc.result(true)) {
            const Json changes = assemblyChanges(*before, *after);
            out["joints"] = changes["joints"];
            out["moved"] = changes["moved"];
        }
    return out;
}

Json applyInsert(Document& doc, const Json& prepared, const Json& options)
{
    if (options.value("flexible", false))
        return applyFlexibleInsert(doc, prepared.at("source").get<std::string>(), options);
    const fs::path source = prepared.at("source").get<std::string>();
    if (!doc.path().empty()) {
        std::set<std::string> deps;
        dependenciesOf(source, deps);
        if (deps.count(canonicalPath(doc.path())))
            throw OpError(source.filename().string() + " contains this design: a design can't go inside itself");
    }
    const std::string previousActive = doc.definition()->activeComponent;
    // That source here already: its component placed once more.
    Json againOptions = options;
    if (prepared.contains("simplify"))
        againOptions["simplify"] = prepared["simplify"];
    // Mirrored (BaseFeature.cpp: the source's bodies mirrored when built, so Update keeps it so): a component of its own.
    const bool mirrored = prepared.contains("mirror") && !prepared["mirror"].is_null();
    if (mirrored) {
        try {
            features::mirrorPlaneOf(prepared["mirror"]);
        } catch (const FeatureError& e) {
            throw OpError(e.what());
        }
        againOptions["mirror"] = prepared["mirror"];
    }
    if (auto again = placeAgain(doc, source, prepared.value("configuration", std::string()), againOptions))
        return *again;
    const std::string wanted =
        options.value("name", prepared.value("source_name", std::string("Design")) + (mirrored ? std::string(" (Mirror)") : std::string()));
    // A name given is the occurrence's, as given (Fusion's "Shaft:1"); the component's is it without a trailing ":<n>", made
    // unique. Without one, the component is named for the design and its occurrence "<name>:1".
    std::string componentName = wanted;
    if (options.contains("name")) {
        const size_t colon = wanted.rfind(':');
        if (colon != std::string::npos && colon > 0 && colon + 1 < wanted.size() &&
            wanted.find_first_not_of("0123456789", colon + 1) == std::string::npos)
            componentName = wanted.substr(0, colon);
    }
    {   // (the same file inserted again as another component: simplified, or another configuration)
        const std::string base = componentName;
        for (int n = 2; doc.definition()->component(componentName); ++n)
            componentName = base + " (" + std::to_string(n) + ")";
    }
    doc.beginTransaction("Insert " + wanted);
    try {
        Json create{{"name", componentName}, {"activate", true}};
        if (options.contains("name"))
            create["occurrence_name"] = wanted;
        if (options.contains("parent"))
            create["parent"] = options["parent"];
        if (options.contains("transform"))
            create["transform"] = options["transform"];
        if (options.value("grounded", false))
            create["grounded"] = true;   // (where it's placed: nothing to solve first, as occurrence.ground would)
        const Json made = doc.apply("component.create", create);
        const Json added = doc.apply("feature.add", {{"type", "external_design"},
                                                     {"name", uniqueFeatureName(*doc.definition(), wanted)},
                                                     {"data", linkFields(prepared, doc.path())},
                                                     {"name_bodies", true}});
        const std::string id = added.at("id").get<std::string>();
        doc.apply("component.activate", {{"component", previousActive}});
        const std::string path = made.at("path").get<std::string>();
        doc.commitTransaction();
        return {{"occurrence", made.at("occurrence")}, {"path", path}, {"component", made.at("id")}, {"feature", id},
                {"name", made.at("occurrence_name")}, {"component_name", made.at("name")}};
    } catch (...) {
        doc.abortTransaction();
        throw;
    }
}

namespace {

std::string fnv1a(const std::string& s)
{
    uint64_t h = 1469598103934665603ull;
    for (const unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    std::ostringstream out;
    out << std::hex << std::setw(16) << std::setfill('0') << h;
    return out.str();
}

std::string occurrencePath(const Definition& def, const Occurrence& o)
{
    std::string path = o.id;
    for (const Occurrence* p = def.occurrence(o.parent); p; p = def.occurrence(p->parent))
        path = p->id + "/" + path;
    return path;
}

bool sameFile(const fs::path& a, const fs::path& b)
{
    return canonicalPath(a) == canonicalPath(b);
}

} // namespace

Json assembliesUsing(const fs::path& part, const fs::path& folder)
{
    Json out = Json::array();
    std::error_code ec;
    if (part.empty() || folder.empty() || !fs::is_directory(folder, ec))
        return out;
    int looked = 0;
    for (auto it = fs::recursive_directory_iterator(folder, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (it.depth() > 4) {
            it.disable_recursion_pending();
            continue;
        }
        const fs::path f = it->path();
        if (f.extension() != ".cca" || f.parent_path().filename().string().find(".versions") != std::string::npos)
            continue;
        if (++looked > 400)
            break;
        try {
            const auto def = Document::readDefinition(f);
            std::set<std::string> comps;
            forReferences(*def, [&](const FeatureDef& r) {
                if (r.type == "external_design" && sameFile(resolveSource(r.data, f), part))
                    comps.insert(r.component);
            });
            if (comps.empty())
                continue;
            Json occurrences = Json::array(), sketches = Json::array();
            for (const Occurrence& o : def->occurrences)
                if (comps.count(o.component))
                    occurrences.push_back({{"path", occurrencePath(*def, o)}, {"name", o.name}});
            for (const FeaturePtr& s : def->features)
                if (s->type == "sketch")
                    sketches.push_back({{"id", s->id}, {"name", s->name}, {"reference", s->data.value("reference", false)}});
            out.push_back({{"path", canonicalPath(f)}, {"name", f.stem().string()}, {"occurrences", std::move(occurrences)}, {"sketches", std::move(sketches)}});
        } catch (const std::exception&) {
        }
    }
    return out;
}

Json assemblySketchData(const fs::path& assembly, const std::string& sketch, const fs::path& part, const std::string& occurrence)
{
    std::error_code ec;
    if (!fs::exists(assembly, ec))
        throw OpError("can't find " + assembly.string());
    auto a = Document::open(assembly, false);
    const RegenResultPtr r = a->result(true);
    if (!r || !r->finalState || !r->definition)
        throw OpError("can't build " + assembly.filename().string());
    const Definition& def = *r->definition;
    const FeaturePtr sk = def.sketchFeature(sketch);
    if (!sk || sk->type != "sketch")
        throw OpError("no sketch '" + sketch + "' in " + assembly.filename().string());
    std::set<std::string> comps;
    forReferences(def, [&](const FeatureDef& f) {
        if (f.type == "external_design" && sameFile(resolveSource(f.data, assembly), part))
            comps.insert(f.component);
    });
    if (comps.empty())
        throw OpError(part.filename().string() + " isn't in " + assembly.filename().string() + " (insert it there first)");
    const Assembly* as = r->assembly.get();
    if (!as)
        throw OpError(assembly.filename().string() + " has nothing placed");
    int inst = -1;
    for (size_t i = 0; i < as->instances.size() && i < as->poses.size(); ++i)
        if (comps.count(as->instances[i].component) && (occurrence.empty() || as->instances[i].path == occurrence)) {
            inst = int(i);
            break;
        }
    if (inst < 0)
        throw OpError("no occurrence '" + occurrence + "' of " + part.filename().string() + " in " + assembly.filename().string());
    const auto geo = r->finalState->sketches.find(sk->id);
    if (geo == r->finalState->sketches.end() || !geo->second)
        throw OpError(sk->name + " isn't built in " + assembly.filename().string() + " (rolled back or suppressed?)");
    // Its plane, from its component (where it's built) to the world, then into the part where it's placed.
    int sketchInst = 0;
    if (const auto it = as->ofComponent.find(sk->component); it != as->ofComponent.end() && !it->second.empty())
        sketchInst = it->second.front();
    const cc::assembly::Xform rel = as->poses[size_t(inst)].inverse() * as->poses[size_t(sketchInst)];
    const gp_Ax3& f = geo->second->frame;
    const auto vec = [](const gp_XYZ& v) { return cc::assembly::Vec3(v.X(), v.Y(), v.Z()); };
    const auto json = [](const cc::assembly::Vec3& v) {
        Json j = Json::array();
        for (int k = 0; k < 3; ++k) {
            const double x = std::round(v[k] * 1e9) / 1e9;
            j.push_back(x == 0 ? 0.0 : x);
        }
        return j;
    };
    const Json frame{{"origin", json(rel.apply(vec(f.Location().XYZ())))},
                     {"x", json(rel.r * vec(f.XDirection().XYZ()))},
                     {"normal", json(rel.r * vec(f.Direction().XYZ()))}};
    Json curves = Json::array();
    for (const features::ProjectedCurve& c : features::sketchCurvesOf(*geo->second))
        curves.push_back(features::projectedCurveJson(c));
    const std::string hash = fnv1a(frame.dump() + curves.dump());
    return {{"plane", {{"frame", frame}}},
            {"projection", {{"id", "asm"}, {"curves", std::move(curves)}, {"locked", true}}},
            {"from_assembly",
             {{"source", canonicalPath(assembly)},
              {"assembly_name", assembly.stem().string()},
              {"sketch", sk->name},
              {"sketch_id", sk->id},
              {"occurrence", as->instances[size_t(inst)].path},
              {"hash", hash}}}};
}

Json insertAssemblySketch(Document& doc, const fs::path& assembly, const std::string& sketch, const std::string& occurrence, const std::string& name)
{
    if (doc.path().empty())
        throw OpError("save this design first: the assembly finds it by its file");
    const Json made = assemblySketchData(assembly, sketch, doc.path(), occurrence);
    const Json data{{"plane", made["plane"]},
                    {"points", Json::object()},
                    {"curves", Json::array()},
                    {"constraints", Json::array()},
                    {"dimensions", Json::array()},
                    {"projections", Json::array({made["projection"]})},
                    {"from_assembly", linkFields(made["from_assembly"], doc.path())}};
    const std::string wanted = name.empty() ? made["from_assembly"]["sketch"].get<std::string>() : name;
    const Json added = doc.apply("feature.add", {{"type", "sketch"}, {"name", uniqueFeatureName(*doc.definition(), wanted)}, {"data", data}});
    return {{"feature", added.at("id")}, {"name", added.value("name", wanted)}};
}

// An assembly sketch brought to the assembly's now: its plane and the assembly's curves (what was drawn here besides stays).
// True if it changed.
bool refreshAssemblySketch(Document& doc, const FeatureDef& f)
{
    const Json& from = f.data.at("from_assembly");
    const fs::path source = resolveSource(from, doc.path());
    const Json made = assemblySketchData(source, from.value("sketch_id", from.value("sketch", std::string())), doc.path(),
                                         from.value("occurrence", std::string()));
    if (made["from_assembly"]["hash"] == from.value("hash", Json()))
        return false;
    Json projections = Json::array();
    bool placed = false;
    for (const Json& pj : f.data.value("projections", Json::array()))
        if (pj.value("locked", false) && pj.value("id", std::string()) == made["projection"]["id"].get<std::string>()) {
            projections.push_back(made["projection"]);
            placed = true;
        } else {
            projections.push_back(pj);
        }
    if (!placed)
        projections.push_back(made["projection"]);
    doc.apply("feature.edit", {{"feature", f.id},
                               {"data", {{"plane", made["plane"]}, {"projections", projections}, {"from_assembly", linkFields(made["from_assembly"], doc.path())}}}});
    return true;
}

Json listReferences(const Document& doc)
{
    return listReferences(*doc.definition(), doc.path());
}

Json listReferences(const Definition& definition, const fs::path& path, bool recursiveStatus)
{
    Json out = Json::array();
    forReferences(definition, [&](const FeatureDef& f) {
        const fs::path source = resolveSource(f.data, path);
        const std::string current = fileVersion(source);
        const std::string stored = f.data.value("version", std::string());
        const bool pinned = f.data.value("pinned", false);
        std::string state = "current";
        std::set<std::string> seen;
        if (current.empty())
            state = "missing";
        else if (pinned)
            state = "pinned";
        else if (!versionCurrent(source, stored, alsoVersion(definition, f.id)) || (recursiveStatus && staleUnder(source, seen)))
            state = "out_of_date";
        Json j{{"id", f.id},           {"name", f.name},      {"type", f.type},    {"component", f.component}, {"path", source.generic_string()},
               {"version", stored},    {"current", current},  {"pinned", pinned},  {"state", state}};
        if (f.data.contains("pinned_version"))
            j["pinned_version"] = f.data["pinned_version"];
        out.push_back(std::move(j));
    });
    // Sketches taken in from an assembly (not a reference that the files' dependencies follow: the assembly inserts this design).
    for (const FeaturePtr& f : definition.features) {
        if (f->type != "sketch" || !f->data.contains("from_assembly") || !f->data["from_assembly"].is_object())
            continue;
        const Json& from = f->data["from_assembly"];
        const fs::path source = resolveSource(from, path);
        const std::string stored = from.value("hash", std::string());
        std::error_code ec;
        const std::string state = fs::exists(source, ec) ? "linked" : "missing";
        out.push_back({{"id", f->id},       {"name", f->name},   {"type", "assembly_sketch"}, {"component", f->component}, {"path", source.generic_string()},
                       {"version", stored}, {"current", stored}, {"pinned", false},           {"state", state}});
    }
    return out;
}

Json assemblyChanges(const RegenResult& before, const RegenResult& after)
{
    // What an update did to how the parts are held: each joint (mate, rigid group, motion link) whose references were lost or
    // found only by their shape, or that fails or warns now and didn't, and each occurrence that moved.
    Json joints = Json::array(), moved = Json::array();
    if (!after.definition)
        return {{"joints", joints}, {"moved", moved}};
    auto recordOf = [](const RegenResult& r, const std::string& id) -> const FeatureRecord* {
        if (!r.definition)
            return nullptr;
        for (size_t i = 0; i < r.definition->features.size() && i < r.records.size(); ++i)
            if (r.definition->features[i]->id == id)
                return &r.records[i];
        return nullptr;
    };
    auto weak = [](const std::string& how) { return how == "geometry" || how == "ambiguous" || how == "lost"; };
    for (const FeaturePtr& f : after.definition->features) {
        if (f->type != "joint" && f->type != "rigid_group" && f->type != "motion_link")
            continue;
        const FeatureRecord* now = recordOf(after, f->id);
        const FeatureRecord* was = recordOf(before, f->id);
        if (!now)
            continue;
        Json changes = Json::array();
        using S = FeatureRecord::Status;
        const std::string message = now->messages.empty() ? std::string() : now->messages.front();
        if (now->status == S::Error && (!was || was->status != S::Error))
            changes.push_back({{"what", "error"}, {"detail", message.empty() ? std::string("it can't hold now") : message}});
        else if (now->status == S::Warning && (!was || was->status == S::Ok))
            changes.push_back({{"what", "warning"}, {"detail", message}});
        for (const Json& r : now->refs) {
            const std::string how = r.value("how", std::string());
            if (!weak(how))
                continue;
            std::string had;
            if (was)
                for (const Json& o : was->refs)
                    if (o.value("field", std::string()) == r.value("field", std::string()) && o.value("index", -1) == r.value("index", -1))
                        had = o.value("how", std::string());
            if (weak(had))
                continue;   // (it was already so: not this update's doing)
            const std::string field = r.value("field", std::string());
            changes.push_back({{"what", how == "lost" ? "lost" : "weak"},
                               {"field", field},
                               {"detail", how == "lost"        ? "'" + field + "': what it was on is gone"
                                          : how == "ambiguous" ? "'" + field + "': more than one place fits: check it took the right one"
                                                               : "'" + field + "': found only by its shape: check it's the right one"}});
        }
        // A warning that's about a reference says what the reference's own entry says better.
        const bool refChanged = std::any_of(changes.begin(), changes.end(), [](const Json& c) { return c.contains("field"); });
        if (refChanged)   // (and an error about a reference: the reference's entry says it)
            changes.erase(std::remove_if(changes.begin(), changes.end(),
                                         [](const Json& c) {
                                             return c["what"] == "warning" ||
                                                    (c["what"] == "error" && c.value("detail", std::string()).rfind("'", 0) == 0);
                                         }),
                          changes.end());
        if (!changes.empty())
            joints.push_back({{"feature", f->id}, {"name", f->name}, {"type", f->type}, {"changes", std::move(changes)}});
    }
    if (before.assembly && after.assembly)
        for (size_t i = 1; i < after.assembly->instances.size() && i < after.assembly->poses.size(); ++i) {
            const AssemblyInstance& in = after.assembly->instances[i];
            const int j = before.assembly->instanceOf(in.path);
            if (j < 0 || size_t(j) >= before.assembly->poses.size())
                continue;
            const auto& a = before.assembly->poses[size_t(j)];
            const auto& b = after.assembly->poses[i];
            const double distance = (b.p - a.p).norm();
            const double angle = cc::assembly::rotationVector(a.r.transpose() * b.r).norm() * 180.0 / 3.14159265358979323846;
            if (distance < 1e-4 && angle < 1e-4)
                continue;
            const Occurrence* o = after.definition->occurrence(in.occurrence);
            Json held = Json::array();   // the joints that place it
            for (size_t k = 0; k < after.assembly->joints.size() && k < after.assembly->model.joints.size(); ++k) {
                const auto& J = after.assembly->model.joints[k];
                if (J.a == int(i) || J.b == int(i)) {
                    const std::string id = after.assembly->joints[k].feature;
                    if (std::find(held.begin(), held.end(), Json(id)) == held.end())
                        held.push_back(id);
                }
            }
            moved.push_back({{"occurrence", in.path}, {"name", o ? o->name : in.path}, {"distance", distance}, {"angle", angle}, {"joints", held}});
        }
    return {{"joints", std::move(joints)}, {"moved", std::move(moved)}};
}

Json updateReferences(Document& doc, const std::string& ref, bool recurse, bool includeSketches, const std::atomic<bool>* stop,
                      const std::function<void(const std::string&)>& step)
{
    doc.requireWritable();
    Timed whole("update_references on " + doc.definition()->name + " (all of it)");
    Json updated = Json::array(), missing = Json::array();
    const RegenResultPtr before = doc.result(true);
    std::vector<FeaturePtr> targets, sketches;
    const auto fromAssembly = [](const FeaturePtr& f) { return f && f->type == "sketch" && f->data.contains("from_assembly"); };
    if (!ref.empty() && fromAssembly(doc.definition()->feature(ref))) {
        sketches.push_back(doc.definition()->feature(ref));
    } else if (!ref.empty()) {
        FeaturePtr f;
        referenceFeature(doc, ref, f);
        if (f->data.value("pinned", false))
            throw OpError(f->name + " is pinned: unpin it to update it");
        targets.push_back(f);
    } else {
        for (const FeaturePtr& f : doc.definition()->features)
            if (isReferenceType(f->type) && !f->data.value("source", std::string()).empty() && !f->data.value("pinned", false))
                targets.push_back(f);
            else if (includeSketches && fromAssembly(f))
                sketches.push_back(f);
    }
    Refresh ctx;
    if (!doc.path().empty())
        ctx.seen.insert(canonicalPath(doc.path()));
    ctx.stop = stop;
    ctx.step = step;
    std::error_code ec;
    const Document::RegenHold hold(doc);   // (one rebuild for them all)
    doc.beginTransaction("Update references");
    try {
        // The flexible sub-assemblies' own files first (their parts are this design's own, updated below; their files hold them
        // too, and skipping them left them out of date).
        if (recurse && ref.empty())
            for (const fs::path& flex : flexibleSources(*doc.definition(), doc.path()))
                refreshFile(flex, ctx);
        for (const FeaturePtr& f : targets) {
            const fs::path source = resolveSource(f->data, doc.path());
            if (!fs::exists(source, ec)) {
                if (!ref.empty())
                    throw OpError("can't find " + source.string());
                missing.push_back(f->name);
                continue;
            }
            // (A source shared by several references is only refreshed the once: ctx.seen.)
            if (refreshReference(doc, *f, source, recurse, ctx))
                updated.push_back(f->name);
        }
        for (const FeaturePtr& f : sketches) {
            const fs::path source = resolveSource(f->data["from_assembly"], doc.path());
            if (!fs::exists(source, ec)) {
                if (!ref.empty())
                    throw OpError("can't find " + source.string());
                missing.push_back(f->name);
                continue;
            }
            if (refreshAssemblySketch(doc, *f))
                updated.push_back(f->name);
        }
        // Mates made before an inserted design's faces kept their own names found their faces by shape: where it's exact, they're
        // stored again by the names now (no warning, and found by name from here on).
        std::optional<Timed> waited(std::in_place, "rebuild after the update");
        const RegenResultPtr now = doc.result(true);
        waited.reset();
        if (now && now->finalState)
            for (const FeaturePtr& f : doc.definition()->features) {
                if (f->type != "joint" && f->type != "rigid_group" && f->type != "joint_origin")
                    continue;
                Json data = f->data;
                if (rebindExactReferences(data, *now->finalState))
                    doc.apply("feature.edit", {{"feature", f->id}, {"data", data}});
            }
        doc.commitTransaction();
    } catch (...) {
        doc.abortTransaction();
        throw;
    }
    Json out{{"updated", std::move(updated)}, {"missing", std::move(missing)}, {"levels", std::move(ctx.levels)}, {"built_sources", std::move(ctx.builtSources)},
             {"in_memory", std::move(ctx.inMemory)}, {"patched", std::move(ctx.patched)}};
    // What it did to the joints and where the parts stand (SolidWorks' mate errors after a part changes): said, to be put right.
    if (!out["updated"].empty() && before)
        if (const RegenResultPtr after = doc.result(true)) {
            const Json changes = assemblyChanges(*before, *after);
            out["joints"] = changes["joints"];
            out["moved"] = changes["moved"];
        }
    if (!out.contains("joints")) {
        out["joints"] = Json::array();
        out["moved"] = Json::array();
    }
    return out;
}

void pinReference(Document& doc, const std::string& ref, bool pinned, std::optional<int> version)
{
    FeaturePtr f;
    referenceFeature(doc, ref, f);
    if (!version) {
        Json data{{"pinned", pinned}};
        doc.apply("feature.edit", {{"feature", f->id}, {"data", data}});
        return;
    }
    const fs::path source = resolveSource(f->data, doc.path());
    const fs::path file = projectVersionPath(source, *version);
    std::error_code ec;
    if (!fs::exists(file, ec))
        throw OpError("no version " + std::to_string(*version) + " of " + source.filename().string());
    Json data = prepareExternal(file);
    data.erase("_built");
    data["source"] = f->data["source"];
    data["pinned"] = true;
    data["pinned_version"] = *version;
    doc.beginTransaction("Pin " + f->name);
    try {
        doc.apply("feature.edit", {{"feature", f->id}, {"data", data}, {"name_bodies", true}});
        doc.commitTransaction();
    } catch (...) {
        doc.abortTransaction();
        throw;
    }
}

void breakReference(Document& doc, const std::string& ref)
{
    FeaturePtr f;
    referenceFeature(doc, ref, f);
    doc.apply("feature.edit", {{"feature", f->id}, {"data", {{"source", ""}, {"relative", ""}, {"version", ""}, {"pinned", false}}}});
}

Json applyDerive(Document& doc, const fs::path& path, const Json& options)
{
    std::error_code ec;
    if (!fs::exists(path, ec))
        throw OpError("no file " + path.string());
    if (!doc.path().empty()) {
        std::set<std::string> deps;
        dependenciesOf(path, deps);
        if (deps.count(canonicalPath(doc.path())))
            throw OpError(path.filename().string() + " contains this design: a design can't derive from itself");
    }
    Json asked = options;
    asked.erase("name");
    Json params = Json::array(), sketches = Json::array();
    Json data = deriveData(path, asked, params, sketches);
    if (data["bodies"].empty() && params.empty() && sketches.empty())
        throw OpError("nothing asked for");
    const std::string wanted = options.value("name", std::string("Derive ") + path.stem().string());
    doc.beginTransaction(wanted);
    try {
        const Json added = doc.apply("feature.add", {{"type", "derive"}, {"name", uniqueFeatureName(*doc.definition(), wanted)}, {"data", linkFields(data, doc.path())},
                                                     {"name_bodies", true}});
        const std::string id = added.at("id").get<std::string>();
        Json ids = Json::array();
        bodyIds(id, data["bodies"], ids);
        Json paramNames = Json::array();
        for (const Json& p : params) {
            const std::string name = p["name"].get<std::string>();
            if (doc.definition()->params.contains(name))
                doc.apply("param.set", {{"name", name}, {"expression", p["expression"]}});
            else
                doc.apply("param.add", {{"name", name}, {"expression", p["expression"]}, {"unit", p["unit"]}, {"comment", "from " + path.filename().string()}});
            paramNames.push_back(name);
        }
        Json sketchIds = Json::array();
        for (const Json& s : sketches) {
            const Json made = doc.apply("feature.add", {{"type", "sketch"}, {"name", uniqueFeatureName(*doc.definition(), s["name"].get<std::string>())}, {"data", s["data"]}});
            sketchIds.push_back(made.at("id"));
        }
        doc.commitTransaction();
        return {{"feature", id}, {"bodies", ids}, {"params", paramNames}, {"sketches", sketchIds}};
    } catch (...) {
        doc.abortTransaction();
        throw;
    }
}

// ---- Projects

fs::path projectVersionPath(const fs::path& file, int version)
{
    const std::string ext = isDesignExtension(file.extension().string()) ? file.extension().string() : std::string(".ccd");
    return file.parent_path() / ".versions" / file.stem() / ("v" + std::to_string(version) + ext);
}

fs::path projectFile(const fs::path& folder, const std::string& name)
{
    std::error_code ec;
    for (const char* ext : {".ccd", ".cca"})
        if (fs::exists(folder / (name + ext), ec))
            return folder / (name + ext);
    return folder / (name + ".ccd");
}

Json listProject(const fs::path& folder)
{
    std::error_code ec;
    if (!fs::is_directory(folder, ec))
        throw OpError("no folder " + folder.string());
    // Unix seconds. (A file's clock has an epoch of its own: on Windows, 1601, which read as the year 2395.)
    const auto seconds = [](const fs::file_time_type& t) {
        const auto sinceNow = t - fs::file_time_type::clock::now();
        const auto when = std::chrono::system_clock::now() + std::chrono::duration_cast<std::chrono::system_clock::duration>(sinceNow);
        return std::chrono::duration_cast<std::chrono::seconds>(when.time_since_epoch()).count();
    };
    std::vector<std::pair<int64_t, Json>> entries;
    for (const fs::directory_entry& e : fs::directory_iterator(folder, ec)) {
        if (!e.is_regular_file(ec) || !isDesignExtension(e.path().extension().string()))
            continue;
        const int64_t modified = seconds(fs::last_write_time(e.path(), ec));
        Json j{{"name", e.path().stem().string()}, {"path", e.path().generic_string()}, {"modified", modified}, {"size", fs::file_size(e.path(), ec)},
               {"kind", e.path().extension() == ".cca" ? "assembly" : "part"}};
        const fs::path thumb = folder / ".thumbnails" / (e.path().stem().string() + ".png");
        if (fs::exists(thumb, ec))
            j["thumbnail"] = thumb.generic_string();
        Json versions = Json::array();
        std::vector<int> numbers;
        const fs::path dir = folder / ".versions" / e.path().stem();
        if (fs::is_directory(dir, ec))
            for (const fs::directory_entry& v : fs::directory_iterator(dir, ec)) {
                const std::string stem = v.path().stem().string();
                if (isDesignExtension(v.path().extension().string()) && stem.size() > 1 && stem[0] == 'v')
                    numbers.push_back(std::atoi(stem.c_str() + 1));
            }
        std::sort(numbers.rbegin(), numbers.rend());
        for (int n : numbers) {
            const fs::path file = projectVersionPath(e.path(), n);
            Json one{{"n", n}, {"path", file.generic_string()}, {"modified", seconds(fs::last_write_time(file, ec))}};
            std::ifstream note(fs::path(file).replace_extension(".txt"));
            std::string comment;
            if (note && std::getline(note, comment) && !comment.empty())
                one["comment"] = comment;
            versions.push_back(std::move(one));
        }
        j["versions"] = std::move(versions);
        entries.push_back({modified, std::move(j)});
    }
    std::stable_sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    Json out = Json::array();
    for (auto& [t, j] : entries)
        out.push_back(std::move(j));
    return out;
}

int saveToProject(Document& doc, const fs::path& folder, const std::string& name, const std::string& comment)
{
    doc.requireWritable();
    if (name.empty() || name.find_first_of("/\\:*?\"<>|") != std::string::npos)
        throw OpError("'name': a file name");
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (ec)
        throw OpError("can't make " + folder.string());
    const bool assembly = doc.definition()->isAssembly();
    const fs::path file = folder / (name + designExtension(assembly));
    if (fs::exists(folder / (name + designExtension(!assembly)), ec))
        throw OpError("'name': there's already " + std::string(assembly ? "a part" : "an assembly") + " called " + name + " here");
    doc.save(file);
    int next = 1;
    const fs::path dir = folder / ".versions" / name;
    fs::create_directories(dir, ec);
    for (const fs::directory_entry& v : fs::directory_iterator(dir, ec)) {
        const std::string stem = v.path().stem().string();
        if (isDesignExtension(v.path().extension().string()) && stem.size() > 1 && stem[0] == 'v')
            next = std::max(next, std::atoi(stem.c_str() + 1) + 1);
    }
    const fs::path keep = projectVersionPath(file, next);
    fs::copy_file(file, keep, fs::copy_options::overwrite_existing, ec);
    if (ec)
        throw OpError("couldn't keep the version: " + ec.message());
    if (!comment.empty()) {
        std::ofstream note(fs::path(keep).replace_extension(".txt"));
        note << comment << "\n";
    }
    return next;
}

namespace {

void checkProjectName(const std::string& name)
{
    if (name.empty() || name.find_first_of("/\\:*?\"<>|") != std::string::npos)
        throw OpError("'name': a file name");
}

} // namespace

namespace {

// The reference's source, pointed at `to`, if it was `from` (as seen from the design at docPath).
bool relinkData(Json& data, const fs::path& docPath, const std::string& from, const fs::path& to)
{
    if (!data.is_object() || data.value("source", std::string()).empty() || canonicalPath(resolveSource(data, docPath)) != from)
        return false;
    data["source"] = canonicalPath(to);
    std::error_code ec;
    const fs::path rel = docPath.empty() ? fs::path() : fs::relative(to, docPath.parent_path(), ec);
    if (!ec && !rel.empty())
        data["relative"] = rel.generic_string();
    else
        data.erase("relative");
    return true;
}

} // namespace

std::vector<fs::path> renameInProject(const fs::path& folder, const std::string& name, const std::string& newName, const fs::path& projectRoot,
                                      const std::vector<fs::path>& leave)
{
    checkProjectName(newName);
    std::error_code ec;
    const fs::path file = projectFile(folder, name), target = folder / (newName + file.extension().string());
    if (!fs::exists(file, ec))
        throw OpError("no design " + name + " in " + folder.string());
    if (fs::exists(projectFile(folder, newName), ec))
        throw OpError("there's already a design called " + newName);
    const std::string from = canonicalPath(file);
    const auto gitRoot = gitProjectRoot(file);
    fs::rename(file, target, ec);
    if (ec)
        throw OpError("couldn't rename it: " + ec.message());
    fs::rename(folder / ".versions" / name, folder / ".versions" / newName, ec);
    fs::rename(folder / ".thumbnails" / (name + ".png"), folder / ".thumbnails" / (newName + ".png"), ec);
    // What used it follows it, rather than finding it missing. (Old versions stay as they were saved.)
    std::vector<fs::path> changed;
    std::set<std::string> skip;
    for (const fs::path& p : leave)
        skip.insert(canonicalPath(p));
    const fs::path root = !gitRoot.empty() ? gitRoot : (projectRoot.empty() ? folder : projectRoot);
    for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (it->is_directory(ec) && it->path().filename().string().rfind('.', 0) == 0) {
            it.disable_recursion_pending();   // .versions, .thumbnails
            continue;
        }
        if (!it->is_regular_file(ec) || !isDesignExtension(it->path().extension().string()) || skip.count(canonicalPath(it->path())))
            continue;
        try {
            Json j = Json::parse(Document::readDesignText(it->path()));
            bool any = false;
            for (Json& f : j["features"]) {
                if (isReferenceType(f.value("type", std::string())))
                    any = relinkData(f["data"], it->path(), from, target) || any;
                else if (f.value("type", std::string()) == "sketch" && f["data"].contains("from_assembly"))
                    any = relinkData(f["data"]["from_assembly"], it->path(), from, target) || any;
            }
            if (j.contains("extras") && j["extras"].contains("flexible_sources"))
                for (auto& data : j["extras"]["flexible_sources"])
                    any = relinkData(data, it->path(), from, target) || any;
            if (any) {
                if (const auto project = gitProjectRoot(it->path()); !project.empty())
                    projectLinks(j, it->path(), it->path(), project);
                Document::writeDesignText(it->path(), j.dump(1));
                changed.push_back(it->path());
            }
        } catch (const std::exception&) {
            // Not a design we can read: left as it is.
        }
    }
    return changed;
}

int relinkReferences(Document& doc, const fs::path& from, const fs::path& to)
{
    const std::string wanted = canonicalPath(from);
    std::vector<std::pair<std::string, Json>> edits;
    for (const FeaturePtr& f : doc.definition()->features) {
        if (f->type == "sketch" && f->data.contains("from_assembly")) {
            Json data = f->data["from_assembly"];
            if (relinkData(data, doc.path(), wanted, to)) edits.push_back({f->id, Json{{"from_assembly", data}}});
            continue;
        }
        if (!isReferenceType(f->type))
            continue;
        Json data = f->data;
        if (relinkData(data, doc.path(), wanted, to))
            edits.push_back({f->id, Json{{"source", data["source"]}, {"relative", data.contains("relative") ? data["relative"] : Json()}}});
    }
    Json flexible = doc.definition()->extras.value("flexible_sources", Json::object());
    int changed = 0;
    for (auto& data : flexible)
        if (relinkData(data, doc.path(), wanted, to)) ++changed;
    if (edits.empty() && !changed)
        return 0;
    doc.beginTransaction("Relink " + to.stem().string());
    try {
        for (const auto& [id, patch] : edits)
            doc.apply("feature.edit", Json{{"feature", id}, {"data", patch}});
        if (changed)
            doc.apply("design.extra", {{"key", "flexible_sources"}, {"value", flexible}});
    } catch (...) {
        doc.abortTransaction();
        throw;
    }
    doc.commitTransaction();
    return int(edits.size()) + changed;
}

void deleteFromProject(const fs::path& folder, const std::string& name)
{
    std::error_code ec;
    const fs::path file = projectFile(folder, name);
    if (!fs::exists(file, ec))
        throw OpError("no design " + name + " in " + folder.string());
    if (!fs::remove(file, ec) || ec)
        throw OpError("couldn't delete it: " + ec.message());
    fs::remove_all(folder / ".versions" / name, ec);
    fs::remove(folder / ".thumbnails" / (name + ".png"), ec);
}

int promoteVersion(const fs::path& folder, const std::string& name, int version)
{
    std::error_code ec;
    const fs::path file = projectFile(folder, name);
    const fs::path from = projectVersionPath(file, version);
    if (!fs::exists(from, ec))
        throw OpError("no version " + std::to_string(version) + " of " + name);
    int next = 1;
    const fs::path dir = folder / ".versions" / name;
    for (const fs::directory_entry& v : fs::directory_iterator(dir, ec)) {
        const std::string stem = v.path().stem().string();
        if (isDesignExtension(v.path().extension().string()) && stem.size() > 1 && stem[0] == 'v')
            next = std::max(next, std::atoi(stem.c_str() + 1) + 1);
    }
    const fs::path keep = projectVersionPath(file, next);
    fs::copy_file(from, keep, fs::copy_options::overwrite_existing, ec);
    if (ec)
        throw OpError("couldn't keep the version: " + ec.message());
    fs::copy_file(from, file, fs::copy_options::overwrite_existing, ec);
    if (ec)
        throw OpError("couldn't make it current: " + ec.message());
    std::ofstream note(fs::path(keep).replace_extension(".txt"));
    note << "From version " << version << "\n";
    return next;
}

fs::path referenceSourcePath(const Json& data, const fs::path& docPath)
{
    return resolveSource(data, docPath);
}

} // namespace cc::doc

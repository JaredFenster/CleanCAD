#include "cc/doc/Regen.h"
#include "cc/doc/Tendon.h"
#include "cc/doc/Deformation.h"
#include "cc/doc/MainThread.h"
#include "cc/doc/Progress.h"
#include "cc/doc/StateFile.h"
#include "cc/kernel/Faults.h"

#include <optional>

#include <BRep_Tool.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_OffsetSurface.hxx>
#include <Geom_RectangularTrimmedSurface.hxx>
#include <Standard_Failure.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <thread>
#include <unordered_map>

namespace cc::doc {

namespace features {
// A stored body's blob known as this shape (BaseFeature.cpp: what reads it from now on gets this shape).
void noteStoredShape(const std::string& blob, const TopoDS_Shape& shape, bool overwrite);
}

// ---- RegenResult -----------------------------------------------------------------------

std::string RegenResult::bodyName(const std::string& id) const
{
    if (definition) {
        auto it = definition->bodyNames.find(id);
        if (it != definition->bodyNames.end())
            return it->second;
    }
    if (finalState)
        if (const Body* b = finalState->body(id))
            return b->defaultName();
    return id;
}

size_t RegenResult::errorCount() const
{
    size_t n = 0;
    for (const auto& r : records)
        n += r.status == FeatureRecord::Status::Error;
    return n;
}

// ---- Cache -----------------------------------------------------------------------------

std::optional<RegenCache::Entry> RegenCache::get(uint64_t key)
{
    std::lock_guard lock(m_mutex);
    auto it = m_entries.find(key);
    if (it == m_entries.end())
        return std::nullopt;
    m_lru.splice(m_lru.begin(), m_lru, it->second.second);
    return it->second.first;
}

void RegenCache::put(uint64_t key, Entry e)
{
    std::lock_guard lock(m_mutex);
    auto it = m_entries.find(key);
    if (it != m_entries.end()) {
        it->second.first = std::move(e);
        m_lru.splice(m_lru.begin(), m_lru, it->second.second);
        return;
    }
    m_lru.push_front(key);
    m_entries.emplace(key, std::make_pair(std::move(e), m_lru.begin()));
    while (m_entries.size() > m_capacity) {
        m_entries.erase(m_lru.back());
        m_lru.pop_back();
    }
}

void RegenCache::clear()
{
    std::lock_guard lock(m_mutex);
    m_entries.clear();
    m_lru.clear();
    m_meshes.clear();
    m_diskKeys.clear();
    m_seeds.clear();
    m_legacySeeds.clear();
    m_made.clear();
}

void RegenCache::seed(uint64_t key, Seed s)
{
    std::lock_guard lock(m_mutex);
    m_seeds[key] = std::move(s);
}

std::optional<RegenCache::Seed> RegenCache::seedFor(uint64_t key)
{
    std::lock_guard lock(m_mutex);
    const auto it = m_seeds.find(key);
    if (it == m_seeds.end())
        return std::nullopt;
    return it->second;
}

void RegenCache::seedLegacy(uint64_t key, Seed s)
{
    std::lock_guard lock(m_mutex);
    m_legacySeeds[key] = std::move(s);
}

bool RegenCache::hasLegacySeeds()
{
    std::lock_guard lock(m_mutex);
    return !m_legacySeeds.empty();
}

void RegenCache::dropLegacySeeds()
{
    std::lock_guard lock(m_mutex);
    m_legacySeeds.clear();
}

std::optional<RegenCache::Seed> RegenCache::takeLegacySeed(uint64_t key)
{
    std::lock_guard lock(m_mutex);
    const auto it = m_legacySeeds.find(key);
    if (it == m_legacySeeds.end())
        return std::nullopt;
    Seed s = std::move(it->second);
    m_legacySeeds.erase(it);
    return s;
}

std::optional<RegenCache::Made> RegenCache::made(uint64_t key)
{
    std::lock_guard lock(m_mutex);
    const auto it = m_made.find(key);
    if (it == m_made.end())
        return std::nullopt;
    return it->second;
}

void RegenCache::putMade(uint64_t key, Made m)
{
    std::lock_guard lock(m_mutex);
    if (m_made.size() > 20000)
        m_made.clear();
    m_made[key] = std::move(m);
}

namespace {
std::atomic<uint64_t> g_meshesMade{0};
}

uint64_t meshesMadeEver() { return g_meshesMade.load(); }

std::shared_ptr<const cc::kernel::MeshData> RegenResult::meshFor(const std::string& bodyId) const
{
    if (const auto it = meshes.find(bodyId); it != meshes.end())
        return it->second;
    {
        std::lock_guard lock(lazyMutex);
        if (const auto it = lazyMeshes.find(bodyId); it != lazyMeshes.end())
            return it->second;
    }
    const Body* b = finalState ? finalState->body(bodyId) : nullptr;
    if (!b || b->shape.IsNull())
        return nullptr;
    std::shared_ptr<const cc::kernel::MeshData> m;
    try {
        if (const auto cache = meshCache.lock()) {
            m = cache->mesh(b->shape, true);
        } else {
            auto made = std::make_shared<cc::kernel::MeshData>();
            cc::kernel::catchingFaults([&] { *made = cc::kernel::tessellate(b->shape); });
            made->buildPickData();
            m = std::move(made);
        }
    } catch (const Standard_Failure& e) {
        spdlog::warn("tessellation of {} failed: {} {}", bodyId, e.ExceptionType(), e.what());
    } catch (const std::exception& e) {
        spdlog::warn("tessellation of {} failed: {}", bodyId, e.what());
    }
    std::lock_guard lock(lazyMutex);
    return lazyMeshes.emplace(bodyId, std::move(m)).first->second;
}

bool RegenCache::hasMesh(const TopoDS_Shape& shape)
{
    std::lock_guard lock(m_mutex);
    const auto it = m_meshes.find(std::hash<TopoDS_Shape>{}(shape));
    return it != m_meshes.end() && it->second.first.IsEqual(shape);
}

std::vector<std::shared_ptr<const cc::kernel::MeshData>> RegenCache::loadPack(uint64_t key, const std::vector<std::shared_ptr<const Body>>& bodies)
{
    std::shared_ptr<cc::kernel::MeshDiskCache> disk;
    {
        std::lock_guard lock(m_mutex);
        disk = m_disk;
    }
    if (!disk)
        return {};
    std::vector<std::string> ids;
    for (const auto& b : bodies)
        ids.push_back(b->id);
    std::vector<std::shared_ptr<cc::kernel::MeshData>> got = disk->loadPack(key, ids);
    if (got.size() != bodies.size())
        return {};
    std::vector<std::shared_ptr<const cc::kernel::MeshData>> out(got.begin(), got.end());
    std::lock_guard lock(m_mutex);
    if (m_meshes.size() + out.size() > 20000)
        m_meshes.clear();
    for (size_t i = 0; i < out.size(); ++i)
        if (out[i])
            m_meshes[std::hash<TopoDS_Shape>{}(bodies[i]->shape)] = {bodies[i]->shape, out[i]};
    return out;
}

void RegenCache::storePack(uint64_t key, const std::vector<std::shared_ptr<const Body>>& bodies,
                           std::vector<std::shared_ptr<const cc::kernel::MeshData>> meshes)
{
    std::shared_ptr<cc::kernel::MeshDiskCache> disk;
    {
        std::lock_guard lock(m_mutex);
        disk = m_disk;
    }
    if (!disk)
        return;
    std::vector<std::string> ids;
    for (const auto& b : bodies)
        ids.push_back(b->id);
    std::thread([disk, key, ids = std::move(ids), meshes = std::move(meshes)] {
        const auto t0 = std::chrono::steady_clock::now();
        disk->storePack(key, ids, meshes);
        if (std::getenv("CLEANCAD_TIMING"))
            spdlog::info("TIMING mesh pack written ({} meshes): {:.0f} ms", meshes.size(),
                         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }).detach();
}

std::shared_ptr<const cc::kernel::MeshData> RegenCache::mesh(const TopoDS_Shape& shape, bool tessellate)
{
    const size_t h = std::hash<TopoDS_Shape>{}(shape);
    {
        std::lock_guard lock(m_mutex);
        auto it = m_meshes.find(h);
        if (it != m_meshes.end() && it->second.first.IsEqual(shape))
            return it->second.second;
    }
    std::shared_ptr<cc::kernel::MeshDiskCache> disk;
    {
        std::lock_guard lock(m_mutex);
        disk = m_disk;
    }
    static const bool timing = std::getenv("CLEANCAD_TIMING") != nullptr;
    const auto msSince = [](std::chrono::steady_clock::time_point t) {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
    };
    const auto t0 = std::chrono::steady_clock::now();
    double keyMs = 0, meshMs = 0, storeMs = 0;
    std::shared_ptr<cc::kernel::MeshData> built;
    uint64_t diskKey = 0;
    if (disk) {
        bool known = false;   // (worked out by a look that found nothing on disk: not again)
        {
            std::lock_guard lock(m_mutex);
            if (const auto it = m_diskKeys.find(h); it != m_diskKeys.end() && it->second.first.IsEqual(shape)) {
                diskKey = it->second.second;
                known = true;
                m_diskKeys.erase(it);
            }
        }
        if (!known) {
            diskKey = cc::kernel::MeshDiskCache::key(shape, {});
            built = disk->load(diskKey);
        }
        keyMs = msSince(t0);
    }
    if (!built && !tessellate) {
        if (disk) {
            std::lock_guard lock(m_mutex);
            if (m_diskKeys.size() > 20000)
                m_diskKeys.clear();
            m_diskKeys[h] = {shape, diskKey};
        }
        return nullptr;
    }
    ++g_meshesMade;
    if (!built) {
        // Meshing writes into the shape's faces: one at a time (a preview may regenerate beside
        // the worker, on shapes they share).
        static std::mutex meshing;
        std::lock_guard meshLock(meshing);
        const auto m0 = std::chrono::steady_clock::now();
        cc::kernel::catchingFaults([&] { built = std::make_shared<cc::kernel::MeshData>(cc::kernel::tessellate(shape)); });
        meshMs = msSince(m0);
        const auto s0 = std::chrono::steady_clock::now();
        if (disk)
            disk->store(diskKey, *built);
        storeMs = msSince(s0);
    }
    built->buildPickData();   // here, on the worker: picking never waits for it
    if (timing)
        spdlog::info("TIMING mesh: {:.0f} ms (key {:.0f}, tessellate {:.0f}, store {:.0f}), {} triangles", msSince(t0), keyMs,
                     meshMs, storeMs, built->indices.size() / 3);
    std::shared_ptr<const cc::kernel::MeshData> m = std::move(built);
    std::lock_guard lock(m_mutex);
    if (m_meshes.size() > 20000)
        m_meshes.clear();
    m_meshes[h] = {shape, m};   // holding the shape keeps its address from being reused
    return m;
}

// ---- Regeneration ----------------------------------------------------------------------

namespace {

struct Hasher {
    uint64_t h = 0xcbf29ce484222325ULL;   // FNV-1a
    void bytes(const void* p, size_t n)
    {
        const auto* b = static_cast<const unsigned char*>(p);
        for (size_t i = 0; i < n; ++i) {
            h ^= b[i];
            h *= 0x100000001b3ULL;
        }
    }
    void str(std::string_view s)
    {
        bytes(s.data(), s.size());
        const char sep = '\x1f';
        bytes(&sep, 1);
    }
    void u64(uint64_t v) { bytes(&v, sizeof v); }
    void f64(double v) { bytes(&v, sizeof v); }
};

struct KeyPart {
    uint64_t hash = 0;
    std::vector<std::string> names;
};
// Two lanes over 8-byte words (several GB/s), folded to 64 bits.
uint64_t fastHash(const std::string& s)
{
    uint64_t a = 0x243F6A8885A308D3ULL ^ s.size(), b = 0x13198A2E03707344ULL + s.size();
    size_t i = 0;
    for (; i + 8 <= s.size(); i += 8) {
        uint64_t w;
        std::memcpy(&w, s.data() + i, 8);
        a = (a ^ (w * 0x87c37b91114253d5ULL));
        a = ((a << 31) | (a >> 33)) * 0x4cf5ad432745937fULL;
        b = (b + w) * 0x9E3779B97F4A7C15ULL;
        b ^= b >> 29;
    }
    uint64_t tail = 0;
    if (i < s.size())
        std::memcpy(&tail, s.data() + i, s.size() - i);
    a ^= tail;
    b += tail * 0xD6E8FEB86659FD93ULL;
    uint64_t x = a ^ (b * 0xff51afd7ed558ccdULL);
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}
std::vector<std::string> expressionNames(const FeatureDef& f)
{
    std::set<std::string> names;
    forEachExpression(f, [&](const std::string& text, UnitKind) {
        try {
            const Expression e = Expression::parse(text);
            names.insert(e.names().begin(), e.names().end());
        } catch (const ExprError&) {
        }
    });
    return {names.begin(), names.end()};
}
bool usesLoftNetwork(const FeatureDef& f)
{
    return (f.type == "loft" || (f.type == "surface" && f.data.value("kind", "") == "loft")) &&
           ((f.data.contains("guides") && !f.data["guides"].empty()) ||
            (f.data.contains("rails") && !f.data["rails"].empty()));
}
KeyPart keyPart(const FeatureDef& f)
{
    KeyPart k;
    Hasher h;
    h.str(f.type);
    if (f.type == "tendon") h.str("miter-tubes-v2");   // rebuild envelopes saved by the old round-corner kernel path
    if (usesLoftNetwork(f)) h.str("gordon-network-v1"); // do not reuse saved boundary-fill surfaces
    if (f.type == "surface_stitch") h.str("separate-stitched-regions-v1");
    if (f.type == "shell") h.str("native-offset-openings-v3"); // rebuild saved shells with the repaired native offset kernel
    h.str(f.component);
    h.u64(fastHash(f.data.dump()));
    k.hash = h.h;
    k.names = expressionNames(f);
    return k;
}
KeyPart keyPartOf(const FeaturePtr& f)
{
    // Keyed by the FeatureDef's address, held weakly: an entry whose feature is gone never matches a new one at that address.
    static std::mutex mutex;
    static std::unordered_map<const FeatureDef*, std::pair<std::weak_ptr<const FeatureDef>, KeyPart>> memo;
    {
        std::lock_guard lock(mutex);
        if (const auto it = memo.find(f.get()); it != memo.end() && it->second.first.lock() == f)
            return it->second.second;
    }
    KeyPart part = keyPart(*f);
    std::lock_guard lock(mutex);
    if (memo.size() > 50000)
        for (auto it = memo.begin(); it != memo.end();)
            it = it->second.first.expired() ? memo.erase(it) : std::next(it);
    memo[f.get()] = {f, part};
    return part;
}

void hashValues(Hasher& h, const std::vector<std::string>& names, const ParameterValues& values)
{
    for (const auto& n : names) {
        h.str(n);
        auto it = values.find(n);
        if (it == values.end()) {
            h.str("<missing>");
        } else {
            h.f64(it->second.value);
            h.str(it->second.error);
        }
    }
}

// Everything a feature's result depends on besides the state before it: its type and data, and
// the values of the parameters its expressions use (which already fold in their own inputs).
uint64_t featureKey(uint64_t prevKey, const FeatureDef& f, const Definition& def, const ParameterValues& values)
{
    // (Only the definition's own FeatureDefs are kept: a copy made for one pass, a followed projection, is hashed afresh.)
    const auto owner = std::find_if(def.features.begin(), def.features.end(), [&](const FeaturePtr& p) { return p.get() == &f; });
    const KeyPart part = owner != def.features.end() ? keyPartOf(*owner) : keyPart(f);
    Hasher h;
    h.u64(prevKey);
    h.u64(part.hash);
    hashValues(h, part.names, values);
    return h.h;
}

// The key as files kept before kStateKeys 2 have it: FNV over the key before it, the type, component and data's text.
uint64_t legacyFeatureKey(uint64_t prevKey, const FeatureDef& f, const ParameterValues& values)
{
    Hasher h;
    h.u64(prevKey);
    h.str(f.type);
    if (f.type == "tendon") h.str("miter-tubes-v2");
    if (usesLoftNetwork(f)) h.str("gordon-network-v1");
    if (f.type == "surface_stitch") h.str("separate-stitched-regions-v1");
    if (f.type == "shell") h.str("native-offset-openings-v3");
    h.str(f.component);
    h.str(f.data.dump());
    hashValues(h, expressionNames(f), values);
    return h.h;
}

// A standalone feature's own key: what it is, not what's before it (its id too: the bodies it makes are named after it).
uint64_t standaloneKey(const FeatureDef& f, const Definition& def, const ParameterValues& values)
{
    Hasher h;
    h.u64(featureKey(0x57a1d0e5ULL, f, def, values));
    h.str(f.id);
    return h.h;
}

// Only the immutable data and expression names are memoized. A parameter's value can change without a new FeatureDef.
uint64_t standaloneKeyOf(const FeaturePtr& f, const ParameterValues& values)
{
    const KeyPart part = keyPartOf(f);
    Hasher inner;
    inner.u64(0x57a1d0e5ULL);
    inner.u64(part.hash);
    hashValues(inner, part.names, values);
    Hasher h;
    h.u64(inner.h);
    h.str(f->id);
    return h.h;
}

bool groundPlane(const Json& d, bool optional = false)
{
    const auto it = d.find("plane");
    return it == d.end() ? optional : it->is_string() && (*it == "XY" || *it == "XZ" || *it == "YZ");
}

bool independentSketch(const FeatureDef& f)
{
    if (f.type != "sketch" || !groundPlane(f.data) ||
        (f.data.contains("projections") && !f.data["projections"].empty()))
        return false;
    for (const auto& relation : f.data.value("constraints", Json::array()))
        if (relation.value("type", "") == "pierce")
            return false; // Its point follows geometry before this sketch, even on a ground plane.
    return true;
}

uint64_t ownResultKey(const FeaturePtr& f, const Definition& def, const ParameterValues& values, const ModelState& state)
{
    const FeatureType* ft = findFeatureType(f->type);
    if (ft && ft->standalone)
        return standaloneKeyOf(f, values);
    if (std::getenv("CLEANCAD_TEST_CHAIN_ONLY"))
        return 0;   // reproducible comparisons against the full-prefix cache
    const Json& d = f->data;
    if (independentSketch(*f))
        return standaloneKeyOf(f, values);
    if (f->type == "primitive" && groundPlane(d, true) && d.value("op", "new") == "new") {
        const std::string kind = d.value("kind", "");
        if (kind == "box" || kind == "cylinder" || kind == "sphere" || kind == "torus" || kind == "coil")
            return standaloneKeyOf(f, values);
    }
    if (f->type != "extrude" || d.value("op", "new") != "new" || d.value("extent", "distance") != "distance" ||
        d.value("extent2", "distance") != "distance" || !d.contains("profiles") || !d["profiles"].is_object())
        return 0;
    const std::string start = d.value("start", "profile");
    if (start != "profile" && start != "offset")
        return 0;
    for (const char* field : {"along", "profiles2", "start_ref", "to", "to2", "to_body", "to_body2", "thin"})
        if (d.contains(field))
            return 0;
    const Json& profiles = d["profiles"];
    if (!profiles.contains("sketch") || !profiles["sketch"].is_string() || profiles.contains("faces"))
        return 0;
    const FeaturePtr sketch = def.sketchFeature(profiles["sketch"].get<std::string>());
    if (!sketch || !independentSketch(*sketch) || sketch->component != f->component || !state.sketches.count(sketch->id))
        return 0;   // a suppressed, failed or later sketch must still fail normally
    Hasher h;
    h.u64(standaloneKeyOf(f, values));
    h.u64(standaloneKeyOf(sketch, values));
    return h.h;
}

// A local index over an immutable input state. Post-build checks used to search the entire previous body list for each
// output body, several times per feature. Keep small parts allocation-free; large assemblies need linear overall work.
class BeforeBodies {
public:
    explicit BeforeBodies(const ModelState* state) : m_state(state)
    {
        m_indexed = state && state->bodies.size() > 64 && !std::getenv("CLEANCAD_TEST_LINEAR_BODY_LOOKUP");
        if (m_indexed) {
            m_byId.reserve(state->bodies.size());
            for (const auto& b : state->bodies)
                m_byId.emplace(b->id, b.get());
        }
    }
    const Body* find(const std::string& id) const
    {
        if (!m_state)
            return nullptr;
        if (!m_indexed)
            return m_state->body(id);
        const auto it = m_byId.find(id);
        return it == m_byId.end() ? nullptr : it->second;
    }
private:
    const ModelState* m_state;
    bool m_indexed = false;
    std::unordered_map<std::string_view, const Body*> m_byId;
};

// What a standalone feature made, from the model before and after it.
RegenCache::Made madeBy(const std::string& id, const ModelState* before, const ModelState& after, const FeatureRecord& rec)
{
    RegenCache::Made m;
    const BeforeBodies previous(before);
    for (const auto& b : after.bodies)
        if (b->createdBy == id && !previous.find(b->id))
            m.bodies.push_back(b);
    if (const auto t = after.tools.find(id); t != after.tools.end())
        m.tool = t->second;
    if (const auto s = after.sketches.find(id); s != after.sketches.end())
        m.sketch = s->second;
    m.record = rec;
    return m;
}

double msSince(std::chrono::steady_clock::time_point t0)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

constexpr int kDensePoles = 2000;
// Which surface it is, whatever the copy (a thicken copies its face's surface; a mirror, a pattern or a move places one
// elsewhere): its counts and the distances between its corner control points.
using DenseKey = std::array<long long, 6>;
std::optional<DenseKey> denseBasis(const TopoDS_Face& face, int& u, int& v)
{
    Handle(Geom_Surface) s = BRep_Tool::Surface(face);
    for (int guard = 0; guard < 8 && !s.IsNull(); ++guard) {
        if (auto t = Handle(Geom_RectangularTrimmedSurface)::DownCast(s); !t.IsNull())
            s = t->BasisSurface();
        else if (auto o = Handle(Geom_OffsetSurface)::DownCast(s); !o.IsNull())
            s = o->BasisSurface();
        else
            break;
    }
    const auto b = Handle(Geom_BSplineSurface)::DownCast(s);
    if (b.IsNull() || b->NbUPoles() * b->NbVPoles() < kDensePoles)
        return std::nullopt;
    if (std::min(b->NbUPoles(), b->NbVPoles()) <= 3)
        return std::nullopt;
    u = b->NbUPoles();
    v = b->NbVPoles();
    const gp_Pnt a = b->Pole(1, 1), c = b->Pole(u, v), e = b->Pole(u, 1), f = b->Pole(1, v);
    const auto r = [](double x) { return (long long)std::llround(x * 1000); };
    return DenseKey{u, v, r(a.Distance(c)), r(a.Distance(e)), r(a.Distance(f)), r(e.Distance(f))};
}
std::string denseSurfaceWarning(const ModelState& before, const ModelState& after, const FeatureDef& feature)
{
    struct Found {
        DenseKey s;
        int u, v;
        std::string body;
    };
    std::vector<Found> found;
    const BeforeBodies previous(&before);
    for (const auto& b : after.bodies) {
        if (!b || b->shape.IsNull())
            continue;
        const Body* old = previous.find(b->id);
        if (old && old->shape.IsSame(b->shape))
            continue;
        for (TopExp_Explorer ex(b->shape, TopAbs_FACE); ex.More(); ex.Next()) {
            int u = 0, v = 0;
            if (const auto s = denseBasis(TopoDS::Face(ex.Current()), u, v))
                found.push_back({*s, u, v, b->name});
        }
    }
    if (found.empty())
        return {};
    std::set<DenseKey> had;   // (only now, there being one: the bodies before it)
    for (const auto& b : before.bodies)
        if (b && !b->shape.IsNull())
            for (TopExp_Explorer ex(b->shape, TopAbs_FACE); ex.More(); ex.Next()) {
                int u = 0, v = 0;
                if (const auto s = denseBasis(TopoDS::Face(ex.Current()), u, v))
                    had.insert(*s);
            }
    const Found* worst = nullptr;
    for (const Found& f : found)
        if (!had.count(f.s) && (!worst || f.u * f.v > worst->u * worst->v))
            worst = &f;
    if (!worst)
        return {};
    const std::string text = worst->body + " has a surface of " + std::to_string(worst->u * worst->v) +
        " control points (" + std::to_string(worst->u) + " x " + std::to_string(worst->v) +
        "). Cuts, fillets and offsets on this surface may be slow. ";
    if (feature.type == "base_feature")
        return text + (feature.data.contains("surface_reduction") ?
            "This base feature was already optimized. Further changes require editing the source model." :
            "Double-click this base feature on the timeline to check for a safe reduction. Review the result and click OK to apply it.");
    if (feature.type == "external_design" || feature.type == "derive")
        return text + "Open the linked part, optimize the source feature, save it and update the assembly references.";
    const bool surfaceLoft = feature.type == "surface" && feature.data.value("kind", "") == "loft";
    if ((feature.type == "loft" || surfaceLoft) && !feature.data.value("common_knots", false))
        return text + "Double-click this loft on the timeline and press OK to try fitting its sections to common knots within 0.005 mm.";
    if (surfaceLoft && !feature.data.contains("guides") && !feature.data.contains("centerline"))
        return text + "Edit this loft and review Fit Tolerance under Advanced.";
    return text + "Review the source curves or simplify the source surface before this operation.";
}

} // namespace

namespace {

// The features that follow an occurrence where `placed` stands, as their copies with that in their data: a sketch's projections
// of another occurrence's body (followProjections), a standard part's cut (followPartCut). Index -> the copy.
std::map<size_t, FeatureDef> followedFeatures(const Definition& def, const Assembly* placed, bool provisional = false)
{
    std::map<size_t, FeatureDef> out;
    if (!placed)
        return out;
    for (size_t i = 0; i < def.features.size(); ++i)
        if (std::optional<Json> data = def.features[i]->type == "deformation" ? followDeformation(*def.features[i], placed, provisional) : def.features[i]->type == "tendon" ? followTendon(*def.features[i], placed) : def.features[i]->type == "hole" ? followPartCut(*def.features[i], def, placed)
                                                                         : followProjections(*def.features[i], def, placed)) {
            FeatureDef copy = *def.features[i];
            copy.data = std::move(*data);
            out.emplace(i, std::move(copy));
        }
    return out;
}

// The same where the definition places them (stored, captured positions over them: no solve), as regenerate's first pass.
std::map<size_t, FeatureDef> storedFollowed(const Definition& def)
{
    if (def.occurrences.empty())
        return {};
    const AssemblyPtr stored = storedPlacement(def);
    return followedFeatures(def, stored.get(), true);
}

// The chain key each feature is built under (0: not built: rolled back, another branch, suppressed, an assembly feature),
// as regenerate's loop works it out, from the definition alone: what follows an occurrence (a projection, a standard part's
// cut) with it where the definition places it, as the first pass builds it, so a state kept with a part moved is found again
// on opening (it had been rebuilt). `followed`: that, worked out already (else here).
std::vector<uint64_t> chainKeys(const Definition& def, const ParameterValues& values, bool legacy = false,
                                const std::map<size_t, FeatureDef>* followed = nullptr)
{
    // (An assembly's too: its joints, rigid groups and motion links build nothing and leave the key as it was, as in
    // regenerate's loop; the occurrences are the definition's, solved after the timeline.)
    std::map<size_t, FeatureDef> own;
    if (!legacy && !followed) {
        own = storedFollowed(def);
        followed = &own;
    }
    const int active = def.activeCount();
    const std::vector<char> inBranch = def.branchMask();
    std::vector<uint64_t> keys(def.features.size(), 0);
    uint64_t key = 0x5ca1ab1e;
    for (size_t i = 0; i < def.features.size(); ++i) {
        const FeatureDef* over = nullptr;
        if (!legacy && followed)
            if (const auto it = followed->find(i); it != followed->end())
                over = &it->second;
        const FeatureDef& f = over ? *over : *def.features[i];
        if (int(i) >= active || !inBranch[i] || f.suppressed)
            continue;
        if (const FeatureType* ft = findFeatureType(f.type); ft && ft->assemblyOnly)
            continue;
        key = legacy ? legacyFeatureKey(key, f, values) : featureKey(key, f, def, values);
        keys[i] = key;
    }
    return keys;
}

} // namespace

std::optional<ChainEnd> chainEnd(const Definition& def)
{
    const std::vector<uint64_t> keys = chainKeys(def, def.params.evaluate());
    for (size_t i = keys.size(); i-- > 0;)
        if (keys[i])
            return ChainEnd{keys[i], i};
    return std::nullopt;
}

std::optional<ChainEnd> legacyChainEnd(const Definition& def)
{
    const std::vector<uint64_t> keys = chainKeys(def, def.params.evaluate(), true);
    for (size_t i = keys.size(); i-- > 0;)
        if (keys[i])
            return ChainEnd{keys[i], i};
    return std::nullopt;
}

namespace {
// Tests (Windows): CLEANCAD_TEST_KERNEL_FAULT=<feature name> makes that feature's build fault as OCCT's sweep did, an access
// violation, to show it comes out as the feature's error (cc/kernel/Faults.h).
void testFault(const std::string& name)
{
#ifdef _WIN32
    if (const char* v = std::getenv("CLEANCAD_TEST_KERNEL_FAULT"); v && *v && name == v)
        *static_cast<volatile int*>(nullptr) = 1;
#else
    (void)name;
#endif
}
} // namespace

namespace {
std::atomic<uint64_t> g_featuresBuilt{0};
}

uint64_t featuresBuiltEver() { return g_featuresBuilt.load(); }

Json RegenCache::buildStats() const
{
    std::lock_guard lock(m_statsMutex);
    return m_stats;
}

void RegenCache::recordBuild(const Json& stats)
{
    std::lock_guard lock(m_statsMutex);
    for (auto it = stats.begin(); it != stats.end(); ++it) {
        if (it.key() != "features") {
            m_stats[it.key()] = m_stats.value(it.key(), 0.0) + it.value().get<double>();
        } else {
            if (!m_stats.contains("features"))
                m_stats["features"] = Json::object();
            for (auto f = it.value().begin(); f != it.value().end(); ++f) {
                Json& row = m_stats["features"][f.key()];
                if (!row.is_object())
                    row = {{"name", f.value()["name"]}, {"type", f.value()["type"]}};
                row["name"] = f.value()["name"];
                row["builds"] = row.value("builds", 0) + f.value()["builds"].get<int>();
                row["ms"] = row.value("ms", 0.0) + f.value()["ms"].get<double>();
            }
        }
    }
}

namespace {
// One record per regeneration, including work discarded when a newer request supersedes it. Phase clocks also account
// for the second feature/assembly pass needed by projections following a joint.
struct BuildProfile {
    RegenCache& cache;
    Json stats{{"rebuilds", 1}, {"completed", 0}, {"features_built", 0}, {"features_cached", 0},
               {"features_carried", 0}, {"features_seeded", 0}, {"features_ms", 0.0}, {"solve_ms", 0.0},
               {"meshing_ms", 0.0}, {"features", Json::object()}};
    const char* phase = "features_ms";
    std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
    explicit BuildProfile(RegenCache& c) : cache(c) {}
    void next(const char* name)
    {
        const auto now = std::chrono::steady_clock::now();
        stats[phase] = stats[phase].get<double>() + std::chrono::duration<double, std::milli>(now - last).count();
        last = now;
        phase = name;
    }
    void feature(const FeatureDef& f, double ms)
    {
        stats["features_built"] = stats["features_built"].get<int>() + 1;
        Json& row = stats["features"][f.id];
        if (!row.is_object())
            row = {{"name", f.name}, {"type", f.type}, {"builds", 0}, {"ms", 0.0}};
        row["builds"] = row["builds"].get<int>() + 1;
        row["ms"] = row["ms"].get<double>() + ms;
    }
    ~BuildProfile()
    {
        next(phase);
        cache.recordBuild(stats);
    }
};
} // namespace

RegenResultPtr regenerate(const DefinitionPtr& def, uint64_t generation, RegenCache& cache,
                          const std::atomic<uint64_t>* latestRequested, bool tessellate, bool skipAhead)
{
    const auto t0 = std::chrono::steady_clock::now();
    BuildProfile profile(cache);
    // Superseded part-way through a feature (a newer rebuild asked for, the design closed): its kernel work stops there
    // (cc/kernel/Faults.h CancelScope: OCCT's booleans ask), not when the 20 s boolean it was in is done.
    // Stopped by hand (the board's Stop on its card): the feature it's on only, left out with an error.
    std::shared_ptr<std::atomic<bool>> stopFlag;
    const cc::kernel::CancelScope cancel([latestRequested, generation, &stopFlag] {
        return (latestRequested && latestRequested->load() > generation) || (stopFlag && stopFlag->load());
    });
    auto r = std::make_shared<RegenResult>();
    r->generation = generation;
    r->definition = def;
    r->values = def->params.evaluate();

    const int active = def->activeCount();
    // On the progress board once something has to be built (what the cache has costs nothing).
    std::optional<ProgressTask> progress;
    const std::vector<char> inBranch = def->branchMask();
    // Sketches projecting another occurrence's body follow it (followProjections): built with it where it's stored first,
    // then, if the solve put it elsewhere (a joint), once more where it was solved.
    // (And a standard part's cut, where its part's occurrence stands: followPartCut. Both keyed as chainKeys keys them, so a
    // state kept with them followed is found again on opening.)
    std::map<size_t, FeatureDef> followed = storedFollowed(*def);
    const auto follow = [&](const Assembly* placed) { return followedFeatures(*def, placed); };

  // A state kept in the design's file (cc/doc/StateFile.h) the chain reaches: started from, nothing before it built.
  size_t skipTo = 0;
  std::optional<RegenCache::Seed> seeded;
  uint64_t seededKey = 0;
  if (skipAhead) {
      const auto k0 = std::chrono::steady_clock::now();
      const std::vector<uint64_t> keys = chainKeys(*def, r->values, false, &followed);
      if (std::getenv("CLEANCAD_TIMING"))
          spdlog::info("TIMING chain keys {}: {:.0f} ms", def->name, msSince(k0));
      for (size_t i = keys.size(); i-- > 0 && !seeded;)
          if (keys[i] && !cache.get(keys[i]))
              if ((seeded = cache.seedFor(keys[i])) && seeded->records.size() == i + 1) {
                  skipTo = i + 1;
                  seededKey = keys[i];
              } else {
                  seeded.reset();
              }
      // A state kept before keys were of this kind: the chain the old way (once), and the latest feature one is of is
      // started from as above, seeded again under the key it has now (saved again, the file has the new kind).
      if (!seeded && cache.hasLegacySeeds()) {
          const std::vector<uint64_t> old = chainKeys(*def, r->values, true);
          for (size_t i = old.size(); i-- > 0 && !seeded;)
              if (old[i] && keys[i] && !cache.get(keys[i]))
                  if ((seeded = cache.takeLegacySeed(old[i])) && seeded->records.size() == i + 1) {
                      auto state = std::make_shared<ModelState>(*seeded->state);
                      state->key = keys[i];
                      seeded->state = std::move(state);
                      cache.seed(keys[i], *seeded);
                      skipTo = i + 1;
                      seededKey = keys[i];
                  } else {
                      seeded.reset();
                  }
          cache.dropLegacySeeds();   // (tried once: a definition that didn't find one now won't later)
      }
  }

  double featuresAt = 0;
  for (int pass = 0;; ++pass) {
    auto state = std::make_shared<const ModelState>();
    uint64_t key = 0x5ca1ab1e;
    r->records.clear();
    r->states.clear();
    if (seeded && pass == 0) {
        for (size_t i = 0; i < skipTo; ++i) {
            const FeatureType* ft = findFeatureType(def->features[i]->type);
            // (An assembly feature's record is the solve's, below, afresh each time.)
            r->records.push_back(ft && ft->assemblyOnly ? FeatureRecord{} : seeded->records[i]);
            // (Not that one built: rolled back, on another branch or suppressed, as the loop below would say. A suppressed
            // joint in a file opened from its kept state had read "ok" on the timeline and in d.timeline().)
            if (ft && ft->assemblyOnly) {
                FeatureRecord& rec = r->records.back();
                if (int(i) >= active)
                    rec.status = FeatureRecord::Status::RolledBack;
                else if (!inBranch[i])
                    rec.status = FeatureRecord::Status::OtherBranch;
                else if (def->features[i]->suppressed)
                    rec.status = FeatureRecord::Status::Suppressed;
            }
            r->states.push_back(i + 1 == skipTo ? seeded->state : nullptr);   // (earlier ones: built when asked for)
        }
        state = seeded->state;
        key = seededKey;
        r->skippedTo = skipTo;
        // Independent outputs from the saved state. Bodies are safe only if no feature changed them after creation;
        // independent sketches are retained even in a part with cuts and dress-ups (those never change a sketch).
        bool untouched = true;
        for (size_t i = 0; i < skipTo && untouched; ++i) {
            const FeatureType* ft = findFeatureType(def->features[i]->type);
            untouched = ft && (ft->assemblyOnly || ownResultKey(def->features[i], *def, r->values, *seeded->state));
        }
        std::unordered_map<std::string, const Body*> seededBodies;   // (by id: a lookup each of 5,000 bodies was quadratic)
        if (untouched)
            for (const auto& b : seeded->state->bodies)
                if (b)
                    seededBodies.emplace(b->id, b.get());
        for (size_t i = 0; i < skipTo; ++i) {
            const FeaturePtr& f = def->features[i];
            const FeatureType* ft = findFeatureType(f->type);
            if (!ft || (!untouched && !independentSketch(*f)) || f->suppressed || int(i) >= active || !inBranch[i])
                continue;
            const uint64_t alone = ownResultKey(f, *def, r->values, *seeded->state);
            if (!alone)
                continue;
            if (!cache.made(alone))
                cache.putMade(alone, madeBy(f->id, nullptr, *seeded->state, seeded->records[i]));
            if (ft->standalone && f->data.is_object() && f->data.contains("bodies") && f->data["bodies"].is_array()) {
                const Json& bodies = f->data["bodies"];
                for (size_t k = 0; k < bodies.size(); ++k)
                    if (bodies[k].is_object() && bodies[k].contains("shape") && bodies[k]["shape"].is_string())
                        if (const auto b = seededBodies.find(f->id + ".b" + std::to_string(k));
                            b != seededBodies.end() && !b->second->shape.IsNull())
                            features::noteStoredShape(bodies[k]["shape"].get_ref<const std::string&>(), b->second->shape, tessellate);
            }
        }
    }
    profile.next("features_ms");
    if (seeded && pass == 0)
        profile.stats["features_seeded"] = skipTo;
    for (size_t i = seeded && pass == 0 ? skipTo : 0; i < def->features.size(); ++i) {
        if (latestRequested && latestRequested->load() > generation)
            return nullptr;   // superseded: a newer request will produce the result
        const auto over = followed.find(i);
        const FeatureDef& f = over != followed.end() ? over->second : *def->features[i];
        FeatureRecord rec;
        if (int(i) >= active) {
            rec.status = FeatureRecord::Status::RolledBack;
        } else if (!inBranch[i]) {
            rec.status = FeatureRecord::Status::OtherBranch;   // (nothing built, the key unchanged: as suppressed)
        } else if (f.suppressed) {
            rec.status = FeatureRecord::Status::Suppressed;
        } else if (const FeatureType* ft = findFeatureType(f.type); ft && ft->assemblyOnly) {
            // Nothing to build (its record is filled in by the assembly below), and the key
            // stays: what comes after it doesn't depend on it.
        } else {
            const uint64_t k = featureKey(key, f, *def, r->values);
            const FeatureType* ftype = findFeatureType(f.type);
            uint64_t alone = 0;   // (worked out on a miss only: it hashes the feature's data again, a stored body's megabytes)
            std::optional<RegenCache::Made> made;
            auto hit = cache.get(k);
            const bool own = over == followed.end();   // (the definition's own feature: its key can be kept)
            if (own)
                alone = ownResultKey(def->features[i], *def, r->values, *state);
            else if (ftype && ftype->standalone && !hit)
                alone = standaloneKey(f, *def, r->values);
            if (hit) {
                profile.stats["features_cached"] = profile.stats["features_cached"].get<int>() + 1;
                // Kept for when what's before it changes (a part opened from its file and then one before it deleted).
                if (alone && !cache.made(alone))
                    cache.putMade(alone, madeBy(f.id, state.get(), *hit->state, hit->record));
                state = hit->state;
                rec = hit->record;
                rec.cached = true;
            } else if (alone && (made = cache.made(alone))) {
                profile.stats["features_carried"] = profile.stats["features_carried"].get<int>() + 1;
                // Only what's before it changed: what it made, put on the model as it is now (the same shapes; its bodies'
                // default names numbered as they come here).
                auto next = std::make_shared<ModelState>(*state);
                next->key = k;
                next->bodies.reserve(next->bodies.size() + made->bodies.size());
                const bool copyCarried = std::getenv("CLEANCAD_TEST_COPY_CARRIED_BODIES") != nullptr;
                for (const auto& b : made->bodies) {
                    ++next->bodyCounter;
                    const std::string name = f.type == "tendon" || f.type == "deformation" ? b->name : "Body" + std::to_string(next->bodyCounter);
                    std::shared_ptr<const Body> carried = b;
                    if (copyCarried || b->name != name) {
                        auto copy = std::make_shared<Body>(*b);
                        copy->name = name;
                        carried = std::move(copy);
                    }
                    if (copyCarried)
                        next->replaceBody(carried->id, carried);
                    else
                        // Made contains only newly created bodies, named under this feature's unique id. None can be in
                        // the preceding timeline. Repeated linear replaceBody searches made a large carry quadratic.
                        next->bodies.push_back(std::move(carried));
                }
                if (made->tool)
                    next->tools[f.id] = *made->tool;
                if (made->sketch)
                    next->sketches[f.id] = made->sketch;
                rec = made->record;
                rec.cached = true;
                state = next;
                cache.put(k, {state, rec});
                ++r->carried;
            } else {
                if (!progress)
                    progress.emplace(ProgressLabel::current() ? *ProgressLabel::current() : "Rebuilding " + def->name,
                                     int(def->features.size()));
                progress->update(int(i), f.name, f.type);
                if (!stopFlag && latestRequested)
                    stopFlag = progress->enableStop();   // (the document's own rebuild: a preview has its dialog to stop it)
                const auto ft0 = std::chrono::steady_clock::now();
                auto next = std::make_shared<ModelState>(*state);
                next->key = k;
                std::string error;
                if (const FeatureType* type = findFeatureType(f.type)) {
                    BuildContext ctx(*def, r->values, f, *next, rec);
                    try {
                        // (A hardware fault inside the kernel: this feature's error, not the app's end.)
                        cc::kernel::catchingFaults([&] {
                            testFault(f.name);
                            type->build(ctx);
                        });
                    } catch (const FeatureError& e) {
                        error = e.what();
                    } catch (const Standard_Failure& e) {
                        error = std::string("kernel: ") + (*e.what() ? e.what() : e.ExceptionType());
                    } catch (const std::exception& e) {
                        error = e.what();
                    }
                } else {
                    error = "unknown feature type '" + f.type + "'";
                }
                profile.feature(f, msSince(ft0));
                if (stopFlag && stopFlag->exchange(false)) {
                    // Stopped by hand: left out, with why, whether the kernel broke off (a boolean asks as it goes) or the step
                    // couldn't be broken into and ran to its end; cached as such, so the next rebuild doesn't run into it
                    // again (changed, it's tried afresh). (Kept when it had finished, Stop looked as if it did nothing.)
                    char took[32];
                    std::snprintf(took, sizeof took, "%.0f s", msSince(ft0) / 1000);
                    error = std::string("stopped by hand after ") + took +
                            (error.empty() ? " (it couldn't be broken into, so it ran to its end)" : " still in the kernel") +
                            ": left out (change it to try again)";
                } else if (cc::kernel::cancelRequested()) {
                    return nullptr;   // (superseded part-way: nothing of it kept, nor cached as a failure)
                }
                rec.ms = msSince(ft0);
                if (rec.ms > 50 && std::getenv("CLEANCAD_TIMING"))
                    spdlog::info("TIMING feature {} ({}): {:.0f} ms", f.name, f.type, rec.ms);
                if (error.empty() && f.type != "sketch")
                    if (const std::string heavy = denseSurfaceWarning(*state, *next, f); !heavy.empty()) {
                        rec.messages.push_back(heavy);
                        if (rec.status == FeatureRecord::Status::Ok)
                            rec.status = FeatureRecord::Status::Warning;
                    }
                // A feature with no tool solid of its own (a fillet, a chamfer, a shell, a mirror or pattern itself): what
                // it did to each body is kept instead, and the bodies it made, so a pattern or mirror can copy it, a mirror
                // of a mirror included (shapes are shared handles: nothing is computed unless one does).
                if (error.empty() && f.type != "sketch" && !next->tools.count(f.id)) {
                    FeatureTool dress;
                    dress.op = "dressup";
                    const BeforeBodies previous(state.get());
                    for (const auto& b : next->bodies) {
                        const Body* old = previous.find(b->id);
                        if (old && old->shape.IsSame(b->shape))
                            continue;
                        dress.changes.emplace_back(old ? old->shape : TopoDS_Shape(), b->shape);
                        dress.bodies.push_back(b->id);
                    }
                    if (!dress.changes.empty())
                        next->tools[f.id] = std::move(dress);
                }
                if (!error.empty()) {
                    rec.status = FeatureRecord::Status::Error;
                    rec.messages.push_back(error);
                    // A failed feature changes nothing; the ones after it run on the state before it.
                    auto same = std::make_shared<ModelState>(*state);
                    same->key = k;
                    next = same;
                }
                if (alone)
                    cache.putMade(alone, madeBy(f.id, state.get(), *next, rec));
                state = next;
                cache.put(k, {state, rec});
                ++r->built;
                ++g_featuresBuilt;
            }
            key = k;
        }
        r->records.push_back(std::move(rec));
        r->states.push_back(state);
    }
    featuresAt = msSince(t0);
    profile.next("solve_ms");
    r->finalState = state;
    if (r->skippedTo == 0) {
        r->assembly = buildAssembly(*def, r->values, r->states, r->records);
    } else {
        // Started from the file's state: the joints before it resolve against that (they change nothing, and what they
        // reference is there still; Document::stateBefore builds the history when an edit asks for it).
        std::vector<std::shared_ptr<const ModelState>> states = r->states;
        for (auto& st : states)
            if (!st)
                st = r->states[r->skippedTo - 1];
        r->assembly = buildAssembly(*def, r->values, states, r->records);
    }
    if (pass > 0 || !r->assembly)
        break;
    std::map<size_t, FeatureDef> solved = follow(r->assembly.get());
    bool same = solved.size() == followed.size();   // (each as pass one had it?)
    for (auto a = solved.begin(), b = followed.begin(); same && a != solved.end(); ++a, ++b)
        same = a->first == b->first && a->second.data == b->second.data;
    if (same)
        break;
    followed = std::move(solved);
  }
    // Warnings the user disregarded (by their text): out of the messages; with none left, the feature is Ok. A new warning
    // still shows; an error is never hidden.
    for (size_t i = 0; i < r->records.size() && i < def->features.size() && !def->disregardedWarnings.empty(); ++i) {
        FeatureRecord& rec = r->records[i];
        const auto it = def->disregardedWarnings.find(def->features[i]->id);
        if (it == def->disregardedWarnings.end() || rec.status != FeatureRecord::Status::Warning)
            continue;
        std::vector<std::string> kept;
        for (std::string& m : rec.messages)
            (std::find(it->second.begin(), it->second.end(), m) != it->second.end() ? rec.disregarded : kept).push_back(std::move(m));
        rec.messages = std::move(kept);
        if (rec.messages.empty())
            rec.status = FeatureRecord::Status::Ok;
    }

    const double solvedAt = msSince(t0);
    profile.next("meshing_ms");
    r->meshCache = cache.weak_from_this();
    if (tessellate) {
        if (progress)
            progress->update(int(def->features.size()), "Meshing");
        const auto& bodies = r->finalState->bodies;
        std::vector<std::shared_ptr<const cc::kernel::MeshData>> made(bodies.size());
        // Started from the design's kept state with nothing of it meshed here yet (opening it): its meshes in one file, by the
        // state's key, if it was opened so before; else gathered body by body below, and that file written for next time.
        const uint64_t packKey = r->skippedTo > 0 && bodies.size() >= 64 && r->finalState->key && !cache.hasMesh(bodies[0]->shape)
            ? r->finalState->key ^ 0x6d657368ull : 0;
        bool packed = false;
        if (packKey) {
            const auto p0 = std::chrono::steady_clock::now();
            std::vector<std::shared_ptr<const cc::kernel::MeshData>> got = cache.loadPack(packKey, bodies);
            if (got.size() == bodies.size()) {
                made = std::move(got);
                packed = true;
            }
            if (std::getenv("CLEANCAD_TIMING"))
                spdlog::info("TIMING mesh pack {}: {:.0f} ms", packed ? "read" : "not there", msSince(p0));
        }
        const auto meshOne = [&](size_t i, bool make) {
            try {
                if (const auto f = def->feature(bodies[i]->createdBy); f && f->type == "deformation") {
                    made[i] = sampleDeformation(placedDeformation(f->data.at("recipe"), r->assembly.get())).mesh;
                    return;
                }
                if (const auto f = def->feature(bodies[i]->createdBy); f && f->type == "tendon") {
                    // The B-rep is retained for modelling, sections and export.
                    // Display uses the same bounded-cost tube as live motion;
                    // tessellating a fleet-angle pipe dominated pose changes.
                    made[i] = tendonMesh(placedTendon(f->data.at("route"), r->assembly.get()));
                    return;
                }
                made[i] = cache.mesh(bodies[i]->shape, make);
            } catch (const Standard_Failure& e) {
                spdlog::warn("tessellation of {} failed: {} {}", bodies[i]->id, e.ExceptionType(), e.what());
            } catch (const std::exception& e) {
                spdlog::warn("tessellation of {} failed: {}", bodies[i]->id, e.what());   // (a kernel fault: cc/kernel/Faults.h)
            }
        };
        std::atomic<size_t> next{0};
        const auto superseded = [&] { return latestRequested && latestRequested->load() > generation; };
        const auto gather = [&] {
            for (size_t i; (i = next++) < bodies.size() && !superseded();)
                meshOne(i, false);
        };
        const unsigned threads = bodies.size() < 64 ? 1u : std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
        std::vector<std::thread> pool;
        if (!packed) {
            for (unsigned k = 1; k < threads; ++k)
                pool.emplace_back(gather);
            gather();
        }
        for (std::thread& t : pool)
            t.join();
        for (size_t i = 0; i < bodies.size(); ++i) {
            if (superseded())
                return nullptr;   // superseded (or its regenerator gone): no meshing for nobody
            if (!made[i])
                meshOne(i, true);
            if (made[i])
                r->meshes[bodies[i]->id] = made[i];
        }
        if (packKey && !packed)
            cache.storePack(packKey, bodies, made);
    }
    r->ms = msSince(t0);
    profile.stats["completed"] = 1;
    static const bool timing = std::getenv("CLEANCAD_TIMING") != nullptr;
    if (timing)
        spdlog::info("TIMING regen {}: {:.0f} ms (features {:.0f}, solve {:.0f}, meshing {:.0f}); {} features, {} built, {} carried, "
                     "skipped to {}, {} bodies",
                     def->name, r->ms, featuresAt, solvedAt - featuresAt, r->ms - solvedAt, def->features.size(), r->built, r->carried, r->skippedTo,
                     r->finalState ? r->finalState->bodies.size() : 0);
    return r;
}

// ---- Worker ----------------------------------------------------------------------------

namespace {
std::mutex g_defaultDiskMutex;
std::shared_ptr<cc::kernel::MeshDiskCache> g_defaultDisk;
} // namespace

void setDefaultMeshDiskCache(std::shared_ptr<cc::kernel::MeshDiskCache> disk)
{
    std::lock_guard lock(g_defaultDiskMutex);
    g_defaultDisk = std::move(disk);
}

Regenerator::Regenerator()
    : m_thread([s = m_s] { run(s); })
{
    {
        std::lock_guard lock(g_defaultDiskMutex);
        if (g_defaultDisk)
            m_s->cache->setDiskCache(g_defaultDisk);
    }
    // CLEANCAD_EAGER_MESHING: every design meshed as it's built, shown or not (as before display meshing was on demand).
    static const bool eager = std::getenv("CLEANCAD_EAGER_MESHING") != nullptr;
    if (eager)
        m_s->tessellate = true;
}

namespace {
std::mutex g_detachedMutex;
std::condition_variable g_detachedDone;
int g_detached = 0;   // destroyed regenerators whose worker hasn't ended yet
} // namespace

Regenerator::~Regenerator()
{
    {
        std::lock_guard lock(g_detachedMutex);
        ++g_detached;
    }
    std::unique_lock lock(m_mutex);
    m_stop = true;
    m_pending.reset();
    m_callback = nullptr;
    // The rebuild under way is superseded: it stops before its next feature (regenerate checks between them).
    m_latestRequested = std::numeric_limits<uint64_t>::max();
    m_wake.notify_all();
    // A result being handed over is finished with first (its callback may hold what's going away).
    m_s->callbackDone.wait(lock, [&] { return !m_s->inCallback; });
    lock.unlock();
    m_thread.detach();
}

bool Regenerator::drainDetached(int ms)
{
    std::unique_lock lock(g_detachedMutex);
    return g_detachedDone.wait_for(lock, std::chrono::milliseconds(ms), [] { return g_detached == 0; });
}

void Regenerator::setCallback(Callback cb)
{
    std::lock_guard lock(m_mutex);
    m_callback = std::move(cb);
}

void Regenerator::request(DefinitionPtr def, uint64_t generation, RegenResultPtr geometry)
{
    {
        std::lock_guard lock(m_mutex);
        m_pending = std::move(def);
        m_s->pendingGeometry = std::move(geometry);
        m_pendingGen = generation;
        m_latestRequested = generation;
    }
    m_wake.notify_all();
}

namespace {
Regenerator::WaitHook g_waitHook;
std::thread::id g_waitHookThread;
// How long a wait goes before the hook is called: short enough that the window never stops for long (the stall watchdog
// warns at 250 ms), long enough that a quick op doesn't go busy.
constexpr std::chrono::milliseconds kPumpAfter(100);
} // namespace

void Regenerator::setWaitHook(WaitHook hook)
{
    g_waitHook = std::move(hook);
    g_waitHookThread = std::this_thread::get_id();
}

RegenResultPtr Regenerator::waitFor(uint64_t generation)
{
    std::unique_lock lock(m_mutex);
    const auto ready = [&] { return m_latest && m_latest->generation >= generation; };
    if (!g_waitHook || std::this_thread::get_id() != g_waitHookThread) {
        if (!ready()) {
            // (Off the main thread: a script's wait. What else it holds is let go meanwhile: cc::doc::blocking.)
            lock.unlock();
            blocking([&] {
                std::unique_lock again(m_mutex);
                m_done.wait(again, ready);
            });
            lock.lock();
        }
        return m_latest;
    }
    // In slices, the hook between them once it's been a moment (quick ops never call it).
    StallScope stall("wait for rebuild");
    const auto t0 = std::chrono::steady_clock::now();
    bool started = false;
    while (!m_done.wait_for(lock, std::chrono::milliseconds(20), ready)) {
        if (!started && std::chrono::steady_clock::now() - t0 < kPumpAfter)
            continue;
        lock.unlock();
        g_waitHook(started ? 1 : 0);
        started = true;
        lock.lock();
    }
    RegenResultPtr r = m_latest;
    if (started) {
        lock.unlock();
        g_waitHook(2);
    }
    return r;
}

bool Regenerator::onHookThread()
{
    return g_waitHook && std::this_thread::get_id() == g_waitHookThread;
}

void Regenerator::runPumping(const std::function<void()>& fn, const char* what)
{
    if (!onHookThread()) {
        // (The script thread's long work too: a hardware fault inside the kernel is an error the caller gets, not the app's
        // end. Caught in this frame, /EHa, and thrown on as a plain C++ exception: cc/kernel/Faults.h.)
        std::exception_ptr error;
        try {
            cc::kernel::catchingFaults(fn);
        } catch (...) {
            error = std::current_exception();
        }
        if (error)
            std::rethrow_exception(error);
        return;
    }
    StallScope stall("off the main thread:", what);
    struct Shared {
        std::mutex mutex;
        std::condition_variable done;
        bool finished = false;
        std::exception_ptr error;
    } s;
    const std::string* label = ProgressLabel::current();
    std::thread helper([&s, &fn, label = label ? std::optional<std::string>(*label) : std::nullopt] {
        std::optional<ProgressLabel> as;
        if (label)
            as.emplace(*label);
        try {
            cc::kernel::catchingFaults(fn);   // (a kernel fault: the caller's error, cc/kernel/Faults.h)
        } catch (...) {
            s.error = std::current_exception();
        }
        std::lock_guard lock(s.mutex);
        s.finished = true;
        s.done.notify_all();
    });
    {
        // As waitFor: slices, the hook between them once it's been a moment.
        std::unique_lock lock(s.mutex);
        const auto t0 = std::chrono::steady_clock::now();
        bool started = false;
        while (!s.done.wait_for(lock, std::chrono::milliseconds(20), [&] { return s.finished; })) {
            if (!started && std::chrono::steady_clock::now() - t0 < kPumpAfter)
                continue;
            lock.unlock();
            g_waitHook(started ? 1 : 0);
            started = true;
            lock.lock();
        }
        lock.unlock();
        if (started)
            g_waitHook(2);
    }
    helper.join();
    if (s.error)
        std::rethrow_exception(s.error);
}

RegenResultPtr Regenerator::latest() const
{
    std::lock_guard lock(m_mutex);
    return m_latest;
}

std::shared_ptr<RegenCache> Regenerator::cacheShared() const
{
    std::lock_guard lock(m_mutex);
    return m_cache;
}

void Regenerator::shareCache(const Regenerator& other)
{
    std::shared_ptr<RegenCache> theirs = other.cacheShared();
    std::lock_guard lock(m_mutex);
    m_cache = std::move(theirs);
}

void Regenerator::run(std::shared_ptr<Shared> s)
{
    const auto finish = [] {
        std::lock_guard lock(g_detachedMutex);
        --g_detached;
        g_detachedDone.notify_all();
    };
    for (;;) {
        DefinitionPtr def;
        RegenResultPtr geometry;
        uint64_t gen = 0;
        {
            std::unique_lock lock(s->mutex);
            s->wake.wait(lock, [&] { return s->stop || s->pending; });
            if (s->stop)
                return finish();
            def = std::move(s->pending);
            geometry = std::move(s->pendingGeometry);
            s->pending.reset();
            gen = s->pendingGen;
        }
        RegenResultPtr r;
        try {
            std::shared_ptr<RegenCache> cache;
            {
                std::lock_guard lock(s->mutex);
                cache = s->cache;
            }
            if (geometry && geometry->states.size() == def->features.size()) {
                // Locking changes no geometry, even when it captures a pending drag of a projected part. Reuse every
                // immutable shape and mesh; only the solver's fixed values change. Save (or the next model edit) resolves
                // following sketches before caching them under their new placements.
                auto same = std::make_shared<RegenResult>();
                same->generation = gen;
                same->definition = def;
                same->values = geometry->values;
                same->records = geometry->records;
                same->states = geometry->states;
                same->finalState = geometry->finalState;
                same->meshes = geometry->meshes;
                same->meshCache = geometry->meshCache;
                same->skippedTo = geometry->skippedTo;
                same->geometryDeferred = geometry->geometryDeferred || geometry->definition != def;
                {
                    std::lock_guard lock(geometry->lazyMutex);
                    same->lazyMeshes = geometry->lazyMeshes;
                }
                const auto branch = def->branchMask();
                for (size_t i = 0; i < same->records.size(); ++i)
                    if (const auto* ft = findFeatureType(def->features[i]->type); ft && ft->assemblyOnly &&
                        int(i) < def->activeCount() && branch[i] && !def->features[i]->suppressed)
                        same->records[i] = FeatureRecord{};
                auto states = same->states;
                for (auto& state : states)
                    if (!state)
                        state = same->finalState;
                same->assembly = buildAssembly(*def, same->values, states, same->records);
                r = std::move(same);
            } else {
                r = regenerate(def, gen, *cache, &s->latestRequested, s->tessellate.load());
            }
        } catch (const std::exception& e) {
            // Never leave waiters hanging: publish an empty result for this generation.
            spdlog::error("regeneration failed: {}", e.what());
            auto empty = std::make_shared<RegenResult>();
            empty->generation = gen;
            empty->definition = def;
            empty->finalState = std::make_shared<const ModelState>();
            r = empty;
        }
        if (!r)
            continue;   // superseded by a newer request (or the regenerator's gone: stop, above)
        Callback cb;
        {
            std::lock_guard lock(s->mutex);
            if (s->stop)
                return finish();
            if (!s->latest || r->generation >= s->latest->generation)
                s->latest = r;
            cb = s->callback;
            s->inCallback = static_cast<bool>(cb);
        }
        s->done.notify_all();
        if (cb) {
            cb(r);
            std::lock_guard lock(s->mutex);
            s->inCallback = false;
            s->callbackDone.notify_all();
        }
    }
}

} // namespace cc::doc

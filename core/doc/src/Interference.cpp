#include "cc/doc/Interference.h"

#include "cc/doc/Assembly.h"
#include "cc/doc/Progress.h"
#include "cc/kernel/Bounds.h"
#include "cc/kernel/Faults.h"
#include "cc/kernel/Mesh.h"
#include "cc/kernel/Proximity.h"

#include <BRepAlgoAPI_Common.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepGProp.hxx>
#include <BRep_Builder.hxx>
#include <GProp_GProps.hxx>
#include <Standard_Failure.hxx>
#include <TopLoc_Location.hxx>
#include <NCollection_List.hxx>
#include <TopoDS_Compound.hxx>
#include <gp_Trsf.hxx>

#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <numeric>
#include <set>
#include <thread>
#include <unordered_map>
#include <condition_variable>
#include <optional>
#include <utility>
#include <fstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef near
#undef far
#elif defined(__GLIBC__)
#include <malloc.h>
#endif

namespace cc::doc {

using cc::kernel::ProxSet;
using Vec = std::array<double, 3>;

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();

gp_Trsf trsfOf(const cc::assembly::Xform& x)
{
    gp_Trsf t;
    t.SetValues(x.r(0, 0), x.r(0, 1), x.r(0, 2), x.p[0], x.r(1, 0), x.r(1, 1), x.r(1, 2), x.p[1], x.r(2, 0), x.r(2, 1), x.r(2, 2),
                x.p[2]);
    return t;
}

bool identity(const gp_Trsf& t)
{
    for (int r = 1; r <= 3; ++r)
        for (int c = 1; c <= 4; ++c)
            if (std::abs(t.Value(r, c) - (r == c ? 1.0 : 0.0)) > 1e-15)
                return false;
    return true;
}

Vec xformPoint(const gp_Trsf& t, const Vec& p)
{
    gp_Pnt q(p[0], p[1], p[2]);
    q.Transform(t);
    return {q.X(), q.Y(), q.Z()};
}

gp_Trsf relative(const gp_Trsf& from, const gp_Trsf& to)
{
    gp_Trsf r = from.Inverted();
    r.Multiply(to);
    return r;
}

using Quant = std::array<long long, 12>;
Quant quantize(const gp_Trsf& t)
{
    Quant q;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c)
            q[size_t(r * 4 + c)] = std::llround(t.Value(r + 1, c + 1) * (c == 3 ? 1e7 : 1e9));
    return q;
}

// ---- the pair cache: two shapes as built and where the second stands from the first ----

struct PairKey {
    TopoDS_Shape a, b;
    Quant rel;
    int mode = 0;   // 0 interference exact, 1 interference from triangles, 2 clearance exact, 3 clearance triangles
    bool operator==(const PairKey& o) const { return mode == o.mode && rel == o.rel && a.IsEqual(o.a) && b.IsEqual(o.b); }
};
struct PairKeyHash {
    size_t operator()(const PairKey& k) const
    {
        size_t h = std::hash<TopoDS_Shape>()(k.a) * 1000003u ^ std::hash<TopoDS_Shape>()(k.b);
        for (long long v : k.rel)
            h = h * 1000003u ^ std::hash<long long>()(v);
        return h ^ size_t(k.mode);
    }
};

struct PairValue {
    // Interference: hit or not, and the overlap in the first's coordinates.
    bool hit = false;
    double volume = 0;
    std::string method;
    TopoDS_Shape overlap;
    // Clearance: the nearest points in the first's coordinates; found false: nothing within `beyond`.
    bool found = false;
    double distance = 0, beyond = 0, depth = 0;
    Vec pa{0, 0, 0}, pb{0, 0, 0};
    std::string contact;
};

std::mutex g_cacheMutex;
std::unordered_map<PairKey, PairValue, PairKeyHash> g_cache;

bool cacheGet(const PairKey& k, PairValue& v)
{
    std::lock_guard lock(g_cacheMutex);
    const auto it = g_cache.find(k);
    if (it == g_cache.end())
        return false;
    v = it->second;
    return true;
}

void cachePut(const PairKey& k, const PairValue& v)
{
    std::lock_guard lock(g_cacheMutex);
    if (g_cache.size() > 200000)
        g_cache.clear();
    g_cache[k] = v;
}

// The pair in a fixed order (so the same two parts, however they're listed, are one key): `swapped` when j comes first.
PairKey keyOf(const InterferenceItem& x, const InterferenceItem& y, int mode, bool& swapped)
{
    const auto* px = x.local.TShape().get();
    const auto* py = y.local.TShape().get();
    Quant r1 = quantize(relative(x.place, y.place));
    if (px == py) {
        const Quant r2 = quantize(relative(y.place, x.place));
        swapped = r2 < r1 || (r2 == r1 && std::hash<TopoDS_Shape>()(y.local) < std::hash<TopoDS_Shape>()(x.local));
        if (swapped)
            r1 = r2;
    } else {
        swapped = std::less<const void*>()(py, px);
        if (swapped)
            r1 = quantize(relative(y.place, x.place));
    }
    return swapped ? PairKey{y.local, x.local, r1, mode} : PairKey{x.local, y.local, r1, mode};
}

// The exact volume of a body as built, kept per shape.
double solidVolume(const TopoDS_Shape& s)
{
    static std::mutex m;
    static std::deque<std::pair<TopoDS_Shape, double>> kept;
    {
        std::lock_guard lock(m);
        for (const auto& [k, v] : kept)
            if (k.IsEqual(s))
                return v;
    }
    GProp_GProps g;
    BRepGProp::VolumeProperties(s, g);
    const double v = std::abs(g.Mass());
    std::lock_guard lock(m);
    kept.emplace_front(s, v);
    if (kept.size() > 2000)
        kept.pop_back();
    return v;
}

cc::kernel::Box3 localBox(const TopoDS_Shape& s)
{
    // (tightBox keeps only the last 64; a big assembly has hundreds of bodies, each looked at every check.)
    static std::mutex m;
    static std::deque<std::pair<TopoDS_Shape, cc::kernel::Box3>> kept;
    {
        std::lock_guard lock(m);
        for (const auto& [k, v] : kept)
            if (k.IsEqual(s))
                return v;
    }
    const cc::kernel::Box3 b = cc::kernel::tightBox(s);
    std::lock_guard lock(m);
    kept.emplace_front(s, b);
    if (kept.size() > 4000)
        kept.pop_back();
    return b;
}

struct WBox {
    double lo[3] = {1, 1, 1}, hi[3] = {0, 0, 0};
    bool empty = true;
};

WBox worldBox(const InterferenceItem& it)
{
    WBox w;
    if (it.kind == InterferenceItem::Kind::Polyline) {
        for (const auto& p : it.points)
            for (int k = 0; k < 3; ++k) {
                w.lo[k] = w.empty ? p[size_t(k)] : std::min(w.lo[k], p[size_t(k)]);
                w.hi[k] = w.empty ? p[size_t(k)] : std::max(w.hi[k], p[size_t(k)]);
                if (k == 2)
                    w.empty = false;
            }
    } else {
        const cc::kernel::Box3 b = localBox(it.local);
        if (b.empty)
            return w;
        const bool id = identity(it.place);
        for (int c = 0; c < 8; ++c) {
            Vec p{(c & 1) ? b.hi[0] : b.lo[0], (c & 2) ? b.hi[1] : b.lo[1], (c & 4) ? b.hi[2] : b.lo[2]};
            if (!id)
                p = xformPoint(it.place, p);
            for (int k = 0; k < 3; ++k) {
                w.lo[k] = w.empty ? p[size_t(k)] : std::min(w.lo[k], p[size_t(k)]);
                w.hi[k] = w.empty ? p[size_t(k)] : std::max(w.hi[k], p[size_t(k)]);
            }
            w.empty = false;
        }
    }
    for (int k = 0; k < 3 && !w.empty; ++k) {
        w.lo[k] -= it.radius + 1e-7;
        w.hi[k] += it.radius + 1e-7;
    }
    return w;
}

double boxGap(const WBox& a, const WBox& b)
{
    double s = 0;
    for (int k = 0; k < 3; ++k) {
        const double g = std::max({b.lo[k] - a.hi[k], a.lo[k] - b.hi[k], 0.0});
        s += g * g;
    }
    return std::sqrt(s);
}

int threadCount(int asked)
{
    if (asked > 0)
        return asked;
    const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
    return int(std::min(8u, hw));
}

// fn(i) for i in [0, n), on up to `threads` threads; each worker's kernel work stops when `stop` says so.
void parallelFor(size_t n, int threads, const std::function<bool()>& stop, const std::function<void(size_t)>& fn)
{
    if (n == 0)
        return;
    threads = std::max(1, std::min(threads, int(n)));
    std::atomic<size_t> next{0};
    auto work = [&] {
        cc::kernel::CancelScope scope(stop);
        for (;;) {
            if (stop())
                return;
            const size_t i = next.fetch_add(1);
            if (i >= n)
                return;
            fn(i);
        }
    };
    if (threads == 1) {
        work();
        return;
    }
    std::vector<std::thread> pool;
    for (int t = 0; t < threads; ++t)
        pool.emplace_back(work);
    for (std::thread& t : pool)
        t.join();
}

// Tests: CLEANCAD_TEST_KERNEL_FAULT=interference:<object> faults the work on a pair with that object (on Windows a real
// access violation, as OCCT's on a mesh body was; elsewhere the KernelFault it would come out as).
void testFault(const InterferenceItem& a, const InterferenceItem& b)
{
    static const char* v = std::getenv("CLEANCAD_TEST_KERNEL_FAULT");
    if (!v || std::string(v).rfind("interference:", 0) != 0)
        return;
    const std::string who = std::string(v).substr(13);
    if (who != a.object && who != b.object)
        return;
#ifdef _WIN32
    *static_cast<volatile int*>(nullptr) = 1;
#else
    throw cc::kernel::KernelFault("the geometry kernel crashed on this (test fault)");
#endif
}

std::string pairText(const InterferenceItem& a, const InterferenceItem& b) { return a.object + " / " + b.object; }

// The memory the system has free for the taking (MB), -1 not known.
long long availableMB()
{
#ifdef _WIN32
    MEMORYSTATUSEX s{};
    s.dwLength = sizeof(s);
    if (GlobalMemoryStatusEx(&s))
        return (long long)(s.ullAvailPhys / (1024 * 1024));
#elif defined(__linux__)
    std::ifstream f("/proc/meminfo");
    std::string key;
    long long kb = 0;
    std::string unit;
    while (f >> key >> kb >> unit)
        if (key == "MemAvailable:")
            return kb / 1024;
#endif
    return -1;
}

// What the threads' heaps keep of what they freed, given back (glibc keeps it per thread: 2.3 GB after an 8-thread check).
void giveBackMemory()
{
#if defined(__GLIBC__) && !defined(_WIN32)
    malloc_trim(0);
#endif
}

class MemoryGate {
public:
    struct Pass {
        MemoryGate* g;
        explicit Pass(MemoryGate* gate) : g(gate) {}
        Pass(const Pass&) = delete;
        Pass& operator=(const Pass&) = delete;
        Pass(Pass&& o) noexcept : g(std::exchange(o.g, nullptr)) {}
        ~Pass()
        {
            if (!g)
                return;
            // What the boolean freed back to the system: glibc keeps it in the thread's arena otherwise, and eight threads'
            // arenas held 2.3 GB of nothing (the gate then saw memory it could never get back).
            giveBackMemory();
            std::lock_guard lock(g->m);
            --g->running;
            g->cv.notify_all();
        }
    };
    Pass enter(const std::function<bool()>& stop)
    {
        static const long long floor = [] {
            const char* v = std::getenv("CLEANCAD_INTERFERENCE_FLOOR_MB");
            return v ? std::atoll(v) : 1500LL;
        }();
        std::unique_lock lock(m);
        bool waited = false;
        while (running > 0 && !stop()) {
            const long long free = availableMB();
            if (free < 0 || free >= floor)
                break;
            if (!waited) {
                ++waits;
                waited = true;
            }
            cv.wait_for(lock, std::chrono::milliseconds(50));
        }
        ++running;
        return Pass(this);
    }
    int waits = 0;

private:
    std::mutex m;
    std::condition_variable cv;
    int running = 0;
};


bool isBodyKind(InterferenceItem::Kind k) { return k == InterferenceItem::Kind::Solid || k == InterferenceItem::Kind::Mesh; }

// "Last checked": each object's shape and place under a scope, for changedOnly.
struct Seen {
    TopoDS_Shape local;
    Quant place;
};
std::mutex g_seenMutex;
std::map<std::string, std::unordered_map<std::string, Seen>> g_seen;

// The interference of one pair (in the first's coordinates), worked out.
PairValue interfere(const InterferenceItem& first, const InterferenceItem& second, const ProxSet& pa, const ProxSet& pb, bool exact,
                    double minVolume, int& kind, MemoryGate* gate = nullptr, const std::function<bool()>* stop = nullptr)
{
    // kind: 0 apart, 1 contained, 2 exact, 3 mesh
    PairValue v;
    const gp_Trsf id;
    const gp_Trsf rel = relative(first.place, second.place);
    const double margin = pa.margin() + pb.margin();
    const cc::kernel::ProxResult closest = cc::kernel::proxClosest(pa, id, pb, rel, margin + 1e-9, margin + 1e-9);
    if (!closest.found()) {
        // Faces apart: one wholly inside the other, or nothing.
        const InterferenceItem* inner = nullptr;
        const ProxSet* innerSet = nullptr;
        gp_Trsf innerPlace;
        if (pb.closed() && pb.inside(xformPoint(rel.Inverted(), pa.anyPoint()))) {
            inner = &first;
            innerSet = &pa;
        } else if (pa.closed() && pa.inside(xformPoint(rel, pb.anyPoint()))) {
            inner = &second;
            innerSet = &pb;
            innerPlace = rel;
        }
        if (!inner) {
            kind = 0;
            return v;
        }
        kind = 1;
        v.method = "contained";
        v.volume = inner->kind == InterferenceItem::Kind::Mesh ? innerSet->meshVolume() : solidVolume(inner->local);
        v.hit = v.volume > minVolume;
        if (inner->kind != InterferenceItem::Kind::Mesh)
            v.overlap = inner->local.Moved(TopLoc_Location(innerPlace));
        return v;
    }
    const bool solids = first.kind == InterferenceItem::Kind::Solid && second.kind == InterferenceItem::Kind::Solid;
    if (solids && exact) {
        kind = 2;
        v.method = "exact";
        std::optional<MemoryGate::Pass> pass;
        if (gate)
            pass.emplace(gate->enter(stop ? *stop : std::function<bool()>([] { return false; })));
        const TopoDS_Shape a = BRepBuilderAPI_Copy(first.local, true, false).Shape();
        const TopoDS_Shape b = BRepBuilderAPI_Copy(second.local, true, false).Shape().Moved(TopLoc_Location(rel));
        BRepAlgoAPI_Common alg;
        NCollection_List<TopoDS_Shape> args, tools;
        args.Append(a);
        tools.Append(b);
        alg.SetArguments(args);
        alg.SetTools(tools);
        alg.SetRunParallel(true);   // (OCCT's own pool: one long pair, a modelled thread, isn't left on one core)
        alg.SetNonDestructive(true);
        alg.SetUseOBB(true);
        cc::kernel::CancelProgress progress;
        alg.Build(progress.range());
        if (cc::kernel::cancelRequested())
            throw cc::kernel::Cancelled();
        if (!alg.IsDone() || alg.HasErrors())
            throw std::runtime_error("the intersect failed in the kernel");
        const TopoDS_Shape common = alg.Shape();
        if (!common.IsNull()) {
            GProp_GProps g;
            BRepGProp::VolumeProperties(common, g);
            v.volume = std::abs(g.Mass());
            v.hit = v.volume > minVolume;
            if (v.hit)
                v.overlap = common;
        }
        return v;
    }
    // From the triangles: a mesh never goes to a boolean (OCCT faults on one).
    kind = 3;
    v.method = "mesh";
    if (!pa.closed() || !pb.closed()) {
        // An open mesh has no inside: what crosses it is all there is to say.
        const cc::kernel::ProxResult cross = cc::kernel::proxClosest(pa, id, pb, rel, 1e-9, 0);
        v.hit = cross.found();
        v.volume = std::numeric_limits<double>::quiet_NaN();
        return v;
    }
    const double resolution = std::max(1e-3, 0.5 * std::max(pa.deflection(), pb.deflection()));
    v.volume = cc::kernel::proxOverlapVolume(pa, id, pb, rel, resolution);
    // B-rep triangles stand off their faces by up to the margins: within that it may only touch.
    const bool deep = margin <= 0 || cc::kernel::proxPenetration(pa, id, pb, rel) > margin;
    v.hit = std::isfinite(v.volume) && v.volume > minVolume && (deep || first.kind == InterferenceItem::Kind::Mesh ||
                                                                  second.kind == InterferenceItem::Kind::Mesh);
    return v;
}

} // namespace

void clearInterferenceCache()
{
    std::lock_guard lock(g_cacheMutex);
    g_cache.clear();
    std::lock_guard lock2(g_seenMutex);
    g_seen.clear();
}

std::vector<AllowedOverlap> allowedOverlaps(const Definition& def)
{
    std::vector<AllowedOverlap> out;
    const auto it = def.extras.find("allowed_overlaps");
    if (it == def.extras.end() || !it->is_array())
        return out;
    const auto side = [](const Json& j) {
        AllowedSide s;
        if (j.is_string()) {
            s.kind = "body";
            s.id = j.get<std::string>();
        } else if (j.is_object()) {
            s.kind = j.value("kind", "body");
            s.id = j.value("id", "");
        }
        return s;
    };
    for (const Json& e : *it) {
        if (!e.is_object() || !e.contains("a") || !e.contains("b"))
            continue;
        AllowedOverlap o{side(e["a"]), side(e["b"]), e.value("reason", "")};
        if (!o.a.id.empty() || o.a.kind == "occurrence")
            out.push_back(std::move(o));
    }
    return out;
}

bool allowedMatch(const AllowedSide& side, const InterferenceItem& item)
{
    if (side.kind == "body")
        return side.id == item.body || side.id == item.object;
    if (side.kind == "occurrence")
        return !side.id.empty() && (item.path == side.id || item.path.rfind(side.id + "/", 0) == 0);
    if (side.kind == "component")
        return std::find(item.components.begin(), item.components.end(), side.id) != item.components.end();
    return false;
}

namespace {

const AllowedOverlap* allowedFor(const std::vector<AllowedOverlap>& allowed, const InterferenceItem& x, const InterferenceItem& y)
{
    for (const AllowedOverlap& o : allowed)
        if ((allowedMatch(o.a, x) && allowedMatch(o.b, y)) || (allowedMatch(o.a, y) && allowedMatch(o.b, x)))
            return &o;
    return nullptr;
}

// Pairs whose boxes come within `reach` of each other, swept along the axis their boxes spread most on.
std::vector<std::pair<size_t, size_t>> boxPairs(const std::vector<WBox>& boxes, double reach)
{
    std::vector<size_t> order;
    for (size_t i = 0; i < boxes.size(); ++i)
        if (!boxes[i].empty)
            order.push_back(i);
    int axis = 0;
    double spread[3] = {0, 0, 0};
    for (int k = 0; k < 3; ++k) {
        double lo = kInf, hi = -kInf;
        for (size_t i : order) {
            lo = std::min(lo, boxes[i].lo[k] + boxes[i].hi[k]);
            hi = std::max(hi, boxes[i].lo[k] + boxes[i].hi[k]);
        }
        spread[k] = hi - lo;
        if (spread[k] > spread[axis])
            axis = k;
    }
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return boxes[a].lo[axis] < boxes[b].lo[axis]; });
    std::vector<std::pair<size_t, size_t>> out;
    for (size_t oi = 0; oi < order.size(); ++oi) {
        const size_t i = order[oi];
        for (size_t oj = oi + 1; oj < order.size(); ++oj) {
            const size_t j = order[oj];
            if (boxes[j].lo[axis] > boxes[i].hi[axis] + reach)
                break;
            bool apart = false;
            for (int k = 0; k < 3; ++k)
                if (k != axis && (boxes[j].lo[k] > boxes[i].hi[k] + reach || boxes[i].lo[k] > boxes[j].hi[k] + reach))
                    apart = true;
            if (!apart)
                out.push_back({std::min(i, j), std::max(i, j)});
        }
    }
    return out;
}

std::vector<WBox> boxesOf(const std::vector<InterferenceItem>& items, int threads, const std::function<bool()>& stop)
{
    std::vector<WBox> boxes(items.size());
    parallelFor(items.size(), threads, stop, [&](size_t i) {
        try {
            cc::kernel::catchingFaults([&] { boxes[i] = worldBox(items[i]); });
        } catch (const std::exception& e) {
            spdlog::warn("interference: no box for {}: {}", items[i].object, e.what());
        }
    });
    return boxes;
}

// The sets of the items the pairs need, each shape's built once (on all threads).
std::vector<std::shared_ptr<const ProxSet>> setsOf(const std::vector<InterferenceItem>& items, const std::vector<char>& needed, int threads,
                                                   const std::function<bool()>& stop, std::vector<InterferenceFailure>& failed)
{
    std::vector<std::shared_ptr<const ProxSet>> sets(items.size());
    std::vector<size_t> todo;
    for (size_t i = 0; i < items.size(); ++i)
        if (needed[i])
            todo.push_back(i);
    std::mutex m;
    parallelFor(todo.size(), threads, stop, [&](size_t k) {
        const InterferenceItem& it = items[todo[k]];
        try {
            cc::kernel::catchingFaults([&] {
                if (it.kind == InterferenceItem::Kind::Polyline)
                    sets[todo[k]] = ProxSet::ofPolyline(it.points, it.radius);
                else
                    sets[todo[k]] = ProxSet::ofShape(it.local);
            });
        } catch (const std::exception& e) {
            std::lock_guard lock(m);
            failed.push_back({it.object, "", std::string("couldn't mesh it: ") + e.what()});
        }
    });
    return sets;
}


} // namespace

std::vector<InterferenceItem> interferenceItems(const RegenResult& r, const LiveAssembly* live)
{
    std::vector<InterferenceItem> out;
    if (!r.finalState)
        return out;
    for (const PlacedBody& p : placedBodies(r)) {
        const Body* b = r.finalState->body(p.body);
        if (!b)
            continue;
        InterferenceItem it;
        it.object = p.object;
        it.body = p.body;
        it.path = p.path;
        it.local = b->shape;
        if (!p.path.empty() && r.assembly)
            it.place = trsfOf(live ? live->pose(p.part) : r.assembly->poses[size_t(p.part)]);
        it.shape = identity(it.place) ? b->shape : b->shape.Moved(TopLoc_Location(it.place));
        it.kind = cc::kernel::isMeshShape(b->shape) ? InterferenceItem::Kind::Mesh
                : b->isSurface()                    ? InterferenceItem::Kind::Surface
                                                    : InterferenceItem::Kind::Solid;
        // One part: an inserted design's, a derived one's or an imported file's bodies, in one placement.
        if (r.definition) {
            const FeaturePtr f = r.definition->feature(b->createdBy);
            if (f && (f->type == "external_design" || f->type == "base_feature" || f->type == "derive"))
                it.group = p.path + "|" + b->createdBy;
        }
        it.components.push_back(b->owner);
        if (r.assembly)
            for (int i = p.part; i > 0 && size_t(i) < r.assembly->instances.size(); i = r.assembly->instances[size_t(i)].parent)
                it.components.push_back(r.assembly->instances[size_t(i)].component);
        out.push_back(std::move(it));
    }
    return out;
}

InterferenceReport checkInterference(const std::vector<InterferenceItem>& items, const InterferenceOptions& o)
{
    const auto t0 = std::chrono::steady_clock::now();
    InterferenceReport rep;
    InterferenceStats& st = rep.stats;
    st.bodies = int(items.size());
    st.threads = threadCount(o.threads);
    std::shared_ptr<std::atomic<bool>> stopFlag;
    std::unique_ptr<ProgressTask> task;
    if (!o.label.empty()) {
        task = std::make_unique<ProgressTask>(o.label, 0);
        stopFlag = task->enableStop();
    }
    const std::function<bool()> stop = [&] { return (o.cancel && o.cancel->load()) || (stopFlag && stopFlag->load()); };

    // 1. Boxes.
    if (task)
        task->update(0, "boxes");
    const std::vector<WBox> boxes = boxesOf(items, st.threads, stop);
    std::vector<std::pair<size_t, size_t>> pairs = boxPairs(boxes, 0);
    st.pairs = int(pairs.size());

    // Which changed since the last check under this scope.
    std::vector<char> changed(items.size(), 1);
    if (o.changedOnly && !o.scope.empty()) {
        std::lock_guard lock(g_seenMutex);
        const auto& seen = g_seen[o.scope];
        for (size_t i = 0; i < items.size(); ++i) {
            const auto it = seen.find(items[i].object);
            changed[i] = it == seen.end() || !it->second.local.IsEqual(items[i].local) || it->second.place != quantize(items[i].place);
        }
    }

    // 2. What isn't looked at.
    struct Work {
        size_t i, j;
        const AllowedOverlap* allowed = nullptr;
    };
    std::vector<Work> work;
    for (const auto& [i, j] : pairs) {
        const InterferenceItem& x = items[i];
        const InterferenceItem& y = items[j];
        if (!isBodyKind(x.kind) || !isBodyKind(y.kind)) {
            ++st.surfaces;
            continue;
        }
        if (!o.withinParts && !x.group.empty() && x.group == y.group) {
            ++st.samePart;
            continue;
        }
        const AllowedOverlap* allowed = allowedFor(o.allowed, x, y);
        if (allowed && !o.reportAllowed) {
            ++st.allowed;
            continue;
        }
        if (o.changedOnly && !changed[i] && !changed[j]) {
            ++st.unchanged;
            continue;
        }
        work.push_back({i, j, allowed});
    }

    // 3. Cached answers; the rest worked out.
    struct Answer {
        bool done = false, swapped = false, cached = false;
        PairKey key;
        PairValue value;
    };
    std::vector<Answer> answers(work.size());
    std::vector<size_t> todo;
    std::vector<char> needed(items.size(), 0);
    for (size_t k = 0; k < work.size(); ++k) {
        Answer& a = answers[k];
        a.key = keyOf(items[work[k].i], items[work[k].j], o.exact ? 0 : 1, a.swapped);
        if (cacheGet(a.key, a.value)) {
            a.done = a.cached = true;
            ++st.cached;
            continue;
        }
        todo.push_back(k);
        needed[work[k].i] = needed[work[k].j] = 1;
    }
    if (task)
        task->setTotal(int(todo.size()));
    // 4, 5. Triangles, then the kernel where they can't tell.
    const auto setsAt = std::chrono::steady_clock::now();
    const std::vector<std::shared_ptr<const ProxSet>> sets = setsOf(items, needed, st.threads, stop, rep.failed);
    {
        size_t n = 0, total = 0;
        for (const auto& s : sets)
            if (s) {
                ++n;
                total += s->primitives();
            }
        spdlog::info("interference: {} bodies' triangles, {} in all, {:.1f} s", n, total,
                     std::chrono::duration<double>(std::chrono::steady_clock::now() - setsAt).count());
    }
    // The heaviest pairs first (the most triangles: a modelled thread), so the longest isn't started last.
    const auto weight = [&](size_t k) {
        const auto& p = sets[work[k].i];
        const auto& q = sets[work[k].j];
        return (p ? p->primitives() : 0) + (q ? q->primitives() : 0);
    };
    std::stable_sort(todo.begin(), todo.end(), [&](size_t a, size_t b) { return weight(a) > weight(b); });
    MemoryGate gate;
    std::mutex m;
    std::atomic<int> done{0};
    const auto runPair = [&](size_t k) {
        Answer& a = answers[k];
        const InterferenceItem& x = items[work[k].i];
        const InterferenceItem& y = items[work[k].j];
        const InterferenceItem& first = a.swapped ? y : x;
        const InterferenceItem& second = a.swapped ? x : y;
        const auto& pa = sets[a.swapped ? work[k].j : work[k].i];
        const auto& pb = sets[a.swapped ? work[k].i : work[k].j];
        int kind = -1;
        std::string error;
        const auto started = std::chrono::steady_clock::now();
        if (pa && pb) {
            try {
                cc::kernel::catchingFaults([&] {
                    testFault(x, y);
                    a.value = interfere(first, second, *pa, *pb, o.exact, o.minVolume, kind, &gate, &stop);
                });
                a.done = true;
                const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
                if (took > 5)
                    spdlog::info("interference {}: {:.1f} s ({} triangles)", pairText(x, y), took, weight(k));
            } catch (const cc::kernel::Cancelled&) {
            } catch (const Standard_Failure& e) {
                error = std::string("the kernel failed: ") + (*e.what() ? e.what() : e.ExceptionType());
            } catch (const std::exception& e) {
                error = e.what();
            }
        }
        const int n = ++done;
        std::lock_guard lock(m);
        if (task)
            task->update(n, x.object + " / " + y.object);
        if (!error.empty()) {
            spdlog::warn("interference {}: {}", pairText(x, y), error);
            rep.failed.push_back({x.object, y.object, error});
            return;
        }
        if (!a.done)
            return;
        switch (kind) {
        case 0: ++st.apart; break;
        case 1: ++st.contained; break;
        case 2: ++st.exact; break;
        case 3: ++st.mesh; break;
        default: break;
        }
        cachePut(a.key, a.value);
    };
    std::vector<size_t> heavy, light;
    for (size_t k : todo)
        (weight(k) > 60000 && o.exact ? heavy : light).push_back(k);
    std::thread lane;
    if (!heavy.empty())
        lane = std::thread([&] { parallelFor(heavy.size(), 1, stop, [&](size_t t) { runPair(heavy[t]); }); });
    parallelFor(light.size(), std::max(1, st.threads - (heavy.empty() ? 0 : 1)), stop, [&](size_t t) { runPair(light[t]); });
    if (lane.joinable())
        lane.join();
    rep.cancelled = stop();
    if (gate.waits)
        spdlog::info("interference: {} pairs waited for memory (under the floor)", gate.waits);
    giveBackMemory();
    st.failed = int(rep.failed.size());

    for (size_t k = 0; k < work.size(); ++k) {
        const Answer& a = answers[k];
        if (!a.done || !a.value.hit)
            continue;
        const InterferenceItem& x = items[work[k].i];
        const InterferenceItem& y = items[work[k].j];
        const InterferenceItem& first = a.swapped ? y : x;
        InterferenceHit h;
        h.a = x.object < y.object ? x.object : y.object;
        h.b = x.object < y.object ? y.object : x.object;
        h.volume = a.value.volume;
        h.method = a.value.method;
        h.cached = a.cached;
        if (!a.value.overlap.IsNull())
            h.overlap = identity(first.place) ? a.value.overlap : a.value.overlap.Moved(TopLoc_Location(first.place));
        if (work[k].allowed) {
            h.isAllowed = true;
            h.allowed = work[k].allowed->reason;
            rep.allowed.push_back(std::move(h));
        } else {
            rep.hits.push_back(std::move(h));
        }
    }
    const auto bigger = [](const InterferenceHit& a, const InterferenceHit& b) {
        const double va = std::isfinite(a.volume) ? a.volume : kInf, vb = std::isfinite(b.volume) ? b.volume : kInf;
        return va > vb;
    };
    std::stable_sort(rep.hits.begin(), rep.hits.end(), bigger);
    std::stable_sort(rep.allowed.begin(), rep.allowed.end(), bigger);

    if (!o.scope.empty() && !rep.cancelled) {
        std::lock_guard lock(g_seenMutex);
        auto& seen = g_seen[o.scope];
        for (const InterferenceItem& it : items)
            seen[it.object] = {it.local, quantize(it.place)};
    }
    st.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (st.seconds > 1)
        spdlog::info("interference: {} bodies, {} pairs by box ({} one part's, {} allowed), {} cached, {} apart, {} inside, {} exact, "
                     "{} by triangles, {} failed, {} threads, {:.1f} s",
                     st.bodies, st.pairs, st.samePart, st.allowed, st.cached, st.apart, st.contained, st.exact, st.mesh, st.failed,
                     st.threads, st.seconds);
    return rep;
}

std::vector<InterferenceHit> findInterference(const std::vector<InterferenceItem>& items, const std::atomic<bool>* cancel)
{
    InterferenceOptions o;
    o.withinParts = true;
    o.cancel = cancel;
    return checkInterference(items, o).hits;
}

// ---- Clearance -------------------------------------------------------------------------------------------------------

namespace {

// The faces / edges near the nearest primitives, in the world: what BRepExtrema refines on.
TopoDS_Shape nearPart(const InterferenceItem& it, const ProxSet& set, const std::set<int>& prims)
{
    BRep_Builder bb;
    TopoDS_Compound c;
    bb.MakeCompound(c);
    if (it.kind == InterferenceItem::Kind::Polyline) {
        for (int p : prims) {
            // (segments are consecutive points; a lone point a vertex)
            const size_t i = size_t(p);
            const auto& a = it.points[std::min(i, it.points.size() - 1)];
            const auto& b = it.points[std::min(i + 1, it.points.size() - 1)];
            const gp_Pnt pa(a[0], a[1], a[2]), pb(b[0], b[1], b[2]);
            if (pa.Distance(pb) > 1e-9)
                bb.Add(c, BRepBuilderAPI_MakeEdge(pa, pb).Edge());
            else
                bb.Add(c, BRepBuilderAPI_MakeVertex(pa).Vertex());
        }
        return c;
    }
    std::set<int> subs;
    for (int p : prims)
        if (const int s = set.subShapeOf(p); s >= 0)
            subs.insert(s);
    for (int s : subs)
        bb.Add(c, set.subShapes()[size_t(s)].Moved(TopLoc_Location(it.place)));
    return c;
}

bool exactable(const InterferenceItem& it, const ProxSet& s)
{
    return it.kind == InterferenceItem::Kind::Polyline || (s.brep() && it.kind != InterferenceItem::Kind::Mesh);
}

// The clearance of a pair, worked out: distances in the world, points in the first's coordinates for the cache.
void tubeDepth(PairValue& value, const InterferenceItem& first, const InterferenceItem& second,
               const ProxSet& pa, const ProxSet& pb, double step, bool exact, const std::function<bool()>& stop)
{
    const bool reversed = second.kind == InterferenceItem::Kind::Polyline;
    const auto& tube = reversed ? second : first;
    const auto& body = reversed ? first : second;
    const ProxSet& surface = reversed ? pa : pb;
    if (tube.kind != InterferenceItem::Kind::Polyline || !surface.closed() || !value.found) return;
    if (value.distance > 0 && value.contact != "inside") return;
    const gp_Trsf local = body.place.Inverted();
    const auto box = surface.box();
    double depth = 0;
    Vec deepest{}, nearest{};
    for (size_t i = 1; i < tube.points.size(); ++i) {
        const Vec a = xformPoint(local, tube.points[i-1]), b = xformPoint(local, tube.points[i]);
        double begin = 0, end = 1, length2 = 0;
        for (int k = 0; k < 3; ++k) {
            const double delta = b[k] - a[k]; length2 += delta * delta;
            if (std::abs(delta) < 1e-14) {
                if (a[k] < box[0][k] || a[k] > box[1][k]) end = -1;
            } else {
                double lo = (box[0][k] - a[k]) / delta, hi = (box[1][k] - a[k]) / delta;
                if (lo > hi) std::swap(lo, hi);
                begin = std::max(begin, lo); end = std::min(end, hi);
            }
        }
        if (end < begin) continue;
        const int n = std::max(1, int(std::ceil(std::sqrt(length2) * (end - begin) / step)));
        for (int j = 0; j <= n; ++j) {
            if ((j & 31) == 0 && stop()) throw cc::kernel::Cancelled();
            const double t = begin + (end - begin) * double(j) / n;
            Vec p; for (int k = 0; k < 3; ++k) p[k] = a[k] + t * (b[k] - a[k]);
            if (!surface.inside(p)) continue;
            const auto pointSet = ProxSet::ofPolyline({p});
            const auto hit = cc::kernel::proxClosest(*pointSet, gp_Trsf(), surface, gp_Trsf());
            if (hit.found() && hit.distance > depth) { depth = hit.distance; deepest = p; nearest = hit.b; }
        }
    }
    if (depth <= 1e-9) return;
    if (exact && !body.local.IsNull() && body.kind == InterferenceItem::Kind::Solid) {
        const gp_Pnt p(deepest[0], deepest[1], deepest[2]);
        BRepClass3d_SolidClassifier classifier(body.local, p, 1e-7);
        if (classifier.State() != TopAbs_IN) return;
        // A point inside a solid has zero solid distance. Measure its boundary.
        BRep_Builder builder;
        TopoDS_Compound boundary;
        builder.MakeCompound(boundary);
        for (const auto& face : surface.subShapes()) builder.Add(boundary, face);
        BRepExtrema_DistShapeShape distance(BRepBuilderAPI_MakeVertex(p).Shape(), boundary);
        if (distance.IsDone() && distance.NbSolution()) {
            depth = distance.Value();
            const auto q = distance.PointOnShape2(1); nearest = {q.X(), q.Y(), q.Z()};
        }
    }
    if (-depth - tube.radius >= value.distance) return;
    value.distance = -depth - tube.radius; value.depth = depth + tube.radius;
    value.contact = "overlapping"; value.method = "sampled-depth";
    const gp_Trsf toFirst = first.place.Inverted();
    const Vec p = xformPoint(toFirst, xformPoint(body.place, deepest));
    const Vec q = xformPoint(toFirst, xformPoint(body.place, nearest));
    value.pa = reversed ? q : p; value.pb = reversed ? p : q;
}

PairValue clear(const InterferenceItem& first, const InterferenceItem& second, const ProxSet& pa, const ProxSet& pb, double limit,
                bool exact, const std::function<PairValue()>& interferenceOf)
{
    PairValue v;
    const double radii = first.radius + second.radius;
    const double margins = pa.margin() + pb.margin();
    const double upTo = std::isfinite(limit) ? limit + radii + margins + 1e-9 : kInf;
    const cc::kernel::ProxResult r = cc::kernel::proxClosest(pa, first.place, pb, second.place, upTo);
    const gp_Trsf toFirst = first.place.Inverted();
    const auto inside = [&] {
        // One wholly inside the other (closed), whatever their faces' distance.
        const gp_Trsf rel = relative(first.place, second.place);
        return (pb.closed() && pb.inside(xformPoint(rel.Inverted(), pa.anyPoint()))) || (pa.closed() && pa.inside(xformPoint(rel, pb.anyPoint())));
    };
    if (!r.found()) {
        if (inside()) {
            // (its faces' distance, however far)
            const cc::kernel::ProxResult all = cc::kernel::proxClosest(pa, first.place, pb, second.place);
            v.found = true;
            v.contact = "inside";
            v.method = "mesh";
            v.distance = all.found() ? all.distance - radii : 0;
            v.pa = xformPoint(toFirst, all.a);
            v.pb = xformPoint(toFirst, all.b);
            return v;
        }
        v.beyond = std::isfinite(limit) ? limit : kInf;
        return v;
    }
    v.found = true;
    v.method = "mesh";
    double d = r.distance;
    Vec a = r.a, b = r.b;
    if (exact && exactable(first, pa) && exactable(second, pb) && d > 0) {
        const auto nearPairs = cc::kernel::proxNear(pa, first.place, pb, second.place, d + margins + 1e-9, 20000);
        std::set<int> sa, sb;
        for (const auto& [x, y] : nearPairs) {
            sa.insert(x);
            sb.insert(y);
        }
        const TopoDS_Shape ca = nearPart(first, pa, sa), cb = nearPart(second, pb, sb);
        BRepExtrema_DistShapeShape ext(ca, cb);
        if (ext.IsDone() && ext.NbSolution() > 0) {
            d = ext.Value();
            const gp_Pnt p1 = ext.PointOnShape1(1), p2 = ext.PointOnShape2(1);
            a = {p1.X(), p1.Y(), p1.Z()};
            b = {p2.X(), p2.Y(), p2.Z()};
            v.method = "exact";
        }
    } else if (exact && exactable(first, pa) && exactable(second, pb)) {
        v.method = "exact";
    }
    v.pa = xformPoint(toFirst, a);
    v.pb = xformPoint(toFirst, b);
    v.distance = d - radii;
    if (d <= 1e-9 && isBodyKind(first.kind) && isBodyKind(second.kind)) {
        // Crossing or touching: the interference says which (exact where it can, cached alike).
        const PairValue i = interferenceOf();
        v.contact = i.hit ? "overlapping" : "touching";
        if (i.hit && pa.closed() && pb.closed())
            v.depth = cc::kernel::proxPenetration(pa, first.place, pb, second.place);
        v.distance = v.depth > 0 ? -v.depth : 0.0;
    } else if (v.distance <= 1e-9) {
        v.contact = v.distance < -1e-9 ? "overlapping" : "touching";
        v.depth = std::max(0.0, -v.distance);
    } else if (inside()) {
        v.contact = "inside";
    }
    return v;
}

} // namespace

ClearanceReport checkClearance(const std::vector<InterferenceItem>& items, const ClearanceOptions& o)
{
    const auto t0 = std::chrono::steady_clock::now();
    ClearanceReport rep;
    InterferenceStats& st = rep.stats;
    st.bodies = int(items.size());
    st.threads = threadCount(o.threads);
    std::unique_ptr<ProgressTask> task;
    std::shared_ptr<std::atomic<bool>> stopFlag;
    if (!o.label.empty()) {
        task = std::make_unique<ProgressTask>(o.label, 0);
        stopFlag = task->enableStop();
    }
    const std::function<bool()> stop = [&] { return (o.cancel && o.cancel->load()) || (stopFlag && stopFlag->load()); };
    const std::vector<WBox> boxes = boxesOf(items, st.threads, stop);
    std::set<std::string> of(o.of.begin(), o.of.end());

    struct Cand {
        size_t i, j;
        double lb;
        const AllowedOverlap* allowed = nullptr;
    };
    std::vector<Cand> cands;
    const auto consider = [&](size_t i, size_t j) {
        const InterferenceItem& x = items[i];
        const InterferenceItem& y = items[j];
        const auto in = [&](const InterferenceItem& i) { return of.count(i.object) || (!i.body.empty() && of.count(i.body)); };
        if (!of.empty() && !in(x) && !in(y))
            return;
        if (!o.withinParts && !x.group.empty() && x.group == y.group) {
            ++st.samePart;
            return;
        }
        const AllowedOverlap* allowed = allowedFor(o.allowed, x, y);
        if (allowed && !o.reportAllowed) {
            ++st.allowed;
            return;
        }
        cands.push_back({i, j, boxGap(boxes[i], boxes[j]), allowed});
    };
    if (o.minGap >= 0) {
        for (const auto& [i, j] : boxPairs(boxes, o.minGap))
            consider(i, j);
    } else {
        for (size_t i = 0; i < items.size(); ++i)
            for (size_t j = i + 1; j < items.size(); ++j)
                if (!boxes[i].empty && !boxes[j].empty)
                    consider(i, j);
    }
    st.pairs = int(cands.size());
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.lb < b.lb; });

    std::vector<char> needed(items.size(), 0);
    for (const Cand& c : cands)
        needed[c.i] = needed[c.j] = 1;
    if (task)
        task->update(0, "meshing");
    const std::vector<std::shared_ptr<const ProxSet>> sets = setsOf(items, needed, st.threads, stop, rep.failed);

    std::mutex m;
    std::vector<ClearanceRow> rows;
    double nth = kInf;   // closest mode: the n-th best so far
    const auto evaluate = [&](const Cand& c, double limit) {
        const InterferenceItem& x = items[c.i];
        const InterferenceItem& y = items[c.j];
        const auto& sx = sets[c.i];
        const auto& sy = sets[c.j];
        if (!sx || !sy)
            return;
        // Polylines aren't kept (nothing names their shape); the rest by their shapes.
        const bool keyed = x.kind != InterferenceItem::Kind::Polyline && y.kind != InterferenceItem::Kind::Polyline;
        bool swapped = false;
        PairKey key;
        if (keyed)
            key = keyOf(x, y, o.exact ? 2 : 3, swapped);
        const InterferenceItem& first = swapped ? y : x;
        const InterferenceItem& second = swapped ? x : y;
        const ProxSet& pf = swapped ? *sy : *sx;
        const ProxSet& ps = swapped ? *sx : *sy;
        PairValue v;
        bool cached = false;
        if (keyed && cacheGet(key, v) && (v.found || v.beyond >= limit))
            cached = true;
        if (!cached) {
            std::string error;
            try {
                cc::kernel::catchingFaults([&] {
                    testFault(x, y);
                    v = clear(first, second, pf, ps, limit, o.exact, [&] {
                        bool sw = false;
                        const PairKey ik = keyOf(first, second, 0, sw);
                        PairValue iv;
                        if (cacheGet(ik, iv))
                            return iv;
                        int kind = 0;
                        iv = sw ? interfere(second, first, ps, pf, true, 1e-6, kind) : interfere(first, second, pf, ps, true, 1e-6, kind);
                        cachePut(ik, iv);
                        return iv;
                    });
                    if (o.penetrationStep > 0) tubeDepth(v, first, second, pf, ps, o.penetrationStep, o.exact, stop);
                });
            } catch (const cc::kernel::Cancelled&) {
                return;
            } catch (const Standard_Failure& e) {
                error = std::string("the kernel failed: ") + (*e.what() ? e.what() : e.ExceptionType());
            } catch (const std::exception& e) {
                error = e.what();
            }
            if (!error.empty()) {
                std::lock_guard lock(m);
                rep.failed.push_back({x.object, y.object, error});
                return;
            }
            if (keyed)
                cachePut(key, v);
        }
        std::lock_guard lock(m);
        if (cached)
            ++st.cached;
        if (!v.found)
            ++st.apart;
        else if (v.method == "exact")
            ++st.exact;
        else
            ++st.mesh;
        if (!v.found)
            return;
        ClearanceRow row;
        row.a = x.object;
        row.b = y.object;
        row.distance = v.distance;
        const Vec pa = xformPoint(first.place, v.pa), pb = xformPoint(first.place, v.pb);
        row.pa = swapped ? pb : pa;
        row.pb = swapped ? pa : pb;
        row.method = v.method;
        row.contact = v.contact;
        row.depth = v.depth;
        row.cached = cached;
        if (c.allowed) {
            row.isAllowed = true;
            row.allowed = c.allowed->reason;
        }
        rows.push_back(std::move(row));
    };

    if (o.minGap >= 0) {
        if (task)
            task->setTotal(int(cands.size()));
        std::atomic<int> done{0};
        parallelFor(cands.size(), st.threads, stop, [&](size_t k) {
            evaluate(cands[k], o.minGap);
            if (task)
                task->update(++done, items[cands[k].i].object + " / " + items[cands[k].j].object);
        });
    } else {
        // Nearest boxes first, a batch at a time, until the next box is further than the n-th nearest found.
        const size_t batch = size_t(std::max(16, st.threads * 4));
        const int want = std::max(1, o.closest);
        size_t at = 0;
        while (at < cands.size() && !stop()) {
            if (cands[at].lb > nth)
                break;
            const size_t end = std::min(cands.size(), at + batch);
            const double limit = nth;
            parallelFor(end - at, st.threads, stop, [&](size_t k) {
                if (cands[at + k].lb <= limit)
                    evaluate(cands[at + k], limit);
            });
            at = end;
            std::lock_guard lock(m);
            std::vector<double> ds;
            for (const ClearanceRow& r : rows)
                if (!r.isAllowed)
                    ds.push_back(r.distance);
            if (int(ds.size()) >= want) {
                std::nth_element(ds.begin(), ds.begin() + (want - 1), ds.end());
                nth = std::max(0.0, ds[size_t(want - 1)]);
            }
            if (task)
                task->update(int(at), "");
        }
    }
    rep.cancelled = stop();
    std::sort(rows.begin(), rows.end(), [](const ClearanceRow& a, const ClearanceRow& b) { return a.distance < b.distance; });
    int kept = 0;
    for (ClearanceRow& r : rows) {
        if (o.minGap >= 0 && r.distance >= o.minGap && r.contact.empty())
            continue;
        if (r.isAllowed) {
            rep.allowed.push_back(std::move(r));
            continue;
        }
        if (o.minGap < 0 && kept >= std::max(1, o.closest))
            continue;
        ++kept;
        rep.rows.push_back(std::move(r));
    }
    st.failed = int(rep.failed.size());
    st.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return rep;
}

} // namespace cc::doc

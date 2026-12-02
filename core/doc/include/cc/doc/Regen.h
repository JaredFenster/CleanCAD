#pragma once

// Regeneration: runs a definition's timeline with a per-feature cache, on a worker thread.

#include "cc/doc/Assembly.h"
#include "cc/doc/Definition.h"
#include "cc/doc/Model.h"
#include "cc/kernel/Mesh.h"
#include "cc/kernel/MeshCache.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <type_traits>
#include <unordered_map>

namespace cc::doc {

class RegenCache;

struct RegenResult {
    uint64_t generation = 0;                                   // document generation it was built from
    DefinitionPtr definition;
    ParameterValues values;
    std::vector<FeatureRecord> records;                        // one per feature, timeline order
    std::vector<std::shared_ptr<const ModelState>> states;     // state after each feature
    std::shared_ptr<const ModelState> finalState;              // at the rollback marker
    std::map<std::string, std::shared_ptr<const cc::kernel::MeshData>> meshes;
    // A body's mesh: the regeneration's, else made (or read from the disk cache) the first time it's asked for and kept here.
    std::shared_ptr<const cc::kernel::MeshData> meshFor(const std::string& bodyId) const;
    std::weak_ptr<RegenCache> meshCache;   // where meshFor looks first and keeps what it makes (by shape, shared with edits)
    AssemblyPtr assembly;                                      // null: no occurrences or joints
    double ms = 0;
    int built = 0;                                             // features actually rebuilt (not cached)
    int carried = 0;                                           // standalone features carried onto a changed model, not built
    bool geometryDeferred = false;                            // assembly-only lock refresh: save resolves following geometry first
    // Started from the state kept in the design's file (cc/doc/StateFile.h): the features before this index weren't built
    // (their states null; Document::stateBefore builds them when asked). 0: built (or cached) all the way.
    size_t skippedTo = 0;

    std::string bodyName(const std::string& id) const;
    size_t errorCount() const;

    // describe()'s text, once asked for (a result never changes once published: cc/doc/Describe.h describeText).
    mutable std::mutex describedMutex;
    mutable std::shared_ptr<const std::string> described;
    mutable std::mutex lazyMutex;
    mutable std::map<std::string, std::shared_ptr<const cc::kernel::MeshData>> lazyMeshes;   // meshFor's
};
using RegenResultPtr = std::shared_ptr<const RegenResult>;

// Results of individual features keyed by everything they depend on.
class RegenCache : public std::enable_shared_from_this<RegenCache> {
public:
    explicit RegenCache(size_t capacity = 4096) : m_capacity(capacity) {}
    // Also look tessellations up on disk (and store new ones there). Off by default (tests).
    void setDiskCache(std::shared_ptr<cc::kernel::MeshDiskCache> disk)
    {
        std::lock_guard lock(m_mutex);
        m_disk = std::move(disk);
    }
    struct Entry {
        std::shared_ptr<const ModelState> state;
        FeatureRecord record;
    };
    std::optional<Entry> get(uint64_t key);
    void put(uint64_t key, Entry e);
    void clear();
    // A design's built state from its file (cc/doc/StateFile.h): a regeneration whose chain reaches its key starts there,
    // nothing before it built (regenerate's skipAhead). Kept apart from the entries (never pushed out by them).
    struct Seed {
        std::shared_ptr<const ModelState> state;
        std::vector<FeatureRecord> records;   // every feature's up to and including the one it's after
    };
    void seed(uint64_t key, Seed s);
    std::optional<Seed> seedFor(uint64_t key);
    // A state kept under the old kind of chain key (files kept before StateFile.h's kStateKeys 2): regenerate tries them, once,
    // by the chain worked out the old way, when no seed of the new kind fits; one found is seeded again under the new key.
    void seedLegacy(uint64_t key, Seed s);
    bool hasLegacySeeds();
    std::optional<Seed> takeLegacySeed(uint64_t key);
    void dropLegacySeeds();
    // What an independent feature made, keyed by its own inputs rather than the entire preceding timeline. Stored bodies,
    // ground sketches and selected new-body features can be carried onto a changed model without building or meshing again.
    struct Made {
        std::vector<std::shared_ptr<const Body>> bodies;
        std::shared_ptr<const SketchGeometry> sketch;
        std::optional<FeatureTool> tool;
        FeatureRecord record;
    };
    std::optional<Made> made(uint64_t key);
    void putMade(uint64_t key, Made m);

    // Tessellations keyed by shape identity; untouched bodies are never re-meshed.
    // tessellate false: only what's kept (in memory or on disk), null if it would have to be made (regenerate reads those on
    // several threads, then makes the rest one at a time: making writes into the shape, which other bodies may share).
    std::shared_ptr<const cc::kernel::MeshData> mesh(const TopoDS_Shape& shape, bool tessellate = true);
    // A model's meshes in one file (MeshDiskCache::loadPack / storePack, by its state's key): what a regeneration started from a
    // design's kept state reads instead of a file a body, each noted by its shape as mesh() would have it. storePack writes on a
    // thread of its own.
    std::vector<std::shared_ptr<const cc::kernel::MeshData>> loadPack(uint64_t key, const std::vector<std::shared_ptr<const Body>>& bodies);
    void storePack(uint64_t key, const std::vector<std::shared_ptr<const Body>>& bodies,
                   std::vector<std::shared_ptr<const cc::kernel::MeshData>> meshes);
    bool hasMesh(const TopoDS_Shape& shape);

    // Cumulative work, including previews, history reconstruction and superseded builds. Forks sharing this cache share
    // these counters too. Reading them never starts or waits for a rebuild.
    Json buildStats() const;
    void recordBuild(const Json& stats);

private:
    mutable std::mutex m_statsMutex;
    Json m_stats = Json::object();
    std::mutex m_mutex;
    size_t m_capacity;
    std::list<uint64_t> m_lru;
    std::unordered_map<uint64_t, std::pair<Entry, std::list<uint64_t>::iterator>> m_entries;
    std::unordered_map<size_t, std::pair<TopoDS_Shape, std::shared_ptr<const cc::kernel::MeshData>>> m_meshes;
    std::shared_ptr<cc::kernel::MeshDiskCache> m_disk;
    std::unordered_map<size_t, std::pair<TopoDS_Shape, uint64_t>> m_diskKeys;   // (looked for on disk, not there)
    std::unordered_map<uint64_t, Seed> m_seeds, m_legacySeeds;
    std::unordered_map<uint64_t, Made> m_made;
};

// Synchronous regeneration (the worker calls this; tests may too). `cancel` is checked between
// features: a newer request makes the current one stop early.
// skipAhead: a seeded state (RegenCache::seed) the chain reaches is started from, the states before it left null (what
// needs them asks for a regeneration without: Document::stateBefore).
// Every feature built (not taken from the cache or a kept state) by any regeneration in this process, previews and the
// history built for an op included: tests count what an open, an insert or a recovery builds.
uint64_t featuresBuiltEver();
// Every body meshed (not found in a RegenCache's meshes by shape: tessellated, or read from the disk cache) in this process: tests
// count what an update meshes again.
uint64_t meshesMadeEver();
// The disk cache every regenerator made from now on looks meshes up in (the app's, set at its start: a design opened to be shown
// meshes as its first rebuild runs, before the window has it; headless, none unless a document is given one).
void setDefaultMeshDiskCache(std::shared_ptr<cc::kernel::MeshDiskCache> disk);

RegenResultPtr regenerate(const DefinitionPtr& def, uint64_t generation, RegenCache& cache,
                          const std::atomic<uint64_t>* latestRequested = nullptr, bool tessellate = true, bool skipAhead = true);

// Runs regenerations on a worker thread. The newest request wins: requests that arrive while
// one is running replace any pending one.
class Regenerator {
public:
    using Callback = std::function<void(RegenResultPtr)>;   // called on the worker thread
    Regenerator();
    ~Regenerator();

    void setCallback(Callback cb);
    void request(DefinitionPtr def, uint64_t generation, RegenResultPtr geometry = {});
    // Blocks until a result for `generation` (or newer) exists.
    RegenResultPtr waitFor(uint64_t generation);
    // Called while the thread that set it (the app's main thread) waits in waitFor: phase 0 once the wait has lasted 0.1 s,
    // 1 every 20 ms after, 2 when it's over (only after a 0). The app keeps its window alive there (a script's op whose
    // rebuild takes a minute froze the window, and Windows offered to close it).
    using WaitHook = std::function<void(int phase)>;
    static void setWaitHook(WaitHook hook);
    // Long work outside a rebuild (a preview's or a reference's regeneration, an exact measure, an interference check, an
    // export, describe): on the wait hook's thread `fn` runs on a helper thread while this one waits in slices calling the
    // hook, as waitFor does (quick work never calls it); anywhere else it just runs. What it throws is thrown here. `fn`
    // must not touch what the main thread may change meanwhile (the Document's members): give it immutable inputs
    // (a RegenResult, a Definition, shapes). The helper thread runs under the caller's ProgressLabel.
    // `what` names it for the stall watchdog's log.
    static void runPumping(const std::function<void()>& fn, const char* what = "long work");
    template <typename F>
    static auto pumped(F&& fn, const char* what = "long work") -> decltype(fn())
    {
        using R = decltype(fn());
        if constexpr (std::is_void_v<R>) {
            runPumping(fn, what);
        } else {
            std::optional<R> out;
            runPumping([&] { out.emplace(fn()); }, what);
            return std::move(*out);
        }
    }
    // Is the calling thread the wait hook's, with a hook set (the app's main thread)?
    static bool onHookThread();
    RegenResultPtr latest() const;
    RegenCache& cache() { return *cacheShared(); }
    // Another document's cache, used from now on (what a fork builds, its parent needn't, and the other way).
    void shareCache(const Regenerator& other);
    void setTessellate(bool on) { m_s->tessellate = on; }
    bool tessellates() const { return m_s->tessellate.load(); }

    // At the app's end: waits up to `ms` for the workers of regenerators already destroyed (each stops at its next
    // feature). False: some still run (the caller then ends the process without static destructors under them).
    static bool drainDetached(int ms);

private:
    // What the worker thread uses, its own to hold: a Regenerator destroyed mid-rebuild (a file opened only to read its
    // references: refreshFile) doesn't wait for it. That rebuild, minutes of Mounts, stops at its next feature on its own;
    // ~Regenerator joined it on the main thread and froze the window for as long.
    struct Shared {
        std::shared_ptr<RegenCache> cache = std::make_shared<RegenCache>();
        std::mutex mutex;
        std::condition_variable wake, done, callbackDone;
        DefinitionPtr pending;
        RegenResultPtr pendingGeometry;   // reuse its states/meshes and solve only the assembly (Lock / Unlock)
        uint64_t pendingGen = 0;
        std::atomic<uint64_t> latestRequested{0};
        RegenResultPtr latest;
        Callback callback;
        bool stop = false;
        bool inCallback = false;
        std::atomic<bool> tessellate{false};   // (a window's design: Document::setMainOwned turns it on)
    };
    static void run(std::shared_ptr<Shared> s);
    std::shared_ptr<RegenCache> cacheShared() const;

    std::shared_ptr<Shared> m_s = std::make_shared<Shared>();
    std::shared_ptr<RegenCache>& m_cache = m_s->cache;
    std::mutex& m_mutex = m_s->mutex;
    std::condition_variable& m_wake = m_s->wake;
    std::condition_variable& m_done = m_s->done;
    DefinitionPtr& m_pending = m_s->pending;
    uint64_t& m_pendingGen = m_s->pendingGen;
    std::atomic<uint64_t>& m_latestRequested = m_s->latestRequested;
    RegenResultPtr& m_latest = m_s->latest;
    Callback& m_callback = m_s->callback;
    bool& m_stop = m_s->stop;
    std::thread m_thread;
};

} // namespace cc::doc

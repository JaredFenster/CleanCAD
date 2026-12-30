#include "cc/kernel/MeshCache.h"

#include <BinTools.hxx>
#include <TopoDS_Shape.hxx>

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <atomic>
#include <chrono>
#include <cstring>
#include <sstream>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace cc::kernel {

namespace fs = std::filesystem;

namespace {

uint64_t fnv1a(const char* p, size_t n, uint64_t h = 0xcbf29ce484222325ULL)
{
    for (size_t i = 0; i < n; ++i) {
        h ^= uint8_t(p[i]);
        h *= 0x100000001b3ULL;
    }
    return h;
}

// Separate documents and app processes can write the same cache key at once. Each owns its temporary file through
// publication; another writer must never truncate it or rename it while it is still being filled.
class CacheWrite {
public:
    explicit CacheWrite(const fs::path& destination) : m_destination(destination)
    {
        static std::atomic<uint64_t> sequence{0};
#if defined(_WIN32)
        const int pid = _getpid();
#else
        const int pid = getpid();
#endif
        path = destination.string() + ".tmp." + std::to_string(pid) + "." + std::to_string(++sequence);
        if (const char* delay = std::getenv("CLEANCAD_TEST_MESH_WRITE_DELAY_MS"))
            m_delayMs = std::clamp(std::atoi(delay), 0, 10000);
    }
    ~CacheWrite()
    {
        std::error_code ec;
        fs::remove(path, ec);   // our own unfinished/failed write, never another writer's
    }
    bool publish()
    {
        if (m_delayMs)
            std::this_thread::sleep_for(std::chrono::milliseconds(m_delayMs));
        std::error_code ec;
        fs::rename(path, m_destination, ec);
        return !ec;
    }
    fs::path path;
private:
    fs::path m_destination;
    int m_delayMs = 0;
};

} // namespace

fs::path MeshDiskCache::defaultDir()
{
    if (const char* cache = std::getenv("CLEANCAD_MESH_CACHE_DIR"); cache && *cache)
        return fs::path(cache); // test/build caches can persist while preferences and recovery remain isolated
    if (const char* s = std::getenv("CLEANCAD_STATE_DIR"); s && *s)   // see Document::defaultRecoveryDir
        return fs::path(s) / "cache" / "meshes";
#if defined(_WIN32)
    const char* base = std::getenv("LOCALAPPDATA");
    return fs::path(base ? base : ".") / "CleanCAD" / "cache" / "meshes";
#else
    if (const char* x = std::getenv("XDG_CACHE_HOME"); x && *x)
        return fs::path(x) / "cleancad" / "meshes";
    const char* home = std::getenv("HOME");
    return fs::path(home ? home : ".") / ".cache" / "cleancad" / "meshes";
#endif
}

uint64_t MeshDiskCache::key(const TopoDS_Shape& shape, const TessellationParams& params)
{
    std::ostringstream ss(std::ios::binary);
    BinTools::Write(shape, ss, false, false, BinTools_FormatVersion_CURRENT);
    const std::string bytes = ss.str();
    uint64_t h = fnv1a(bytes.data(), bytes.size());
    // The last: how tessellate() goes about it; a change there means the old meshes aren't what it would make now.
    const double p[4] = {params.linearDeflection, params.angularDeflection, params.relativeDeflection, 5.0};   // 5: keep closed rings between tangent spline faces
    h = fnv1a(reinterpret_cast<const char*>(p), sizeof(p), h);
    return h;
}

MeshDiskCache::MeshDiskCache(fs::path dir, uint64_t maxBytes)
    : m_dir(std::move(dir))
{
    std::error_code ec;
    fs::create_directories(m_dir, ec);
    trim(maxBytes);
}

fs::path MeshDiskCache::pathOf(uint64_t key) const
{
    char name[32];
    std::snprintf(name, sizeof name, "%016llx.mesh", static_cast<unsigned long long>(key));
    return m_dir / name;
}

std::shared_ptr<MeshData> MeshDiskCache::load(uint64_t key)
{
    const fs::path path = pathOf(key);
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::lock_guard lock(m_mutex);
        ++m_stats.misses;
        return nullptr;
    }
    std::vector<char> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto mesh = std::make_shared<MeshData>();
    const bool ok = deserialize(data.data(), data.size(), *mesh);
    std::lock_guard lock(m_mutex);
    if (!ok) {
        ++m_stats.misses;
        std::error_code ec;
        fs::remove(path, ec);
        return nullptr;
    }
    ++m_stats.hits;
    std::error_code ec;
    fs::last_write_time(path, fs::file_time_type::clock::now(), ec);   // recently used
    return mesh;
}

void MeshDiskCache::store(uint64_t key, const MeshData& mesh)
{
    const std::vector<char> data = serialize(mesh);
    const fs::path path = pathOf(key);
    CacheWrite write(path);
    {
        std::ofstream out(write.path, std::ios::binary | std::ios::trunc);
        if (!out)
            return;
        out.write(data.data(), std::streamsize(data.size()));
        out.close();
        if (!out)
            return;
    }
    if (write.publish()) {
        std::lock_guard lock(m_mutex);
        ++m_stats.writes;
    }
}

namespace {
constexpr char kPackMagic[8] = {'C', 'C', 'M', 'P', 'A', 'C', 'K', '1'};
}

void MeshDiskCache::storePack(uint64_t key, const std::vector<std::string>& ids,
                              const std::vector<std::shared_ptr<const MeshData>>& meshes)
{
    if (ids.size() != meshes.size())
        return;
    char name[40];
    std::snprintf(name, sizeof name, "%016llx.pack", static_cast<unsigned long long>(key));
    const fs::path path = m_dir / name;
    CacheWrite write(path);
    {
        std::ofstream out(write.path, std::ios::binary | std::ios::trunc);
        if (!out)
            return;
        const uint64_t n = ids.size();
        out.write(kPackMagic, sizeof kPackMagic);
        out.write(reinterpret_cast<const char*>(&n), 8);
        for (size_t i = 0; i < ids.size(); ++i) {
            const std::vector<char> data = meshes[i] ? serialize(*meshes[i]) : std::vector<char>();
            const uint32_t len = uint32_t(ids[i].size());
            const uint64_t size = data.size();
            out.write(reinterpret_cast<const char*>(&len), 4);
            out.write(ids[i].data(), len);
            out.write(reinterpret_cast<const char*>(&size), 8);
            out.write(data.data(), std::streamsize(data.size()));
        }
        out.close();
        if (!out)
            return;
    }
    write.publish();
}

std::vector<std::shared_ptr<MeshData>> MeshDiskCache::loadPack(uint64_t key, const std::vector<std::string>& ids)
{
    char name[40];
    std::snprintf(name, sizeof name, "%016llx.pack", static_cast<unsigned long long>(key));
    const fs::path path = m_dir / name;
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in)
        return {};
    const std::streamsize total = in.tellg();
    in.seekg(0);
    std::vector<char> bytes(size_t(std::max<std::streamsize>(total, 0)));
    if (!in.read(bytes.data(), total))
        return {};
    // Where each mesh is, checking it's these bodies'.
    size_t at = 0;
    const auto take = [&](void* to, size_t n) {
        if (at + n > bytes.size())
            return false;
        std::memcpy(to, bytes.data() + at, n);
        at += n;
        return true;
    };
    char magic[8];
    uint64_t n = 0;
    if (!take(magic, 8) || std::memcmp(magic, kPackMagic, 8) != 0 || !take(&n, 8) || n != ids.size())
        return {};
    std::vector<std::pair<size_t, size_t>> where(ids.size());
    for (size_t i = 0; i < ids.size(); ++i) {
        uint32_t len = 0;
        uint64_t size = 0;
        if (!take(&len, 4) || at + len > bytes.size() || ids[i].size() != len || std::memcmp(bytes.data() + at, ids[i].data(), len) != 0)
            return {};
        at += len;
        if (!take(&size, 8) || at + size > bytes.size())
            return {};
        where[i] = {at, size_t(size)};
        at += size_t(size);
    }
    std::vector<std::shared_ptr<MeshData>> out(ids.size());
    std::atomic<size_t> next{0};
    std::atomic<bool> bad{false};
    const auto work = [&] {
        for (size_t i; (i = next++) < out.size() && !bad;) {
            if (!where[i].second)
                continue;   // (a body whose meshing failed)
            auto m = std::make_shared<MeshData>();
            if (!deserialize(bytes.data() + where[i].first, where[i].second, *m)) {
                bad = true;
                return;
            }
            m->buildPickData();
            out[i] = std::move(m);
        }
    };
    const unsigned threads = std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
    std::vector<std::thread> pool;
    for (unsigned k = 1; k < threads; ++k)
        pool.emplace_back(work);
    work();
    for (std::thread& t : pool)
        t.join();
    if (bad)
        return {};
    std::error_code ec;
    fs::last_write_time(path, fs::file_time_type::clock::now(), ec);   // recently used
    std::lock_guard lock(m_mutex);
    ++m_stats.hits;
    return out;
}

MeshDiskCache::Stats MeshDiskCache::stats() const
{
    std::lock_guard lock(m_mutex);
    return m_stats;
}

void MeshDiskCache::trim(uint64_t maxBytes)
{
    std::error_code ec;
    std::vector<std::pair<fs::file_time_type, fs::path>> files;
    uint64_t total = 0;
    for (const auto& e : fs::directory_iterator(m_dir, ec)) {
        // A temporary file may belong to a currently running writer in another document or process.
        if ((e.path().extension() != ".mesh" && e.path().extension() != ".pack") || !e.is_regular_file(ec))
            continue;
        total += e.file_size(ec);
        files.emplace_back(e.last_write_time(ec), e.path());
    }
    if (total <= maxBytes)
        return;
    std::sort(files.begin(), files.end());   // oldest first
    for (const auto& [time, path] : files) {
        if (total <= maxBytes * 8 / 10)
            break;
        const uint64_t size = fs::file_size(path, ec);
        if (fs::remove(path, ec))
            total -= size;
    }
    spdlog::info("mesh cache trimmed to {:.0f} MB", double(total) / 1e6);
}

} // namespace cc::kernel

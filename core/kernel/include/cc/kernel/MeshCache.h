#pragma once

// Tessellations on disk, keyed by the B-rep itself (its binary form, without triangulation) and
// the tessellation settings: reopening a design, or rebuilding a body that comes out the same,
// skips meshing. Files are small and self-checking; a damaged or old one is just a miss.

#include "cc/kernel/Mesh.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>

class TopoDS_Shape;

namespace cc::kernel {

class MeshDiskCache {
public:
    // maxBytes: when the directory grows past it, the least recently used files go (at start-up).
    explicit MeshDiskCache(std::filesystem::path dir = defaultDir(), uint64_t maxBytes = 2ull << 30);

    static std::filesystem::path defaultDir();
    static uint64_t key(const TopoDS_Shape& shape, const TessellationParams& params);

    std::shared_ptr<MeshData> load(uint64_t key);   // nullptr on a miss
    void store(uint64_t key, const MeshData& mesh);
    std::vector<std::shared_ptr<MeshData>> loadPack(uint64_t key, const std::vector<std::string>& ids);
    void storePack(uint64_t key, const std::vector<std::string>& ids, const std::vector<std::shared_ptr<const MeshData>>& meshes);
    const std::filesystem::path& dir() const { return m_dir; }

    struct Stats {
        uint64_t hits = 0, misses = 0, writes = 0;
    };
    Stats stats() const;

private:
    std::filesystem::path pathOf(uint64_t key) const;
    void trim(uint64_t maxBytes);

    std::filesystem::path m_dir;
    mutable std::mutex m_mutex;
    Stats m_stats;
};

} // namespace cc::kernel

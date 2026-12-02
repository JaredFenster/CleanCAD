#pragma once

// A mesh cut by a plane, for section analysis: fast enough to follow a drag, on tessellations
// rather than B-rep. The side the normal points to is taken away and the cut is capped.

#include "cc/kernel/Mesh.h"

#include <array>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace cc::kernel {

struct SliceResult {
    enum class State {
        Whole,     // all of it is on the kept side: use the mesh as it is
        Removed,   // none of it is
        Cut,
    };
    State state = State::Whole;
    // The part kept: its faces and edges are numbered as the mesh's were (some may be empty now),
    // so what's selected and picked keeps its meaning.
    std::shared_ptr<const MeshData> kept;
    // The cut's flat face, facing along the normal; its outline as the edges. Empty if the mesh
    // doesn't close across the plane.
    std::shared_ptr<const MeshData> cap;
};

// finish = false: the part kept without its picking data and silhouette groups (a piece that's cut again; caps are always whole).
SliceResult sliceMesh(const MeshData& mesh, const std::array<double, 3>& point, const std::array<double, 3>& normal, bool finish = true);

// ---- Several planes at once (a zonal section): they divide space into cells, a cell named by a mask, bit i set where it's
// on the side plane i's normal points to.
struct SlicePlane {
    std::array<double, 3> point;
    std::array<double, 3> normal;
};
inline constexpr size_t kMaxSlicePlanes = 16;

struct CellPiece {
    uint32_t cell = 0;
    std::shared_ptr<const MeshData> piece;   // the mesh's surface in the cell, numbered as the mesh's
    // Its flat faces on the planes that bound it (the plane's index), each facing out of the cell: with the piece, a closed
    // mesh of what's in the cell.
    std::vector<std::pair<int, std::shared_ptr<const MeshData>>> caps;
};
// Every cell with any of the mesh in it.
std::vector<CellPiece> sliceCells(const MeshData& mesh, const std::vector<SlicePlane>& planes);

struct SectionMesh {
    SliceResult::State state = SliceResult::State::Whole;
    std::shared_ptr<const MeshData> kept;                 // Cut: what's left, numbered as the mesh's
    std::vector<std::shared_ptr<const MeshData>> caps;    // the cut faces: where a kept cell meets one that isn't
};
// The mesh with the cells not kept taken away: kept[cell], 1 << planes.size() of them. A planar section is one plane with
// cell 1 not kept; a zonal one's several, the removed zones' cells not kept. The cut is worked out cell by cell down a tree
// of the planes in order, a branch left as soon as nothing under it is kept (or all of it is, its caps settled).
SectionMesh sectionMesh(const MeshData& mesh, const std::vector<SlicePlane>& planes, const std::vector<char>& kept);

// The volume a closed mesh (its triangles anticlockwise seen from outside) encloses, and its moment about the origin
// (volume x centroid), so pieces add up.
double meshVolume(const MeshData& mesh, std::array<double, 3>* moment = nullptr);

} // namespace cc::kernel

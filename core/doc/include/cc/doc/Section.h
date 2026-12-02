#pragma once

// Section analyses (Inspect > Section Analysis, the browser's Analysis folder): the model seen cut. They're no part of the
// model: no feature, nothing on the timeline; they're kept in the design and undo like everything else.
//
//   op section.add    {"name"?: text, "method"?: "planar" | "zonal",
//                      planar: "plane": <plane>, "offset"?: mm, "flip"?: false
//                      zonal:  "planes": [<plane> | {"plane": <plane>, "offset"?: mm}, ...] (1 to 8), "zones"?: [<signs>, ...]}
//                     -> {"id", "name"}
//   op section.edit   {"section": id or name, "method"?, "plane"?, "offset"?, "flip"?, "planes"?, "zones"?, "name"?}
//   op section.delete {"section": id or name}
//
// <plane>: "XY" | "XZ" | "YZ", a construction plane's feature id (or name), or a flat face (given as any face reference, kept
// as a persistent one, so it follows the model). Or a plane fixed in the world: {"point": [x, y, z], "normal": [x, y, z]} (a
// face of an occurrence).
//
// Planar (Fusion's, SolidWorks' Planar): what's on the side the plane's normal points to (a face: out of the body) is taken
// away, the cut capped; "flip" keeps that side instead.
//
// Zonal (SolidWorks' Zonal Section Method): the planes, each moved `offset` along its normal, divide the model into zones (the
// cells between them); the zones listed in "zones" are taken away, and each cut face is capped where it bounds one. A zone is
// its side of each plane, a character a plane in order: '+' on the side its normal points to, '-' the other ("+-": past the
// first plane, behind the second), so it stays the same zone as the offsets move. Two planes square to each other with "++"
// out: a quarter cut away (a 3/4 view); three, "+++": an octant. Without "zones", the one on the normals' side of every plane
// ("++...") goes; planes given again in another number, zones that no longer fit are dropped (none left: that default).
//
// Stored (Definition's "sections"): {"id", "name", "plane", "offset", "flip"} as ever, a zonal one with "method": "zonal",
// "planes": [{"plane", "offset"}], "removed": [<signs>] beside them ("plane" / "offset" its first plane's, so older readers
// still see a section).

#include "cc/doc/Definition.h"
#include "cc/doc/Model.h"
#include "cc/kernel/Slice.h"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace cc::doc {

struct RegenResult;
class LiveAssembly;

inline constexpr size_t kMaxZonalPlanes = 8;

struct SectionPlane {
    std::array<double, 3> point;    // on the plane, offset applied
    std::array<double, 3> normal;   // towards what's taken away (flip applied); a zonal plane's: '+'
};

// Where a section's plane is in this model; nothing if it's lost (its face has gone) or not flat.
std::optional<SectionPlane> sectionPlane(const ModelState& state, const Json& plane, double offset, bool flip);

// How one or more sections cut: their planes and which cells of them stay (bit i of a cell set: on the side plane i's normal
// points to).
struct SectionCells {
    std::vector<SectionPlane> planes;
    std::vector<char> kept;          // a cell each, 1 << planes.size()

    static SectionCells planar(const SectionPlane& plane);   // cell 1 goes
    static SectionCells zonal(std::vector<SectionPlane> planes, const std::vector<std::string>& removed);
    // Seen together: kept where both keep it. False (nothing added) past kernel::kMaxSlicePlanes planes in all.
    bool add(const SectionCells& other);
    bool empty() const { return planes.empty(); }
    std::vector<cc::kernel::SlicePlane> slicePlanes() const;
    std::string key() const;         // the planes and cells, as text (a cache's)
};

// A section's planes and cells in this model; nothing if a plane is lost.
std::optional<SectionCells> sectionCells(const ModelState& state, const SectionAnalysis& section);

// A sign string's cell (bit i: '+'), and back.
uint32_t zoneCell(const std::string& signs);
std::string zoneSigns(uint32_t cell, size_t planes);

struct SectionZone {
    std::string signs;               // a character per plane, as the op's
    std::array<double, 3> at{};      // where its callout goes: the middle of the model in it (world)
    double volume = 0;               // mm^3 of the model in it (its meshes')
    bool removed = false;
};
struct SectionMeshItem {
    std::shared_ptr<const cc::kernel::MeshData> mesh;
    std::array<double, 12> transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};   // its coordinates to the world, row-major 3x4
};
// The zones the model has anything in, in cell order ("--" first): its meshes split by the planes (world), the volume and
// middle of each piece added up.
std::vector<SectionZone> sectionZones(const std::vector<SectionPlane>& planes, const std::vector<std::string>& removed,
                                      const std::vector<SectionMeshItem>& meshes);
// Every body's mesh as placed (`live`: where what's being dragged is now).
std::vector<SectionMeshItem> sectionMeshItems(const RegenResult& r, const LiveAssembly* live = nullptr);
// A zonal section's zones in a regenerated model (every body as placed; `live`: where what's being dragged is now).
std::vector<SectionZone> sectionZones(const RegenResult& r, const SectionAnalysis& section, const LiveAssembly* live = nullptr);

} // namespace cc::doc

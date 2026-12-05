#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

class TopoDS_Shape;

namespace cc::kernel {

struct MeshPickData;

// GPU-ready tessellation of a shape. Units are millimetres.
struct MeshData {
    struct Vertex {
        float px, py, pz;
        float nx, ny, nz;
    };
    struct FaceRange {      // triangles [firstIndex, firstIndex + indexCount) belong to one B-rep face
        uint32_t firstIndex;
        uint32_t indexCount;
        uint32_t topoIndex = 0;     // the face's index in the shape (TopExp_Explorer order, 0-based)
    };
    struct EdgeRange {      // segments [firstSegment, firstSegment + segmentCount) belong to one B-rep edge
        uint32_t firstSegment;
        uint32_t segmentCount;
        uint32_t topoIndex = 0;     // the edge's index in the shape's edge map (0-based)
    };

    std::vector<Vertex> vertices;
    // Native face parameters from OCCT, parallel to vertices. NaN marks mesh-only
    // nodes. Keeping these avoids numerically projecting every shaded triangle
    // back onto a spline surface when textures or close-up meshes are displayed.
    std::vector<std::array<double, 2>> surfaceUV;
    std::vector<uint32_t> indices;       // triangle list, counter-clockwise = outward
    std::vector<FaceRange> faces;
    std::vector<float> edgeLines;        // xyz pairs: line-list segments of the visible B-rep edges
    std::vector<EdgeRange> edges;
    // Silhouette candidates: interior triangle edges of curved faces, 12 floats each
    // (p0, p1, and the normals of the two triangles that share it). A candidate is drawn where
    // one triangle faces the camera and the other doesn't: the outline of a cylinder or a fillet.
    std::vector<float> silhouettes;
    // Candidates in clusters of up to kSilClusterMax (never across faces, normals within a few
    // degrees), each with the cone holding its triangle normals and a bounding sphere: a cluster
    // can show an outline only if some direction to the eye is perpendicular to a normal in its
    // cone, so a view draws a few clusters instead of every candidate.
    static constexpr uint32_t kSilClusterMax = 8;
    struct SilCluster {
        float axis[3];          // unit cone axis
        float sinHalf;          // the cone's half angle; cosHalf <= 0 means "any view"
        float center[3];
        float radius;
        float cosHalf;
        uint32_t first;         // candidate index (in silGroups: cluster index)
        uint32_t count;
    };
    std::vector<SilCluster> silClusters;
    std::vector<SilCluster> silGroups;   // runs of up to 16 clusters, tested first (not saved)

    double deflection = 0;               // the linear tolerance it was tessellated with (mm)

    std::array<float, 3> boundsMin{0, 0, 0};
    std::array<float, 3> boundsMax{0, 0, 0};

    // Acceleration structures for picking; built once (on a worker thread) by buildPickData().
    std::shared_ptr<const MeshPickData> pick;

    size_t triangleCount() const { return indices.size() / 3; }
    size_t edgeSegmentCount() const { return edgeLines.size() / 6; }
    size_t silhouetteCount() const { return silhouettes.size() / 12; }
    bool empty() const { return indices.empty(); }

    // Appends `other` (indices rebased), used to merge several bodies into one draw.
    void append(const MeshData& other, float dx = 0, float dy = 0, float dz = 0);
    void computeBounds();
    void buildSilhouetteGroups();
    void buildPickData();

    // Which face / edge a triangle / segment belongs to (index into faces / edges), or -1.
    int faceOfTriangle(uint32_t triangle) const;
    int edgeOfSegment(uint32_t segment) const;
};

// A mesh body: faces holding triangles and no surfaces (cc/kernel/Exchange.h makes them).
bool isMeshShape(const TopoDS_Shape& shape);

struct TessellationParams {
    double linearDeflection = 0.0;   // mm; 0 = auto from bounding box size
    double angularDeflection = 0.35; // radians (~20 deg)
    double relativeDeflection = 0.0015; // used when linearDeflection == 0
    bool parallel = true;
};

// Tessellates `shape`. The triangulation is stored in the shape's faces (that is how OCCT works),
// so a shape other threads use must be copied first (see tessellateCopy).
MeshData tessellate(const TopoDS_Shape& shape, const TessellationParams& params = {});
// Tessellates a copy, leaving `shape` untouched: safe while other threads read it.
MeshData tessellateCopy(const TopoDS_Shape& shape, const TessellationParams& params);

// The linear tolerance tessellate() picks for a shape when none is given.
double autoDeflection(const TopoDS_Shape& shape, double relative = 0.0015);

// Whether a silhouette cluster can hold part of an outline, seen from `eye` (perspective) or
// along `toEye` (orthographic: the unit direction towards the viewer), in the mesh's coordinates.
// A margin (radians) widens the test so that it holds while the view turns by up to that much.
bool silhouetteClusterVisible(const MeshData::SilCluster& c, const float eye[3], const float toEye[3],
                              bool orthographic, float margin = 0.f);
// The clusters (indices into silClusters) a view may show.
void visibleSilhouetteClusters(const MeshData& mesh, const float eye[3], const float toEye[3], bool orthographic,
                               std::vector<uint32_t>& out, float margin = 0.f);

// Binary form of a mesh, for the disk cache (pick data is rebuilt on load).
std::vector<char> serialize(const MeshData& mesh);
bool deserialize(const char* data, size_t size, MeshData& out);

} // namespace cc::kernel
